#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/runtime.hpp"
#include "psprecomp/sha256.hpp"
#include "audio_output.hpp"
#include "display_window.hpp"
#include "ge_gpu_backend.hpp"
#include "tt_profile.hpp"
#include "tt_config.hpp"
#include "tt_bootstrap_paths.hpp"
#include "tt_runtime_log.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <filesystem>
#include <iostream>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {

#ifdef _WIN32
LONG WINAPI tt_unhandled_exception_filter(EXCEPTION_POINTERS *info) noexcept {
    wchar_t module_path[32768]{};
    const DWORD module_len = GetModuleFileNameW(nullptr, module_path, 32768u);
    std::filesystem::path output = module_len != 0u
        ? std::filesystem::path(module_path).parent_path() / L"TTNative_crash.txt"
        : std::filesystem::path(L"TTNative_crash.txt");

    FILE *file = nullptr;
    _wfopen_s(&file, output.c_str(), L"wb");
    if (file != nullptr) {
        const unsigned long code = info != nullptr && info->ExceptionRecord != nullptr
            ? info->ExceptionRecord->ExceptionCode : 0ul;
        const void *address = info != nullptr && info->ExceptionRecord != nullptr
            ? info->ExceptionRecord->ExceptionAddress : nullptr;
        std::fprintf(file, "TTNative (async GE + cross-unit hot-register cache) unhandled exception\r\n");
        const auto module_base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto exception_pc = reinterpret_cast<std::uintptr_t>(address);
        const auto module_rva = exception_pc >= module_base ? exception_pc - module_base : 0u;
        std::fprintf(file, "code=0x%08lX address=%p host_thread=%lu\r\n",
                     code, address, static_cast<unsigned long>(GetCurrentThreadId()));
        std::fprintf(file, "module_base=%016llX module_rva=0x%llX\r\n",
                     static_cast<unsigned long long>(module_base),
                     static_cast<unsigned long long>(module_rva));
        if (info != nullptr && info->ExceptionRecord != nullptr &&
            info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
            info->ExceptionRecord->NumberParameters >= 2u) {
            const ULONG_PTR operation = info->ExceptionRecord->ExceptionInformation[0];
            const ULONG_PTR fault_address = info->ExceptionRecord->ExceptionInformation[1];
            const char *operation_name = operation == 0u ? "read" :
                (operation == 1u ? "write" : (operation == 8u ? "execute" : "unknown"));
            std::fprintf(file, "access=%s fault_address=%016llX\r\n", operation_name,
                         static_cast<unsigned long long>(fault_address));
        }
        std::fprintf(file, "guest_dispatch_pc=0x%08X guest_thread_uid=%d guest_thread_name=%s\r\n",
                     psprecomp::runtime_dispatch_pc(), psprecomp::runtime_thread_uid(),
                     psprecomp::runtime_thread_name());
#if defined(_M_X64)
        if (info != nullptr && info->ContextRecord != nullptr) {
            const CONTEXT &c = *info->ContextRecord;
            std::fprintf(file,
                         "RIP=%016llX RSP=%016llX RBP=%016llX RAX=%016llX RBX=%016llX RCX=%016llX RDX=%016llX\r\n",
                         static_cast<unsigned long long>(c.Rip),
                         static_cast<unsigned long long>(c.Rsp),
                         static_cast<unsigned long long>(c.Rbp),
                         static_cast<unsigned long long>(c.Rax),
                         static_cast<unsigned long long>(c.Rbx),
                         static_cast<unsigned long long>(c.Rcx),
                         static_cast<unsigned long long>(c.Rdx));
        }
#endif
        std::fflush(file);
        std::fclose(file);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

std::uint64_t configured_max_dispatches() {
    // A direct double-click has no launcher script to override this. Keep the
    // old environment variable for diagnostics, but make the normal default
    // long-lived enough for an actual play session.
    constexpr std::uint64_t default_limit = 4'000'000'000ull;
    const char *text = std::getenv("PSPRECOMP_MAX_DISPATCHES");
    if (text == nullptr || *text == '\0') return default_limit;

    errno = 0;
    char *end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 0);
    if (errno == ERANGE || end == text || *end != '\0' || parsed == 0u ||
        parsed > std::numeric_limits<std::uint64_t>::max()) {
        throw psprecomp::Error(std::string("Invalid PSPRECOMP_MAX_DISPATCHES value: ") + text);
    }
    return static_cast<std::uint64_t>(parsed);
}

std::filesystem::path native_executable_directory(const char *argv0) {
#ifdef _WIN32
    std::wstring buffer(512u, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0u)
            throw psprecomp::Error("GetModuleFileNameW failed while locating TTNative.exe");
        if (length < buffer.size() - 1u) {
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2u);
    }
#else
    return std::filesystem::absolute(argv0 != nullptr ? argv0 : "TTNative").parent_path();
#endif
}

void validate_tt_game_root(const std::filesystem::path &root) {
    if (std::getenv("PSPRECOMP_ALLOW_INCOMPLETE_ROOT") != nullptr) return;

    constexpr std::array<const char *, 2> required_boot_files{
        "PSP_GAME/PARAM.SFO",
        "PSP_GAME/USRDIR/TT1_PSP.CPK",
    };

    std::ostringstream missing;
    std::size_t missing_count = 0u;
    for (const char *relative : required_boot_files) {
        const std::filesystem::path candidate = root / relative;
        std::error_code ec;
        // TT1_PSP.CPK may be the archive file or the folder the setup unpacked it into (host/tt_cpk_folder.hpp).
        if (!std::filesystem::is_regular_file(candidate, ec) && !std::filesystem::is_directory(candidate, ec)) {
            missing << "\n  - " << relative;
            ++missing_count;
        }
    }
    if (missing_count != 0u) {
        throw psprecomp::Error(
            "Incomplete Time Travelers game root: missing required file(s):" + missing.str() +
            "\nPass the extracted UMD (data/extract) or run profiles/tt/tools/prepare_game.ps1. "
            "Set PSPRECOMP_ALLOW_INCOMPLETE_ROOT=1 only for low-level diagnostics.");
    }
}

// Everything that runs the game, on the emulation thread display_window_run starts.
int run_emulation(const tt::BootstrapPaths &paths) {
    try {
        const std::filesystem::path &executable = paths.psp_executable;
        const std::filesystem::path &root = paths.game_root;
        const tt::TtConfiguration &configuration = tt::tt_configuration();
        validate_tt_game_root(root);

        psprecomp::Elf32Image elf = psprecomp::Elf32Image::from_file(executable);
        psprecomp::Runtime runtime(32u * 1024u * 1024u);
        runtime.set_game_root(root);
        const auto relocations = elf.load_and_relocate(runtime.memory(), psprecomp::kDefaultPspUserLoadBase);
        std::uint64_t image_end = 0u;
        for (std::size_t index = 0; index < elf.segments().size(); ++index) {
            const auto &segment = elf.segments()[index];
            if (segment.type != 1u) continue;  // PT_LOAD
            const std::uint64_t start = elf.segment_runtime_address(index, psprecomp::kDefaultPspUserLoadBase);
            image_end = std::max(image_end, start + segment.memory_size);
        }
        if (image_end == 0u || image_end > 0x0A000000ull)
            throw psprecomp::Error("Invalid PSP ELF load image extent");
        const std::uint32_t user_arena_start =
            static_cast<std::uint32_t>((image_end + 0xFFu) & ~0xFFull);
        psprecomp::register_generated_functions(runtime);
        tt::install_profile(runtime, user_arena_start);

        std::string gpu_backend_error;
        if (!tt::initialize_ge_gpu_backend(gpu_backend_error))
            throw psprecomp::Error(gpu_backend_error);
        const tt::GeGpuBackendReport gpu_start = tt::ge_gpu_backend_report();
        tt::runtime_log_line(std::string("ge backend requested=") +
                              tt::ge_gpu_backend_name(gpu_start.requested) +
                              " active=" + tt::ge_gpu_backend_name(gpu_start.active));
        tt::runtime_log_line(std::string("ge backend status=") + gpu_start.message);

        std::cout << "TTNative PSP bootstrap\n"
                  << "Launch mode: "
                  << (paths.discovered_from_psp_data
                          ? "PSP_DATA beside executable"
                          : "explicit command-line paths") << "\n"
                  << "Executable: " << executable.string() << "\n"
                  << "SHA-256:   " << psprecomp::sha256_file(executable) << "\n"
                  << "Entry:     " << psprecomp::hex32(elf.runtime_entry()) << "\n"
                  << "Relocs:    " << relocations.total << " (invalid " << relocations.invalid << ", unsupported " << relocations.unsupported << ")\n"
                  << "Functions: " << runtime.function_count() << "\n"
                  << "GE backend requested: " << tt::ge_gpu_backend_name(gpu_start.requested) << "\n"
                  << "GE backend active:    " << tt::ge_gpu_backend_name(gpu_start.active) << "\n"
                  << "GE backend status:    " << gpu_start.message << "\n"
                  << "Config:               " << configuration.source_path.string()
                  << (configuration.loaded_from_file ? " (loaded)" : " (defaults)") << "\n"
                  << "Display output:       "
                  << tt::display_resolution_mode_name(configuration.display.resolution_mode)
                  << " / " << tt::display_aspect_mode_name(configuration.display.aspect_mode)
                  << " / " << tt::display_upscale_filter_name(configuration.display.upscale_filter)
                  << (configuration.display.fullscreen ? " / fullscreen" : " / windowed") << "\n";
        const tt::InternalResolutionDimensions internal_resolution =
            tt::resolve_internal_resolution(configuration.rendering);
        std::cout << "Rendering backend:    "
                  << tt::rendering_backend_name(configuration.rendering.backend) << "\n"
                  << "Internal resolution:  " << internal_resolution.width << 'x'
                  << internal_resolution.height << " ("
                  << tt::internal_resolution_mode_name(
                         configuration.rendering.internal_resolution_mode)
                  << ")\n";
        std::cout << "Multisampling:        ";
        if (configuration.rendering.msaa <= 1u)
            std::cout << "off\n";
        else
            std::cout << configuration.rendering.msaa
                      << "x requested (clamped to adapter support)\n";
        std::cout << "Antialiasing:         ";
        if (configuration.rendering.smaa && gpu_start.active == tt::GeGpuBackendKind::Gpu) {
            // No SMAA pass exists on the GPU path; MSAA (Rendering.MSAA, 4x on WebGPU) is the antialiasing there.
            std::cout << "SMAA requested but not implemented on the GPU path (use MSAA)\n";
        } else {
            std::cout << (configuration.rendering.smaa ? "SMAA 1x (Jimenez et al.)\n" : "off\n");
        }
        if (gpu_start.active == tt::GeGpuBackendKind::Gpu) {
            std::cout << "GPU target:           " << gpu_start.graphics_api << " on " << gpu_start.adapter_name << ", " << gpu_start.offscreen_width << 'x'
                      << gpu_start.offscreen_height << " | actual MSAA "
                      << gpu_start.gpu_msaa_samples << "x\n";
        }
        std::cout << "Anisotropic filter:   ";
        if (configuration.rendering.anisotropic_filtering <= 1u)
            std::cout << "off (PSP isotropic sampling)\n";
        else
            std::cout << configuration.rendering.anisotropic_filtering
                      << "x requested, mipmapped world textures only\n";
        for (const std::string &warning : configuration.warnings)
            std::cerr << "TTNative.ini warning: " << warning << "\n";

        if (runtime.function_count() == 0u) {
            std::cout << "No generated functions are linked yet. Generate profiles/tt/generated (tt_generate target) and rebuild.\n";
            return 3;
        }
        if (const auto module = elf.find_module_info(runtime.memory(), psprecomp::kDefaultPspUserLoadBase)) {
            runtime.cpu().set_gpr(28, module->gp);
        } else {
            throw psprecomp::Error("PSP module info not found after relocation");
        }
        // install_profile() establishes the loader/module thread stack.
        runtime.cpu().set_gpr(31, 0u);
        runtime.cpu().set_gpr(4, 0u);
        runtime.cpu().set_gpr(5, 0u);
        const std::uint64_t max_dispatches = configured_max_dispatches();
        std::cout << "Dispatch cap: " << max_dispatches << "\n";
        tt::install_starvation_preemption();
        runtime.run(elf.runtime_entry(), max_dispatches);
        const bool shutdown_diag = std::getenv("PSPRECOMP_SHUTDOWN_DIAG") != nullptr;
        if (shutdown_diag) std::cerr << "[shutdown] runtime-run-returned\n";
        std::cout << "Runtime stopped: " << runtime.stop_reason() << "\n";
        psprecomp::report_counted_pcs();
        if (shutdown_diag) std::cerr << "[shutdown] counted-pcs-reported\n";
        runtime.report_hle_histogram(200u);
        if (shutdown_diag) std::cerr << "[shutdown] hle-histogram-reported\n";
        tt::report_disc_read_stats();
        tt::report_present_stats();
        tt::report_thread_states();
        if (shutdown_diag) std::cerr << "[shutdown] disc-stats-reported\n";
        const tt::GeGpuBackendReport gpu_final = tt::ge_gpu_backend_report();
        if (shutdown_diag) std::cerr << "[shutdown] gpu-report-copied\n";
        if (gpu_final.active == tt::GeGpuBackendKind::Gpu) {
            std::cout << "GE GPU (" << gpu_final.graphics_api << "): frames=" << gpu_final.game_frames
                      << " draws=" << gpu_final.game_draw_calls
                      << " triangles=" << gpu_final.game_triangles
                      << " vertices=" << gpu_final.game_vertices
                      << " hw_draws=" << gpu_final.hw_transform_draw_calls
                      << " pipelines=" << gpu_final.unique_pipeline_keys
                      << " target=" << gpu_final.offscreen_width << 'x' << gpu_final.offscreen_height
                      << " msaa=" << gpu_final.gpu_msaa_samples
                      << " depth=" << gpu_final.gpu_depth_bits
                      << " resolves=" << gpu_final.gpu_resolves
                      << " textured_pending=" << gpu_final.game_textured_draws_without_texture
                      << " readback_bytes=" << gpu_final.game_frame_readback_bytes
                      << "\n";
        }
        if (gpu_final.active == tt::GeGpuBackendKind::Gpu) {
            std::cout << "GE GPU backend: draws=" << gpu_final.draw_calls
                      << " vertices=" << gpu_final.vertices
                      << " textured=" << gpu_final.textured_draw_calls
                      << " pipelines=" << gpu_final.unique_pipeline_keys
                      << " textures=" << gpu_final.unique_texture_keys
                      << " texture_images=" << gpu_final.unique_texture_image_keys
                      << " shared_texture_images=" << gpu_final.shared_texture_images
                      << " ring=" << gpu_final.draw_ring_capacity
                      << " overwrites=" << gpu_final.draw_ring_overwrites
                      << " transfer_ready=" << gpu_final.transfer_self_test_passed
                      << " graphics_ready=" << gpu_final.offscreen_self_test_passed
                      << " offscreen=" << gpu_final.offscreen_width << "x" << gpu_final.offscreen_height
                      << " offscreen_pixels=" << gpu_final.offscreen_changed_pixels
                      << " offscreen_checksum=" << gpu_final.offscreen_checksum
                      << " upload_capacity=" << gpu_final.upload_capacity_bytes
                      << " frames_in_flight=" << gpu_final.frames_in_flight_capacity
                      << " staged_draws=" << gpu_final.staged_draw_calls
                      << " staged_vertices=" << gpu_final.staged_vertices
                      << " staged_bytes=" << gpu_final.staged_bytes
                      << " upload_wraps=" << gpu_final.upload_wraps
                      << " transfer_submissions=" << gpu_final.transfer_submissions
                      << " transfer_bytes=" << gpu_final.transfer_bytes
                      << " rejected=" << gpu_final.rejected_gpu_draws
                      << " game_frames=" << gpu_final.game_frames
                      << " game_draws=" << gpu_final.game_draw_calls
                      << " game_triangles=" << gpu_final.game_triangles
                      << " game_vertices=" << gpu_final.game_vertices
                      << " hw_transform_draws=" << gpu_final.hw_transform_draw_calls
                      << " hw_transform_vertices=" << gpu_final.hw_transform_vertices
                      << " hw_transform_prim_batches=" << gpu_final.hw_transform_prim_batches
                      << " hw_transform_unique_vertices_decoded=" << gpu_final.hw_transform_unique_vertices_decoded
                      << " hw_transform_index_reuses=" << gpu_final.hw_transform_index_reuses
                      << " game_changed_pixels=" << gpu_final.game_frame_changed_pixels
                      << " game_checksum=" << gpu_final.game_frame_checksum
                      << " texture_decode_requests=" << gpu_final.texture_decode_requests
                      << " texture_cache_hits=" << gpu_final.texture_cache_hits
                      << " decoded_textures=" << gpu_final.decoded_texture_uploads
                      << " decoded_texture_bytes=" << gpu_final.decoded_texture_bytes
                      << " decoded_t4=" << gpu_final.decoded_t4_textures
                      << " decoded_t8=" << gpu_final.decoded_t8_textures
                      << " texture_images=" << gpu_final.texture_images_created
                      << " texture_image_uploads=" << gpu_final.texture_image_uploads
                      << " texture_image_upload_bytes=" << gpu_final.texture_image_upload_bytes
                      << " descriptor_layout=" << gpu_final.texture_descriptor_layout_created
                      << " descriptor_pool=" << gpu_final.texture_descriptor_pool_created
                      << " textured_shaders=" << gpu_final.textured_shader_modules_created
                      << " textured_pipeline=" << gpu_final.textured_pipeline_created
                      << " depth_image=" << gpu_final.depth_image_created
                      << " depth_memory=" << gpu_final.depth_image_memory_bound
                      << " depth_view=" << gpu_final.depth_image_view_created
                      << " depth_attachment=" << gpu_final.depth_attachment_active
                      << " depth_pipeline_variants=" << gpu_final.depth_pipeline_variants_created
                      << " depth_tested_game_draws=" << gpu_final.depth_tested_game_draw_calls
                      << " depth_writing_game_draws=" << gpu_final.depth_writing_game_draw_calls
                      << " alpha_shader=" << gpu_final.alpha_test_shader_active
                      << " alpha_tested_game_draws=" << gpu_final.alpha_tested_game_draw_calls
                      << " blend_active=" << gpu_final.standard_alpha_blend_pipeline_active
                      << " blend_variants=" << gpu_final.blend_pipeline_variants_created
                      << " standard_blended_game_draws=" << gpu_final.standard_alpha_blended_game_draw_calls
                      << " fixed_replace_blended_game_draws=" << gpu_final.fixed_replace_blended_game_draw_calls
                      << " additive_blended_game_draws=" << gpu_final.additive_blended_game_draw_calls
                      << " unsupported_blend_game_draws=" << gpu_final.unsupported_blend_game_draw_calls
                      << " texture_function_active=" << gpu_final.observed_texture_function_shader_active
                      << " complete_texture_functions=" << gpu_final.complete_texture_function_shader_active
                      << " modulate_texture_game_draws=" << gpu_final.modulate_texture_game_draw_calls
                      << " decal_texture_game_draws=" << gpu_final.decal_texture_game_draw_calls
                      << " blend_texture_game_draws=" << gpu_final.blend_texture_game_draw_calls
                      << " replace_texture_game_draws=" << gpu_final.replace_texture_game_draw_calls
                      << " add_texture_game_draws=" << gpu_final.add_texture_game_draw_calls
                      << " double_color_texture_game_draws=" << gpu_final.double_color_texture_game_draw_calls
                      << " unsupported_texture_function_game_draws=" << gpu_final.unsupported_texture_function_game_draw_calls
                      << " color_mask_active=" << gpu_final.color_write_mask_pipeline_active
                      << " color_mask_variants=" << gpu_final.color_mask_pipeline_variants_created
                      << " masked_color_game_draws=" << gpu_final.masked_color_game_draw_calls
                      << " unsupported_partial_color_masks=" << gpu_final.unsupported_partial_color_mask_game_draw_calls
                      << " base_texture_formats=" << gpu_final.base_texture_formats_active
                      << " decoded_direct16=" << gpu_final.decoded_direct16_textures
                      << " decoded_direct32=" << gpu_final.decoded_direct32_textures
                      << " decoded_indexed16=" << gpu_final.decoded_indexed16_textures
                      << " decoded_indexed32=" << gpu_final.decoded_indexed32_textures
                      << " compressed_texture_formats=" << gpu_final.compressed_texture_formats_active
                      << " decoded_dxt1=" << gpu_final.decoded_dxt1_textures
                      << " decoded_dxt3=" << gpu_final.decoded_dxt3_textures
                      << " decoded_dxt5=" << gpu_final.decoded_dxt5_textures
                      << " mipmap_state=" << gpu_final.mipmap_state_active
                      << " mipmapped_game_draws=" << gpu_final.mipmapped_game_draw_calls
                      << " mip_linear_game_draws=" << gpu_final.mip_linear_game_draw_calls
                      << " full_mip_chain=" << gpu_final.full_mip_chain_active
                      << " uploaded_mip_levels=" << gpu_final.uploaded_mip_levels
                      << " automatic_lod_game_draws=" << gpu_final.automatic_lod_game_draw_calls
                      << " fixed_lod_game_draws=" << gpu_final.fixed_lod_game_draw_calls
                      << " slope_lod_game_draws=" << gpu_final.slope_lod_game_draw_calls
                      << " selected_nonzero_mip_game_draws=" << gpu_final.selected_nonzero_mip_game_draw_calls
                      << " framebuffer_targets=" << gpu_final.framebuffer_targets_observed
                      << " gpu_framebuffer_targets=" << gpu_final.gpu_framebuffer_targets
                      << " gpu_feedback=" << gpu_final.gpu_feedback_draws
                      << " gpu_self_feedback=" << gpu_final.gpu_self_feedback_snapshots
                      << " presented_target=0x" << std::hex << gpu_final.presented_framebuffer_target << std::dec
                      << " gpu_window_presented=" << gpu_final.gpu_frame_presented_to_window
                      << " release_candidate_ready=" << gpu_final.release_candidate_ready
                      << " fog_shader=" << gpu_final.fog_shader_active
                      << " fogged_game_draws=" << gpu_final.fogged_game_draw_calls
                      << " texture_samplers=" << gpu_final.texture_samplers_created
                      << " descriptor_sets=" << gpu_final.texture_descriptor_sets_allocated
                      << " textured_game_draws=" << gpu_final.textured_game_draw_calls
                      << " textured_game_triangles=" << gpu_final.textured_game_triangles
                      << " textured_game_vertices=" << gpu_final.textured_game_vertices
                      << " unbound_textured_draws=" << gpu_final.game_textured_draws_without_texture
                      << " rejected_texture_decodes=" << gpu_final.rejected_texture_decodes
                      << " evicted_textures=" << gpu_final.evicted_textures
                      << " recycled_descriptor_sets=" << gpu_final.recycled_texture_descriptor_sets
                      << " last_texture=" << gpu_final.last_texture_width << 'x'
                      << gpu_final.last_texture_height << " fmt="
                      << gpu_final.last_texture_format
                      << " texture_checksum=" << gpu_final.last_texture_checksum << "\n";
        }
        if (shutdown_diag) std::cerr << "[shutdown] before-display-shutdown\n";
        tt::audio_output_shutdown();
        // Keep the last frame on screen until the window is closed (PSPRECOMP_WINDOW_HOLD=0 skips this).
        tt::display_window_hold_until_closed();
        if (shutdown_diag) std::cerr << "[shutdown] after-display-shutdown\n";
        tt::shutdown_ge_gpu_backend();
        if (shutdown_diag) std::cerr << "[shutdown] after-gpu-shutdown\n";
        return runtime.stop_reason().empty() ? 0 : 4;
    } catch (const std::exception &e) {
        std::cerr << "TTNative error: " << e.what() << "\n";
        return 1;
    }
}

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(&tt_unhandled_exception_filter);
#endif
    try {
        const std::filesystem::path executable_directory =
            native_executable_directory(argc > 0 ? argv[0] : nullptr);
        const tt::BootstrapPaths paths =
            tt::resolve_bootstrap_paths(argc, argv, executable_directory);
        tt::initialize_tt_configuration(executable_directory);
        const tt::TtConfiguration &configuration = tt::tt_configuration();
        tt::runtime_log_initialize(configuration);
        tt::runtime_log_line(std::string("bootstrap executable=") + paths.psp_executable.string());
        tt::runtime_log_line(std::string("bootstrap root=") + paths.game_root.string());
        tt::runtime_log_line(std::string("rendering backend=") +
                              tt::rendering_backend_name(configuration.rendering.backend) + " graphics api=" +
                              tt::graphics_api_name(configuration.rendering.graphics_api));
        // SDL wants the window and its event loop on this thread (macOS requires it); the game runs on a second
        // thread with a 64 MiB stack.
        tt::display_window_start();
        tt::display_window_set_icon(paths.game_root / "PSP_GAME" / "ICON0.PNG");
        const int result = tt::display_window_run([&paths]() { return run_emulation(paths); });
        tt::display_window_shutdown();
        return result;
    } catch (const std::exception &e) {
        std::cerr << "TTNative error: " << e.what() << "\n";
        return 1;
    }
}

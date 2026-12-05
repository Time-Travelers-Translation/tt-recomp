// tt_gpu_probe: for every graphics API this platform offers (Rendering.GraphicsApi), creates the Dawn device headless
// and draws the GE backend's self-test scene, reading the displayed framebuffer back:
//   1. an offscreen framebuffer target (never decoded on the CPU),
//   2. that target composited into the displayed one GPU->GPU (framebuffer feedback),
//   3. the displayed target sampling itself (on-GPU snapshot),
//   4. a hardware-transform (model-space) triangle,
//   5. a packed 0x0115 (10-byte PSP vertex) triangle decoded in the vertex shader.
// PASS needs the readback to show the scene and the feedback counters to have moved. An API whose adapter is missing
// (Vulkan without a driver, Metal off macOS) is reported as SKIP; asking for it falls back to Auto at run time.
#include "ge_gpu_backend.hpp"
#include "tt_config.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

void set_env(const char *name, const std::string &value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

tt::GeGpuDrawDescriptor base_draw(std::uint32_t framebuffer) {
    tt::GeGpuDrawDescriptor draw{};
    draw.framebuffer_address = framebuffer;
    draw.framebuffer_stride = 512u;
    draw.framebuffer_format = 3u;
    draw.primitive = 3u;
    draw.vertex_count = 3u;
    draw.scissor_x1 = 479;
    draw.scissor_y1 = 271;
    return draw;
}

void set_triangle(tt::GeGpuVertex (&triangle)[3], std::uint32_t color, float x0, float x1, float x2) {
    const float xs[3]{x0, x1, x2};
    const float ys[3]{230.0f, 30.0f, 230.0f};
    const float us[3]{0.0f, 240.0f, 480.0f};
    const float vs[3]{272.0f, 0.0f, 272.0f};
    for (int i = 0; i < 3; ++i) {
        triangle[i].x = xs[i];
        triangle[i].y = ys[i];
        triangle[i].z = 32768.0f;
        triangle[i].w = 1.0f;
        triangle[i].rgba = color;
        triangle[i].u = us[i];
        triangle[i].v = vs[i];
    }
}

std::uint32_t pixel(const std::vector<std::byte> &rgba, std::uint32_t width, std::uint32_t x, std::uint32_t y) {
    std::uint32_t value = 0u;
    std::memcpy(&value, rgba.data() + (static_cast<std::size_t>(y) * width + x) * 4u, 4u);
    return value;
}

// 0 = pass, 1 = skip (API unavailable), other = fail.
int probe(tt::GraphicsApi api, const std::filesystem::path &root) {
    const char *name = tt::graphics_api_name(api);
    const std::filesystem::path ini = root / "TTNative.ini";
    {
        std::ofstream out(ini, std::ios::trunc);
        out << "[Display]\nEnabled=false\n"
            << "[Rendering]\nBackend=GPU\nGpuGE=true\nGraphicsApi=" << name << "\n"
            << "HardwareTransform=true\nInternalResolutionMode=PSP\nMSAA=1\n"
            << "[Diagnostics]\nLogToFile=false\n";
    }
    set_env("PSPRECOMP_CONFIG", ini.string());
    tt::initialize_tt_configuration(root);
    std::string error;
    if (!tt::initialize_ge_gpu_backend(error) || !tt::ge_gpu_backend_graphics_ready()) {
        std::cout << "  " << name << ": FAIL initialize: " << error << "\n";
        tt::shutdown_ge_gpu_backend();
        return 2;
    }
    const tt::GeGpuBackendReport start = tt::ge_gpu_backend_report();
    if (api != tt::GraphicsApi::Auto && start.graphics_api != name) {
        // Dawn found no adapter for this API and fell back.
        std::cout << "  " << name << ": SKIP (not available; Auto would use " << start.graphics_api << ")\n";
        tt::shutdown_ge_gpu_backend();
        return 1;
    }

    constexpr std::uint32_t display_fb = 0x00088000u;
    constexpr std::uint32_t offscreen_fb = 0x000A0000u;
    tt::ge_gpu_backend_set_display_framebuffer(display_fb);

    // 1. Offscreen target.
    tt::GeGpuDrawDescriptor offscreen = base_draw(offscreen_fb);
    tt::GeGpuVertex source_triangle[3]{};
    set_triangle(source_triangle, 0xFF3030FFu, 60.0f, 240.0f, 420.0f);
    tt::ge_gpu_backend_record_draw(offscreen);
    tt::ge_gpu_backend_accumulate_color_triangles(offscreen, source_triangle);

    // 2. Composite it into the displayed target by sampling the framebuffer address.
    tt::GeGpuDrawDescriptor feedback = base_draw(display_fb);
    feedback.texture_enabled = true;
    feedback.texture_format = 3u;
    feedback.texture_address = offscreen_fb;
    feedback.texture_buffer_width = 512u;
    feedback.texture_width = 480u;
    feedback.texture_height = 272u;
    feedback.texture_level_addresses[0] = offscreen_fb;
    feedback.texture_level_buffer_widths[0] = 512u;
    feedback.texture_level_widths[0] = 480u;
    feedback.texture_level_heights[0] = 272u;
    feedback.texture_function = 3u; // REPLACE
    feedback.texture_use_alpha = true;
    feedback.texture_clamp_u = true;
    feedback.texture_clamp_v = true;
    tt::ge_gpu_backend_prepare_texture_keys(feedback);
    if (tt::ge_gpu_backend_texture_needed(feedback)) {
        std::cout << "  " << name << ": FAIL framebuffer feedback requested a CPU decode\n";
        tt::shutdown_ge_gpu_backend();
        return 4;
    }
    tt::GeGpuVertex feedback_triangle[3]{};
    set_triangle(feedback_triangle, 0xFFFFFFFFu, 60.0f, 240.0f, 420.0f);
    tt::ge_gpu_backend_record_draw(feedback);
    tt::ge_gpu_backend_accumulate_color_triangles(feedback, feedback_triangle);

    // 3. The displayed target sampling itself.
    tt::GeGpuDrawDescriptor self_feedback = feedback;
    self_feedback.texture_address = display_fb;
    self_feedback.texture_level_addresses[0] = display_fb;
    tt::ge_gpu_backend_prepare_texture_keys(self_feedback);
    tt::GeGpuVertex self_triangle[3]{};
    set_triangle(self_triangle, 0xFFFFFFFFu, 150.0f, 240.0f, 330.0f);
    tt::ge_gpu_backend_record_draw(self_feedback);
    tt::ge_gpu_backend_accumulate_color_triangles(self_feedback, self_triangle);

    // 4. Hardware transform: model-space vertices, clip rows from the uniform slot.
    tt::GeGpuDrawDescriptor hw_draw = base_draw(display_fb);
    tt::GeGpuHardwareTransform hw{};
    hw.model_to_clip = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                        0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    hw.model_to_view_z = {0.0f, 0.0f, 1.0f, 0.0f};
    hw.viewport_scale_x = 240.0f;
    hw.viewport_scale_y = 136.0f;
    hw.viewport_scale_z = 32767.5f;
    hw.viewport_center_x = 240.0f;
    hw.viewport_center_y = 136.0f;
    hw.viewport_center_z = 32767.5f;
    hw.depth_clip_enabled = true;
    tt::GeGpuVertex hw_triangle[3]{};
    const float hx[3]{-0.65f, 0.0f, 0.65f}, hy[3]{-0.55f, 0.65f, -0.55f};
    for (int i = 0; i < 3; ++i) {
        hw_triangle[i].x = hx[i];
        hw_triangle[i].y = hy[i];
        hw_triangle[i].w = 1.0f;
        hw_triangle[i].rgba = 0xFF30FF30u;
    }
    tt::ge_gpu_backend_record_draw(hw_draw);
    tt::ge_gpu_backend_accumulate_hardware_triangles(hw_draw, hw, hw_triangle, {});

    // 5. Packed 0x0115: u8 UV, 5551 colour (opaque blue), s16 XYZ in [-1, 1) * 32768. Model +Y is screen-down here
    // (the clip Y row is negated), so this sits in the bottom-right corner.
    std::array<std::byte, 30> packed{};
    const std::int16_t px[3]{16384, 30000, 30000}, py[3]{30000, 30000, 16384};
    for (int i = 0; i < 3; ++i) {
        std::byte *v = packed.data() + i * 10;
        const std::uint16_t color = 0x8000u | (31u << 10u); // blue, alpha bit
        std::memcpy(v + 2, &color, 2);
        std::memcpy(v + 4, &px[i], 2);
        std::memcpy(v + 6, &py[i], 2);
    }
    const bool packed_ok = tt::ge_gpu_backend_accumulate_hardware_packed_0115(hw_draw, hw, packed, 3u, {});

    if (!tt::ge_gpu_backend_finish_color_frame(1u)) {
        std::cout << "  " << name << ": FAIL finish frame\n";
        tt::shutdown_ge_gpu_backend();
        return 6;
    }
    const tt::GeGpuBackendReport report = tt::ge_gpu_backend_report();
    std::vector<std::byte> rgba(report.game_frame_readback_bytes);
    if (rgba.empty() || !tt::ge_gpu_backend_copy_game_frame_rgba(rgba)) {
        std::cout << "  " << name << ": FAIL readback\n";
        tt::shutdown_ge_gpu_backend();
        return 5;
    }
    std::size_t changed = 0u;
    for (std::size_t i = 0u; i + 3u < rgba.size(); i += 4u)
        if (rgba[i] != std::byte{0} || rgba[i + 1u] != std::byte{0} || rgba[i + 2u] != std::byte{0}) ++changed;
    const std::uint32_t w = report.offscreen_width;
    // Spot checks: the green hardware-transform triangle covers the centre; the packed blue one the bottom right.
    const std::uint32_t centre = pixel(rgba, w, w / 2u, report.offscreen_height / 2u);
    const std::uint32_t corner = pixel(rgba, w, w * 90u / 100u, report.offscreen_height * 90u / 100u);
    const bool centre_green = (centre & 0x0000FF00u) > 0x00008000u && (centre & 0xFFu) < 0x80u;
    const bool corner_blue = (corner & 0x00FF0000u) > 0x00800000u && (corner & 0xFFu) < 0x80u;
    const bool feedback_ok = report.gpu_framebuffer_targets >= 2u && report.gpu_feedback_draws >= 2u &&
                             report.gpu_self_feedback_snapshots >= 1u;
    tt::shutdown_ge_gpu_backend();
    const bool pass = changed >= 100u && feedback_ok && centre_green && packed_ok && corner_blue;
    std::cout << "  " << name << ": " << (pass ? "PASS" : "FAIL") << " api=" << report.graphics_api
              << " adapter=\"" << report.adapter_name << "\" changed_pixels=" << changed
              << " targets=" << report.gpu_framebuffer_targets << " feedback=" << report.gpu_feedback_draws
              << " self_snapshots=" << report.gpu_self_feedback_snapshots << std::hex << " centre=0x" << centre
              << " corner=0x" << corner << std::dec << " pipelines=" << report.unique_pipeline_keys << "\n";
    return pass ? 0 : 7;
}

} // namespace

int main() {
    try {
        const std::filesystem::path root = std::filesystem::temp_directory_path() / "ttnative_gpu_probe";
        std::filesystem::create_directories(root);
        set_env("PSPRECOMP_WINDOW", "0");
        set_env("PSPRECOMP_GPU_READBACK", "1");
        int failures = 0;
        int passes = 0;
        std::cout << "tt_gpu_probe: graphics APIs on this platform\n";
        for (const tt::GraphicsApi api : tt::platform_graphics_apis()) {
            const int result = probe(api, root);
            if (result == 0) ++passes;
            else if (result != 1) ++failures;
        }
        std::filesystem::remove_all(root);
        std::cout << "tt_gpu_probe: " << (failures == 0 && passes != 0 ? "PASS" : "FAIL") << " (" << passes
                  << " passed, " << failures << " failed)\n";
        return failures == 0 && passes != 0 ? 0 : 1;
    } catch (const std::exception &e) {
        std::cerr << "tt_gpu_probe: FAIL exception: " << e.what() << "\n";
        return 8;
    }
}

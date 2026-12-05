#include "tt_config.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

int main() {
    try {
        const std::filesystem::path root =
            std::filesystem::temp_directory_path() / "ttnative_config_test";
        std::filesystem::create_directories(root);
        const std::filesystem::path path = root / "TTNative.ini";
        {
            std::ofstream output(path, std::ios::trunc);
            output << "[Display]\n"
                   << "Enabled=yes\n"
                   << "ResolutionMode=Desktop\n"
                   << "Width=2560\n"
                   << "Height=1440\n"
                   << "Fullscreen=1\n"
                   << "AspectRatio=Preserve\n"
                   << "UpscaleFilter=Bilinear\n"
                   << "IntegerScale=no\n"
                   << "ShowFPS=true\n"
                   << "[Rendering]\n"
                   << "Backend=GPU\n"
                   << "GraphicsApi=Vulkan\n"
                   << "GpuGE=true\n"
                   << "InternalResolutionMode=Scale\n"
                   << "InternalScale=2\n"
                   << "InternalWidth=2560\n"
                   << "InternalHeight=1440\n"
                   << "TextureCacheEntries=8192\n"
                   << "TextureCacheMB=256\n"
                   << "ExperimentalGpuColorPreview=true\nGeometryDebugColors=true\n"
                   << "DumpGpuFrameVblank=2200\n"
                   << "[Timing]\n"
                   << "FrameRate=30\n"
                   << "RealtimeSpeedDiagnostics=true\n"
                   << "RealtimeSpeedIntervalVblanks=90\n"
                   << "[Diagnostics]\n"
                   << "LogToFile=true\n"
                   << "LogFile=tt-config-test.log\n"
                   << "FlushEveryLine=false\n";
        }
        const tt::TtConfiguration config = tt::load_tt_configuration(path);
        require(config.loaded_from_file, "INI was not loaded");
        require(config.warnings.empty(), "valid INI produced warnings");
        require(config.display.enabled, "Display.Enabled was not parsed");
        require(config.display.resolution_mode == tt::DisplayResolutionMode::Desktop,
                "Desktop resolution mode was not parsed");
        require(config.display.custom_width == 2560u && config.display.custom_height == 1440u,
                "custom dimensions were not parsed");
        require(config.display.fullscreen, "fullscreen was not parsed");
        require(config.display.aspect_mode == tt::DisplayAspectMode::Preserve,
                "aspect mode was not parsed");
        require(config.display.upscale_filter == tt::DisplayUpscaleFilter::Bilinear,
                "bilinear filter was not parsed");
        require(!config.display.integer_scale, "integer scale was not parsed");
        require(config.display.show_fps, "Display.ShowFPS was not parsed");
        require(config.rendering.backend == tt::RenderingBackend::Gpu,
                "GPU backend was not parsed");
        require(config.rendering.graphics_api == tt::GraphicsApi::Vulkan,
                "Rendering.GraphicsApi was not parsed");
        require(config.rendering.gpu_ge,
                "GPU GE path was not parsed");
        require(config.rendering.internal_resolution_mode == tt::InternalResolutionMode::Scale,
                "internal scale mode was not parsed");
        require(config.rendering.internal_scale == 2u,
                "internal scale value was not parsed");
        require(config.rendering.internal_width == 2560u &&
                config.rendering.internal_height == 1440u,
                "internal custom dimensions were not parsed");
        require(config.rendering.texture_cache_entries == 8192u &&
                config.rendering.texture_cache_mb == 256u,
                "texture cache limits were not parsed");
        require(config.rendering.experimental_gpu_color_preview,
                "GPU color preview was not parsed");
        require(config.rendering.gpu_geometry_debug_colors,
                "GPU geometry debug colors were not parsed");
        require(config.rendering.dump_gpu_frame_vblank == 2200u,
                "GPU dump vblank was not parsed");
        const tt::InternalResolutionDimensions scaled =
            tt::resolve_internal_resolution(config.rendering);
        require(scaled.width == 960u && scaled.height == 544u,
                "2x internal resolution was computed incorrectly");
        tt::RenderingConfiguration custom_rendering = config.rendering;
        custom_rendering.internal_resolution_mode = tt::InternalResolutionMode::Custom;
        const tt::InternalResolutionDimensions custom =
            tt::resolve_internal_resolution(custom_rendering);
        require(custom.width == 2560u && custom.height == 1440u,
                "custom internal resolution was computed incorrectly");
        require(config.timing.realtime_speed_diagnostics,
                "timing diagnostics were not parsed");
        require(config.timing.frame_rate == 30u,
                "Timing.FrameRate was not parsed");
        require(config.timing.realtime_speed_interval_vblanks == 90u,
                "timing interval was not parsed");
        require(config.diagnostics.log_to_file,
                "Diagnostics.LogToFile was not parsed");
        require(config.diagnostics.log_file == "tt-config-test.log",
                "Diagnostics.LogFile was not parsed");
        require(!config.diagnostics.flush_every_line,
                "Diagnostics.FlushEveryLine was not parsed");

        const tt::PresentationRectangle fit = tt::calculate_presentation_rectangle(
            1920u, 1080u, 480u, 272u, tt::DisplayAspectMode::Preserve, false);
        require(fit.x == 7 && fit.y == 0 && fit.width == 1906 && fit.height == 1080,
                "aspect-preserving desktop fit was computed incorrectly");
        const tt::PresentationRectangle integer = tt::calculate_presentation_rectangle(
            1920u, 1080u, 480u, 272u, tt::DisplayAspectMode::Preserve, true);
        require(integer.x == 240 && integer.y == 132 && integer.width == 1440 && integer.height == 816,
                "integer-scale desktop fit was computed incorrectly");
        const tt::PresentationRectangle stretch = tt::calculate_presentation_rectangle(
            1920u, 1080u, 480u, 272u, tt::DisplayAspectMode::Stretch, false);
        require(stretch.x == 0 && stretch.y == 0 && stretch.width == 1920 && stretch.height == 1080,
                "stretch output rectangle was computed incorrectly");

        const tt::TtConfiguration missing =
            tt::load_tt_configuration(root / "missing.ini");
        tt::initialize_tt_configuration(root);
        require(tt::tt_configuration().initialized, "initialize_tt_configuration did not run");
        {
            tt::DisplayConfiguration custom_display = config.display;
            custom_display.resolution_mode = tt::DisplayResolutionMode::Custom;
            custom_display.custom_width = 3440u;
            custom_display.custom_height = 1440u;
            const tt::DisplaySurfaceDimensions display_surface =
                tt::resolve_display_surface_dimensions(custom_display);
            require(display_surface.width == 3440u && display_surface.height == 1440u,
                    "display surface dimensions must stay independent of internal resolution");
        }

        require(!missing.loaded_from_file, "missing INI was reported as loaded");
        require(missing.display.resolution_mode == tt::DisplayResolutionMode::PspNative,
                "missing INI did not preserve PSP-native default");
        require(missing.display.custom_width == 480u && missing.display.custom_height == 272u,
                "missing INI did not preserve 480x272 defaults");
        require(missing.display.upscale_filter == tt::DisplayUpscaleFilter::Nearest,
                "missing INI did not preserve nearest-neighbour default");
        require(missing.rendering.backend == tt::RenderingBackend::Software,
                "missing INI did not preserve software backend default");
        require(missing.rendering.internal_resolution_mode ==
                    tt::InternalResolutionMode::PspNative,
                "missing INI did not preserve PSP internal-resolution default");
        const tt::InternalResolutionDimensions native =
            tt::resolve_internal_resolution(missing.rendering);
        require(native.width == 480u && native.height == 272u,
                "missing INI did not preserve 480x272 internal resolution");

        // A pre-Dawn INI: Backend=DirectX12 now means the GPU renderer on D3D12.
        {
            const std::filesystem::path legacy = root / "Legacy.ini";
            {
                std::ofstream output(legacy, std::ios::trunc);
                output << "[Rendering]\nBackend=DirectX12\nDX12GEColor=true\n";
            }
            const tt::TtConfiguration old = tt::load_tt_configuration(legacy);
            require(old.warnings.empty() && old.rendering.backend == tt::RenderingBackend::Gpu &&
                        old.rendering.graphics_api == tt::GraphicsApi::D3D12 && old.rendering.gpu_ge,
                    "Backend=DirectX12 / DX12GEColor were not mapped to the GPU renderer on D3D12");
        }

        // Timing.FrameRate: 60 is the default and the limit; the 120 / 200 / 240 of earlier INIs read as 60 with a
        // warning, anything else below 60 except 30 is rejected.
        {
            const std::filesystem::path timing = root / "Timing.ini";
            const auto load_rate = [&](const char *value) {
                {
                    std::ofstream output(timing, std::ios::trunc);
                    output << "[Timing]\nFrameRate=" << value << "\n";
                }
                return tt::load_tt_configuration(timing);
            };
            const tt::TtConfiguration sixty = load_rate("60");
            require(sixty.warnings.empty() && sixty.timing.frame_rate == 60u, "FrameRate=60 was not parsed");
            const tt::TtConfiguration fast = load_rate("240");
            require(fast.warnings.size() == 1u && fast.timing.frame_rate == 60u, "FrameRate=240 was not mapped to 60");
            const tt::TtConfiguration odd = load_rate("45");
            require(odd.warnings.size() == 1u && odd.timing.frame_rate == 60u, "FrameRate=45 was not rejected");
        }

        // save_ini_value: the F10 overlay writes its choices back without disturbing the rest of the file.
        {
            const std::filesystem::path saved = root / "Saved.ini";
            {
                std::ofstream output(saved, std::ios::trunc | std::ios::binary);
                output << "; comment\r\n[Display]\r\nShowFPS=false ; inline\r\nWidth=960\r\n\r\n"
                       << "[Rendering]\r\nInternalScale=2\r\n";
            }
            require(tt::save_ini_value(saved, "display", "ShowFPS", "true"), "save_ini_value failed (replace)");
            require(tt::save_ini_value(saved, "Display", "IntegerScale", "true"), "save_ini_value failed (add key)");
            require(tt::save_ini_value(saved, "Rendering", "InternalScale", "4"), "save_ini_value failed (scale)");
            require(tt::save_ini_value(saved, "Audio", "Volume", "70"), "save_ini_value failed (add section)");
            std::ifstream input(saved, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            require(text == "; comment\r\n[Display]\r\nShowFPS=true\r\nWidth=960\r\nIntegerScale=true\r\n\r\n"
                            "[Rendering]\r\nInternalScale=4\r\n\r\n[Audio]\r\nVolume=70\r\n",
                    "save_ini_value did not keep the file's layout");
            const tt::TtConfiguration reloaded = tt::load_tt_configuration(saved);
            require(reloaded.warnings.empty(), "saved INI produced warnings");
            require(reloaded.display.show_fps && reloaded.display.integer_scale &&
                        reloaded.rendering.internal_scale == 4u && reloaded.audio.volume == 70u,
                    "saved INI values were not read back");
        }

        std::filesystem::remove_all(root);
        std::cout << "tt_config_tests: PASS\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "tt_config_tests: FAIL: " << error.what() << "\n";
        return 1;
    }
}

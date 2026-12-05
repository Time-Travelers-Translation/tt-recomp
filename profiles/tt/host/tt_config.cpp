#include "tt_config.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// windows.h defines min/max as macros, which turns std::max(...) into a syntax
// error at the GetSystemMetrics call below.  Only MSVC builds hit this, so a
// Linux-only validation never sees it.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tt {
namespace {

std::string trim_copy(std::string value) {
    const auto not_space = [](unsigned char ch) { return std::isspace(ch) == 0; };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

std::string lowercase_copy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

std::string strip_inline_comment(std::string value) {
    bool quoted = false;
    char quote = '\0';
    for (std::size_t index = 0; index < value.size(); ++index) {
        const char ch = value[index];
        if ((ch == '\'' || ch == '"')) {
            if (!quoted) {
                quoted = true;
                quote = ch;
            } else if (quote == ch) {
                quoted = false;
            }
            continue;
        }
        if (!quoted && (ch == ';' || ch == '#')) {
            value.resize(index);
            break;
        }
    }
    return trim_copy(std::move(value));
}

bool parse_bool(std::string value, bool &out) {
    value = lowercase_copy(trim_copy(std::move(value)));
    if (value == "1" || value == "true" || value == "yes" || value == "on") {
        out = true;
        return true;
    }
    if (value == "0" || value == "false" || value == "no" || value == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_u32(std::string value, std::uint32_t minimum, std::uint32_t maximum,
               std::uint32_t &out) {
    value = trim_copy(std::move(value));
    if (value.empty()) return false;
    errno = 0;
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
    if (errno == ERANGE || end == value.c_str() || *end != '\0' ||
        parsed < minimum || parsed > maximum) {
        return false;
    }
    out = static_cast<std::uint32_t>(parsed);
    return true;
}

bool parse_u64(std::string value, std::uint64_t minimum, std::uint64_t maximum,
               std::uint64_t &out) {
    value = trim_copy(std::move(value));
    if (value.empty()) return false;
    errno = 0;
    char *end = nullptr;
    const unsigned long long parsed = std::strtoull(value.c_str(), &end, 10);
    if (errno == ERANGE || end == value.c_str() || *end != '\0' ||
        parsed < minimum || parsed > maximum) {
        return false;
    }
    out = static_cast<std::uint64_t>(parsed);
    return true;
}

bool parse_float(std::string value, float minimum, float maximum, float &out) {
    value = trim_copy(std::move(value));
    if (value.empty()) return false;
    errno = 0;
    char *end = nullptr;
    const float parsed = std::strtof(value.c_str(), &end);
    if (errno == ERANGE || end == value.c_str() || *end != '\0' ||
        !std::isfinite(parsed) || parsed < minimum || parsed > maximum) {
        return false;
    }
    out = parsed;
    return true;
}

void warning(TtConfiguration &config, std::size_t line, const std::string &message) {
    std::ostringstream stream;
    stream << "line " << line << ": " << message;
    config.warnings.push_back(stream.str());
}

void apply_display_key(TtConfiguration &config, const std::string &key,
                       const std::string &value, std::size_t line) {
    if (key == "enabled") {
        if (!parse_bool(value, config.display.enabled))
            warning(config, line, "Display.Enabled expects true/false");
        return;
    }
    if (key == "resolutionmode" || key == "resolution") {
        const std::string mode = lowercase_copy(trim_copy(value));
        if (mode == "psp" || mode == "pspnative" || mode == "nativepsp" || mode == "480x272")
            config.display.resolution_mode = DisplayResolutionMode::PspNative;
        else if (mode == "custom")
            config.display.resolution_mode = DisplayResolutionMode::Custom;
        else if (mode == "desktop" || mode == "native" || mode == "monitor")
            config.display.resolution_mode = DisplayResolutionMode::Desktop;
        else
            warning(config, line, "Display.ResolutionMode expects PSP, Custom or Desktop");
        return;
    }
    if (key == "width") {
        if (!parse_u32(value, 320u, 16384u, config.display.custom_width))
            warning(config, line, "Display.Width must be between 320 and 16384");
        return;
    }
    if (key == "height") {
        if (!parse_u32(value, 180u, 16384u, config.display.custom_height))
            warning(config, line, "Display.Height must be between 180 and 16384");
        return;
    }
    if (key == "fullscreen" || key == "borderlessfullscreen") {
        if (!parse_bool(value, config.display.fullscreen))
            warning(config, line, "Display.Fullscreen expects true/false");
        return;
    }
    if (key == "aspectratio" || key == "aspectmode") {
        const std::string aspect = lowercase_copy(trim_copy(value));
        if (aspect == "preserve" || aspect == "keep" || aspect == "letterbox")
            config.display.aspect_mode = DisplayAspectMode::Preserve;
        else if (aspect == "stretch" || aspect == "fill")
            config.display.aspect_mode = DisplayAspectMode::Stretch;
        else
            warning(config, line, "Display.AspectRatio expects Preserve or Stretch");
        return;
    }
    if (key == "upscalefilter" || key == "filter") {
        const std::string filter = lowercase_copy(trim_copy(value));
        if (filter == "nearest" || filter == "point" || filter == "pixel")
            config.display.upscale_filter = DisplayUpscaleFilter::Nearest;
        else if (filter == "bilinear" || filter == "linear" || filter == "smooth")
            config.display.upscale_filter = DisplayUpscaleFilter::Bilinear;
        else
            warning(config, line, "Display.UpscaleFilter expects Nearest or Bilinear");
        return;
    }
    if (key == "integerscale") {
        if (!parse_bool(value, config.display.integer_scale))
            warning(config, line, "Display.IntegerScale expects true/false");
        return;
    }
    if (key == "showfps" || key == "fpscounter") {
        if (!parse_bool(value, config.display.show_fps))
            warning(config, line, "Display.ShowFPS expects true/false");
        return;
    }
    warning(config, line, "unknown [Display] key '" + key + "'");
}

void apply_rendering_key(TtConfiguration &config, const std::string &key,
                         const std::string &value, std::size_t line) {
    if (key == "backend" || key == "renderingbackend") {
        const std::string backend = lowercase_copy(trim_copy(value));
        if (backend == "software" || backend == "cpu")
            config.rendering.backend = RenderingBackend::Software;
        else if (backend == "gpu" || backend == "dawn" || backend == "webgpu")
            config.rendering.backend = RenderingBackend::Gpu;
        else if (backend == "directx12" || backend == "dx12" || backend == "d3d12") {
            // The native Direct3D 12 renderer this INI was written for is gone; Dawn on D3D12 replaces it.
            config.rendering.backend = RenderingBackend::Gpu;
            config.rendering.graphics_api = GraphicsApi::D3D12;
        } else if (backend == "vulkan") {
            config.rendering.backend = RenderingBackend::Gpu;
            config.rendering.graphics_api = GraphicsApi::Vulkan;
        } else if (backend == "metal") {
            config.rendering.backend = RenderingBackend::Gpu;
            config.rendering.graphics_api = GraphicsApi::Metal;
        } else
            warning(config, line, "Rendering.Backend expects GPU or Software");
        return;
    }
    if (key == "graphicsapi" || key == "api") {
        const std::string api = lowercase_copy(trim_copy(value));
        if (api == "auto" || api == "default")
            config.rendering.graphics_api = GraphicsApi::Auto;
        else if (api == "d3d12" || api == "dx12" || api == "directx12")
            config.rendering.graphics_api = GraphicsApi::D3D12;
        else if (api == "vulkan" || api == "vk")
            config.rendering.graphics_api = GraphicsApi::Vulkan;
        else if (api == "metal" || api == "mtl")
            config.rendering.graphics_api = GraphicsApi::Metal;
        else
            warning(config, line, "Rendering.GraphicsApi expects Auto, D3D12, Vulkan or Metal");
        return;
    }
    if (key == "internalresolutionmode" || key == "internalmode") {
        const std::string mode = lowercase_copy(trim_copy(value));
        if (mode == "psp" || mode == "pspnative" || mode == "480x272")
            config.rendering.internal_resolution_mode = InternalResolutionMode::PspNative;
        else if (mode == "scale" || mode == "scaled")
            config.rendering.internal_resolution_mode = InternalResolutionMode::Scale;
        else if (mode == "custom")
            config.rendering.internal_resolution_mode = InternalResolutionMode::Custom;
        else if (mode == "desktop" || mode == "native" || mode == "monitor")
            config.rendering.internal_resolution_mode = InternalResolutionMode::Desktop;
        else
            warning(config, line,
                    "Rendering.InternalResolutionMode expects PSP, Scale, Custom or Desktop");
        return;
    }
    if (key == "internalscale" || key == "scale") {
        if (!parse_u32(value, 1u, 8u, config.rendering.internal_scale))
            warning(config, line, "Rendering.InternalScale must be between 1 and 8");
        return;
    }
    if (key == "msaa" || key == "multisampling") {
        std::uint32_t samples = 0u;
        if (!parse_u32(value, 1u, 16u, samples)) {
            warning(config, line, "Rendering.MSAA expects 1, 2, 4, 8 or 16");
            return;
        }
        if (samples != 1u && samples != 2u && samples != 4u &&
            samples != 8u && samples != 16u) {
            warning(config, line, "Rendering.MSAA expects 1, 2, 4, 8 or 16");
            return;
        }
        config.rendering.msaa = samples;
        return;
    }
    if (key == "hardwaretransform") {
        if (!parse_bool(value, config.rendering.hardware_transform))
            warning(config, line, "Rendering.HardwareTransform expects true/false");
        return;
    }
    if (key == "gpuge" || key == "dx12gecolor" || key == "directx12gecolor" || key == "nativege") {
        if (!parse_bool(value, config.rendering.gpu_ge))
            warning(config, line, "Rendering.GpuGE expects true/false");
        return;
    }
    if (key == "texturecacheentries" || key == "texturecachelimit") {
        if (!parse_u32(value, 256u, 32768u, config.rendering.texture_cache_entries))
            warning(config, line, "Rendering.TextureCacheEntries must be between 256 and 32768");
        return;
    }
    if (key == "texturecachemb" || key == "texturecachememorymb") {
        if (!parse_u32(value, 32u, 2048u, config.rendering.texture_cache_mb))
            warning(config, line, "Rendering.TextureCacheMB must be between 32 and 2048");
        return;
    }
    if (key == "depthprecision" || key == "depthbits") {
        std::uint32_t bits = 0u;
        if (!parse_u32(value, 16u, 32u, bits) || (bits != 16u && bits != 24u && bits != 32u)) {
            warning(config, line, "Rendering.DepthPrecision expects 16, 24 or 32");
            return;
        }
        config.rendering.depth_precision = bits;
        return;
    }
    if (key == "smaa" || key == "antialiasing") {
        if (!parse_bool(value, config.rendering.smaa))
            warning(config, line, "Rendering.SMAA expects true/false");
        return;
    }
    if (key == "anisotropicfiltering" || key == "anisotropy") {
        if (!parse_u32(value, 1u, 16u, config.rendering.anisotropic_filtering))
            warning(config, line, "Rendering.AnisotropicFiltering must be between 1 and 16");
        return;
    }
    if (key == "internalwidth") {
        if (!parse_u32(value, 480u, 16384u, config.rendering.internal_width))
            warning(config, line, "Rendering.InternalWidth must be between 480 and 16384");
        return;
    }
    if (key == "internalheight") {
        if (!parse_u32(value, 272u, 16384u, config.rendering.internal_height))
            warning(config, line, "Rendering.InternalHeight must be between 272 and 16384");
        return;
    }
    if (key == "experimentalgpucolorpreview" || key == "gpucolorpreview") {
        if (!parse_bool(value, config.rendering.experimental_gpu_color_preview))
            warning(config, line, "Rendering.ExperimentalGpuColorPreview expects true/false");
        return;
    }
    if (key == "geometrydebugcolors" || key == "gpugeometrydebugcolors") {
        if (!parse_bool(value, config.rendering.gpu_geometry_debug_colors))
            warning(config, line, "Rendering.GeometryDebugColors expects true/false");
        return;
    }
    if (key == "dumpgpuframevblank" || key == "dumpinternalframevblank") {
        if (!parse_u64(value, 0u, 1000000000u, config.rendering.dump_gpu_frame_vblank))
            warning(config, line, "Rendering.DumpGpuFrameVblank must be between 0 and 1000000000");
        return;
    }
    warning(config, line, "unknown [Rendering] key '" + key + "'");
}

void apply_audio_key(TtConfiguration &config, const std::string &key,
                     const std::string &value, std::size_t line) {
    if (key == "enabled") {
        if (!parse_bool(value, config.audio.enabled))
            warning(config, line, "Audio.Enabled expects true/false");
        return;
    }
    if (key == "volume") {
        if (!parse_u32(value, 0u, 400u, config.audio.volume))
            warning(config, line, "Audio.Volume must be between 0 and 400 (percent)");
        return;
    }
    if (key == "diagnostics" || key == "performancelog") {
        if (!parse_bool(value, config.audio.diagnostics))
            warning(config, line, "Audio.Diagnostics expects true/false");
        return;
    }
    if (key == "prebufferblocks") {
        if (!parse_u32(value, 2u, 22u, config.audio.prebuffer_blocks))
            warning(config, line, "Audio.PrebufferBlocks must be between 2 and 22");
        return;
    }
    if (key == "recoveryprebufferblocks") {
        if (!parse_u32(value, 2u, 22u, config.audio.recovery_prebuffer_blocks))
            warning(config, line, "Audio.RecoveryPrebufferBlocks must be between 2 and 22");
        return;
    }
    warning(config, line, "unknown [Audio] key '" + key + "'");
}

void apply_timing_key(TtConfiguration &config, const std::string &key,
                      const std::string &value, std::size_t line) {
    if (key == "framerate" || key == "fps" || key == "targetfps") {
        std::uint32_t frame_rate = 0u;
        if (!parse_u32(value, 30u, 240u, frame_rate) || (frame_rate != 30u && frame_rate < 60u)) {
            warning(config, line, "Timing.FrameRate expects 30 or 60");
            return;
        }
        if (frame_rate > 60u) {
            // Earlier INIs offered 120 / 200 / 240. The game runs at most one frame per 60 Hz vblank: its frame
            // time and its movie clock count vblanks, so a faster virtual display would speed the game up.
            warning(config, line, "Timing.FrameRate " + std::to_string(frame_rate) +
                                  " is above the game's 60 FPS limit; using 60");
            frame_rate = 60u;
        }
        config.timing.frame_rate = frame_rate;
        return;
    }
    if (key == "realtimespeeddiagnostics" || key == "showspeeddiagnostics") {
        if (!parse_bool(value, config.timing.realtime_speed_diagnostics))
            warning(config, line, "Timing.RealtimeSpeedDiagnostics expects true/false");
        return;
    }
    if (key == "realtimespeedintervalvblanks" || key == "speedintervalvblanks") {
        if (!parse_u64(value, 1u, 36000u, config.timing.realtime_speed_interval_vblanks))
            warning(config, line, "Timing.RealtimeSpeedIntervalVblanks must be between 1 and 36000");
        return;
    }
    warning(config, line, "unknown [Timing] key '" + key + "'");
}

void apply_diagnostics_key(TtConfiguration &config, const std::string &key,
                           const std::string &value, std::size_t line) {
    if (key == "logtofile" || key == "enablelog" || key == "enabled") {
        if (!parse_bool(value, config.diagnostics.log_to_file))
            warning(config, line, "Diagnostics.LogToFile expects true/false");
        return;
    }
    if (key == "logfile" || key == "filename") {
        const std::string trimmed = trim_copy(value);
        if (trimmed.empty())
            warning(config, line, "Diagnostics.LogFile must not be empty");
        else
            config.diagnostics.log_file = trimmed;
        return;
    }
    if (key == "flusheveryline" || key == "autoflush") {
        if (!parse_bool(value, config.diagnostics.flush_every_line))
            warning(config, line, "Diagnostics.FlushEveryLine expects true/false");
        return;
    }
    warning(config, line, "unknown [Diagnostics] key '" + key + "'");
}

TtConfiguration &global_configuration() {

    static TtConfiguration config;
    return config;
}

std::mutex &global_configuration_mutex() {
    static std::mutex mutex;
    return mutex;
}

void set_environment_value(const char *name, const std::string &value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

} // namespace

DisplaySurfaceDimensions resolve_display_surface_dimensions(
    const DisplayConfiguration &configuration) noexcept {
    switch (configuration.resolution_mode) {
    case DisplayResolutionMode::PspNative:
        return {480u, 272u};
    case DisplayResolutionMode::Custom:
        return {std::clamp(configuration.custom_width, 320u, 16384u),
                std::clamp(configuration.custom_height, 180u, 16384u)};
    case DisplayResolutionMode::Desktop:
#if defined(_WIN32)
        return {static_cast<std::uint32_t>(std::max(320, GetSystemMetrics(SM_CXSCREEN))),
                static_cast<std::uint32_t>(std::max(180, GetSystemMetrics(SM_CYSCREEN)))};
#else
        return {std::clamp(configuration.custom_width, 320u, 16384u),
                std::clamp(configuration.custom_height, 180u, 16384u)};
#endif
    }
    return {480u, 272u};
}

PresentationRectangle calculate_presentation_rectangle(
    std::uint32_t client_width, std::uint32_t client_height,
    std::uint32_t source_width, std::uint32_t source_height,
    DisplayAspectMode aspect_mode, bool integer_scale) noexcept {
    if (client_width == 0u || client_height == 0u) return {};
    if (aspect_mode == DisplayAspectMode::Stretch || source_width == 0u || source_height == 0u) {
        return PresentationRectangle{0, 0, static_cast<std::int32_t>(client_width),
                                     static_cast<std::int32_t>(client_height)};
    }
    const double horizontal = static_cast<double>(client_width) /
                              static_cast<double>(source_width);
    const double vertical = static_cast<double>(client_height) /
                            static_cast<double>(source_height);
    double scale = std::min(horizontal, vertical);
    if (integer_scale && scale >= 1.0) scale = std::max(1.0, std::floor(scale));
    const std::uint32_t width = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::llround(static_cast<double>(source_width) * scale)),
        1u, client_width);
    const std::uint32_t height = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(std::llround(static_cast<double>(source_height) * scale)),
        1u, client_height);
    return PresentationRectangle{
        static_cast<std::int32_t>((client_width - width) / 2u),
        static_cast<std::int32_t>((client_height - height) / 2u),
        static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
}

// Largest 480:272 target that fits inside the monitor. Everything the GE
// produces -- world geometry and every through-mode HUD rectangle alike -- is
// normalized by the 480x272 reference before it reaches the native GPU backend, so the internal
// target *is* the PSP screen. Handing it the raw ultrawide desktop stretched
// that screen to 21:9: the radar became an ellipse and the elements anchored to
// the right/bottom edges were pushed past the visible area. Keeping the PSP
// aspect and letting the presentation layer letterbox scales the HUD with the
// user's resolution instead of distorting it.
[[nodiscard]] static InternalResolutionDimensions fit_psp_aspect(
    std::uint32_t monitor_width, std::uint32_t monitor_height) noexcept {
    const std::uint32_t width_from_height = std::max<std::uint32_t>(
        480u, static_cast<std::uint32_t>(
                  (static_cast<std::uint64_t>(monitor_height) * 480ull + 136ull) / 272ull));
    const std::uint32_t width = std::clamp(
        std::min(std::max(monitor_width, 480u), width_from_height), 480u, 16384u);
    const std::uint32_t height = std::clamp<std::uint32_t>(
        static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(width) * 272ull + 240ull) / 480ull),
        272u, 16384u);
    return {width, height};
}

InternalResolutionDimensions resolve_internal_resolution(
    const RenderingConfiguration &configuration) noexcept {
    switch (configuration.internal_resolution_mode) {
    case InternalResolutionMode::PspNative:
        return {480u, 272u};
    case InternalResolutionMode::Scale: {
        const std::uint32_t scale = std::clamp(configuration.internal_scale, 1u, 8u);
        return {480u * scale, 272u * scale};
    }
    case InternalResolutionMode::Custom:
        return {std::clamp(configuration.internal_width, 480u, 16384u),
                std::clamp(configuration.internal_height, 272u, 16384u)};
    case InternalResolutionMode::Desktop:
#if defined(_WIN32)
        // The monitor's real pixel count, ultrawide included. Fitting the PSP
        // 480:272 aspect here would render a pillarboxed image on a 21:9 panel,
        // which is not what "desktop resolution" is asked for.
        return {static_cast<std::uint32_t>(std::max(480, GetSystemMetrics(SM_CXSCREEN))),
                static_cast<std::uint32_t>(std::max(272, GetSystemMetrics(SM_CYSCREEN)))};
#else
        // Headless/non-Windows builds cannot query a monitor here. Custom
        // values provide a deterministic fallback for CI and proof tooling.
        return {std::clamp(configuration.internal_width, 480u, 16384u),
                std::clamp(configuration.internal_height, 272u, 16384u)};
#endif
    }
    return {480u, 272u};
}

TtConfiguration load_tt_configuration(const std::filesystem::path &path) {
    TtConfiguration config;
    config.source_path = path;

    std::ifstream input(path);
    if (!input) return config;
    config.loaded_from_file = true;

    std::string section;
    std::string raw_line;
    std::size_t line_number = 0u;
    while (std::getline(input, raw_line)) {
        ++line_number;
        if (line_number == 1u && raw_line.size() >= 3u &&
            static_cast<unsigned char>(raw_line[0]) == 0xEFu &&
            static_cast<unsigned char>(raw_line[1]) == 0xBBu &&
            static_cast<unsigned char>(raw_line[2]) == 0xBFu) {
            raw_line.erase(0u, 3u);
        }
        std::string line = trim_copy(raw_line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = lowercase_copy(trim_copy(line.substr(1u, line.size() - 2u)));
            continue;
        }
        const std::size_t separator = line.find('=');
        if (separator == std::string::npos) {
            warning(config, line_number, "expected key=value");
            continue;
        }
        const std::string key = lowercase_copy(trim_copy(line.substr(0u, separator)));
        const std::string value = strip_inline_comment(line.substr(separator + 1u));
        if (section == "display")
            apply_display_key(config, key, value, line_number);
        else if (section == "rendering")
            apply_rendering_key(config, key, value, line_number);
        else if (section == "audio")
            apply_audio_key(config, key, value, line_number);
        else if (section == "timing")
            apply_timing_key(config, key, value, line_number);
        else if (section == "diagnostics" || section == "logging")
            apply_diagnostics_key(config, key, value, line_number);
        else if (section.empty())
            warning(config, line_number, "key outside a section");
        else
            warning(config, line_number, "unknown section [" + section + "]");
    }
    return config;
}

void initialize_tt_configuration(const std::filesystem::path &executable_directory) {
    std::filesystem::path path;
    if (const char *override_path = std::getenv("PSPRECOMP_CONFIG");
        override_path != nullptr && *override_path != '\0') {
        path = override_path;
    } else {
        path = executable_directory / "TTNative.ini";
    }

    TtConfiguration loaded = load_tt_configuration(path);
    loaded.initialized = true;
    loaded.executable_directory = executable_directory;
    {
        std::lock_guard<std::mutex> guard(global_configuration_mutex());
        global_configuration() = std::move(loaded);
    }

    // Preserve the existing diagnostic implementation while making it
    // configurable from the same user-facing INI. Explicit environment values
    // remain authoritative for scripted runs.
    const TtConfiguration &config = global_configuration();
    if (config.timing.realtime_speed_diagnostics &&
        std::getenv("PSPRECOMP_REALTIME_SPEED_DIAG") == nullptr) {
        set_environment_value("PSPRECOMP_REALTIME_SPEED_DIAG", "1");
    }
    if (std::getenv("PSPRECOMP_REALTIME_SPEED_INTERVAL") == nullptr) {
        set_environment_value("PSPRECOMP_REALTIME_SPEED_INTERVAL",
                              std::to_string(config.timing.realtime_speed_interval_vblanks));
    }
    if (std::getenv("PSPRECOMP_GE_BACKEND") == nullptr) {
        set_environment_value("PSPRECOMP_GE_BACKEND",
                              config.rendering.backend == RenderingBackend::Gpu ? "gpu" : "software");
    }
    const InternalResolutionDimensions internal =
        resolve_internal_resolution(config.rendering);
    if (std::getenv("PSPRECOMP_INTERNAL_WIDTH") == nullptr)
        set_environment_value("PSPRECOMP_INTERNAL_WIDTH", std::to_string(internal.width));
    if (std::getenv("PSPRECOMP_INTERNAL_HEIGHT") == nullptr)
        set_environment_value("PSPRECOMP_INTERNAL_HEIGHT", std::to_string(internal.height));
    if (std::getenv("PSPRECOMP_GE_GPU_TEXTURE_DECODE_LIMIT") == nullptr)
        set_environment_value("PSPRECOMP_GE_GPU_TEXTURE_DECODE_LIMIT",
                              std::to_string(config.rendering.texture_cache_entries));
    if (std::getenv("PSPRECOMP_GE_GPU_TEXTURE_CACHE_MB") == nullptr)
        set_environment_value("PSPRECOMP_GE_GPU_TEXTURE_CACHE_MB",
                              std::to_string(config.rendering.texture_cache_mb));
    if (config.rendering.experimental_gpu_color_preview &&
        std::getenv("PSPRECOMP_GE_GPU_COLOR_PREVIEW") == nullptr) {
        set_environment_value("PSPRECOMP_GE_GPU_COLOR_PREVIEW", "1");
    }
    if (config.rendering.gpu_geometry_debug_colors &&
        std::getenv("PSPRECOMP_GE_GPU_GEOMETRY_DEBUG_COLORS") == nullptr) {
        set_environment_value("PSPRECOMP_GE_GPU_GEOMETRY_DEBUG_COLORS", "1");
    }
    if (config.rendering.dump_gpu_frame_vblank != 0u &&
        std::getenv("PSPRECOMP_GE_GPU_DUMP_VBLANK") == nullptr) {
        set_environment_value("PSPRECOMP_GE_GPU_DUMP_VBLANK",
                              std::to_string(config.rendering.dump_gpu_frame_vblank));
    }
}

const TtConfiguration &tt_configuration() {
    return global_configuration();
}

TtConfiguration &tt_configuration_mutable() {
    return global_configuration();
}

bool save_ini_value(const std::filesystem::path &path, std::string_view section,
                    std::string_view key, std::string_view value) {
    std::vector<std::string> lines;
    bool had_bom = false;
    bool crlf = false;
    {
        std::ifstream input(path, std::ios::binary);
        std::string line;
        while (input && std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
                crlf = true;
            }
            if (lines.empty() && line.size() >= 3u &&
                static_cast<unsigned char>(line[0]) == 0xEFu &&
                static_cast<unsigned char>(line[1]) == 0xBBu &&
                static_cast<unsigned char>(line[2]) == 0xBFu) {
                line.erase(0u, 3u);
                had_bom = true;
            }
            lines.push_back(std::move(line));
        }
    }

    const std::string wanted_section = lowercase_copy(std::string(section));
    const std::string wanted_key = lowercase_copy(std::string(key));
    const std::string assignment = std::string(key) + "=" + std::string(value);

    bool in_section = false;
    std::size_t section_header = lines.size();
    std::size_t last_in_section = lines.size();
    bool written = false;
    for (std::size_t index = 0u; index < lines.size() && !written; ++index) {
        const std::string line = trim_copy(lines[index]);
        if (line.size() >= 2u && line.front() == '[' && line.back() == ']') {
            if (in_section) break;
            in_section = lowercase_copy(trim_copy(line.substr(1u, line.size() - 2u))) == wanted_section;
            if (in_section) section_header = last_in_section = index;
            continue;
        }
        if (!in_section) continue;
        if (!line.empty()) last_in_section = index;
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        const std::size_t separator = line.find('=');
        if (separator == std::string::npos) continue;
        if (lowercase_copy(trim_copy(line.substr(0u, separator))) == wanted_key) {
            lines[index] = assignment;
            written = true;
        }
    }
    if (!written) {
        if (section_header < lines.size()) {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(last_in_section + 1u), assignment);
        } else {
            if (!lines.empty() && !trim_copy(lines.back()).empty()) lines.emplace_back();
            lines.push_back("[" + std::string(section) + "]");
            lines.push_back(assignment);
        }
    }

    // Write beside the file and swap it in, so a crash in the middle never leaves half an INI behind.
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        if (had_bom) output << "\xEF\xBB\xBF";
        for (const std::string &line : lines) output << line << (crlf ? "\r\n" : "\n");
        if (!output) return false;
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

bool save_tt_configuration_value(std::string_view section, std::string_view key, std::string_view value) {
    const TtConfiguration &config = global_configuration();
    std::filesystem::path path = config.source_path;
    if (path.empty()) path = config.executable_directory / "TTNative.ini";
    return save_ini_value(path, section, key, value);
}

const char *display_resolution_mode_name(DisplayResolutionMode mode) noexcept {
    switch (mode) {
    case DisplayResolutionMode::PspNative: return "PSP";
    case DisplayResolutionMode::Custom: return "Custom";
    case DisplayResolutionMode::Desktop: return "Desktop";
    }
    return "Unknown";
}

const char *display_aspect_mode_name(DisplayAspectMode mode) noexcept {
    switch (mode) {
    case DisplayAspectMode::Preserve: return "Preserve";
    case DisplayAspectMode::Stretch: return "Stretch";
    }
    return "Unknown";
}

const char *display_upscale_filter_name(DisplayUpscaleFilter filter) noexcept {
    switch (filter) {
    case DisplayUpscaleFilter::Nearest: return "Nearest";
    case DisplayUpscaleFilter::Bilinear: return "Bilinear";
    }
    return "Unknown";
}


const char *internal_resolution_mode_name(InternalResolutionMode mode) noexcept {
    switch (mode) {
    case InternalResolutionMode::PspNative: return "PSP";
    case InternalResolutionMode::Scale: return "Scale";
    case InternalResolutionMode::Custom: return "Custom";
    case InternalResolutionMode::Desktop: return "Desktop";
    }
    return "Unknown";
}

const char *rendering_backend_name(RenderingBackend backend) noexcept {
    switch (backend) {
    case RenderingBackend::Software: return "Software";
    case RenderingBackend::Gpu: return "GPU (Dawn)";
    }
    return "Unknown";
}

const char *graphics_api_name(GraphicsApi api) noexcept {
    switch (api) {
    case GraphicsApi::Auto: return "Auto";
    case GraphicsApi::D3D12: return "D3D12";
    case GraphicsApi::Vulkan: return "Vulkan";
    case GraphicsApi::Metal: return "Metal";
    }
    return "Unknown";
}

// The same choices Aurora offers per platform (opuc runtime main.cpp): Windows D3D12 and Vulkan, Linux Vulkan,
// macOS Metal.
std::vector<GraphicsApi> platform_graphics_apis() {
#if defined(_WIN32)
    return {GraphicsApi::Auto, GraphicsApi::D3D12, GraphicsApi::Vulkan};
#elif defined(__APPLE__)
    return {GraphicsApi::Auto, GraphicsApi::Metal};
#else
    return {GraphicsApi::Auto, GraphicsApi::Vulkan};
#endif
}


} // namespace tt

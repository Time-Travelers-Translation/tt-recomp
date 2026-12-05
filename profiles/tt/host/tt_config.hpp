#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tt {

enum class DisplayResolutionMode : std::uint8_t {
    PspNative,
    Custom,
    Desktop,
};

enum class DisplayAspectMode : std::uint8_t {
    Preserve,
    Stretch,
};

enum class DisplayUpscaleFilter : std::uint8_t {
    Nearest,
    Bilinear,
};

enum class InternalResolutionMode : std::uint8_t {
    PspNative,
    Scale,
    Custom,
    Desktop,
};

enum class RenderingBackend : std::uint8_t {
    Software,
    // The GE renderer on the GPU through Dawn (WebGPU), on whichever API GraphicsApi selects.
    Gpu,
};

// The native API Dawn runs on, as Aurora's graphics_api: Auto lets Dawn pick (D3D12 on Windows, Vulkan on Linux,
// Metal on macOS). An API the platform or the machine does not offer falls back to Auto, and the log says so.
enum class GraphicsApi : std::uint8_t {
    Auto,
    D3D12,
    Vulkan,
    Metal,
};

struct DisplayConfiguration {
    // The native PSP output remains the default so framebuffer hashes and
    // visual regressions are directly comparable with earlier stages.
    bool enabled{true};
    DisplayResolutionMode resolution_mode{DisplayResolutionMode::PspNative};
    std::uint32_t custom_width{480u};
    std::uint32_t custom_height{272u};
    bool fullscreen{false};
    DisplayAspectMode aspect_mode{DisplayAspectMode::Preserve};
    DisplayUpscaleFilter upscale_filter{DisplayUpscaleFilter::Nearest};
    bool integer_scale{false};
    // Native in-game overlay. This counts completed VCS render frames in wall
    // time (30 is full speed), rather than merely echoing the PSP's 60 Hz
    // vblank clock.
    bool show_fps{false};
};

struct PresentationRectangle {
    std::int32_t x{};
    std::int32_t y{};
    std::int32_t width{};
    std::int32_t height{};
};

struct DisplaySurfaceDimensions {
    std::uint32_t width{480u};
    std::uint32_t height{272u};
};

[[nodiscard]] DisplaySurfaceDimensions resolve_display_surface_dimensions(
    const DisplayConfiguration &configuration) noexcept;

[[nodiscard]] PresentationRectangle calculate_presentation_rectangle(
    std::uint32_t client_width, std::uint32_t client_height,
    std::uint32_t source_width, std::uint32_t source_height,
    DisplayAspectMode aspect_mode, bool integer_scale) noexcept;

struct InternalResolutionDimensions {
    std::uint32_t width{480u};
    std::uint32_t height{272u};
};

struct RenderingConfiguration {
    // PSP-native remains authoritative by default. Higher modes allocate a
    // genuinely larger render target; they are not presentation upscalers.
    RenderingBackend backend{RenderingBackend::Software};
    InternalResolutionMode internal_resolution_mode{InternalResolutionMode::PspNative};
    std::uint32_t internal_scale{2u};
    std::uint32_t internal_width{960u};
    std::uint32_t internal_height{544u};
    // Anisotropic sampling of the game's own mip chain, 1 to 16. The PSP had
    // none, so 1 is what the parity presets keep. Only applies to the DirectX 12
    // backend, and only to mipmapped world textures.
    std::uint32_t anisotropic_filtering{1u};
    // Multisample count for the 3D render target: 1, 2, 4, 8 or 16. Unlike the
    // other image-quality options this defaults to on, because it is the one
    // that fixes geometric aliasing at the source rather than after the fact.
    // Clamped down to what the adapter reports for the colour and depth
    // formats actually in use.
    std::uint32_t msaa{4u};
    // Depth buffer precision in bits: 16, 24 or 32.
    //
    // 16 is what the PSP had, but the console rasterized at 480x272; at desktop
    // resolution far fewer surfaces fit in each of those 65536 steps and
    // distant geometry -- fences, billboards -- fights visibly. 24 fixes that
    // and is the default. 32 is float, which spends its precision next to the
    // near plane and is not recommended: it gave nearby bodywork enough
    // resolution to start resolving a small difference in Z between two passes
    // over the same panel, and the cars came out speckled.
    std::uint32_t depth_precision{24u};
    // Open-world texture working set.  A small entry limit makes the cache
    // repeatedly evict and re-decode city textures even while plenty of VRAM
    // remains available.
    std::uint32_t texture_cache_entries{8192u};
    std::uint32_t texture_cache_mb{256u};
    // Stage 39's hardware-transform frontend, which moves world/view/projection
    // and viewport onto the GPU for most projected draws.
    //
    // Generated/reflection UVs are supported by this path as well, keeping all
    // passes of vehicle bodywork on the same depth transform.
    bool hardware_transform{false};
    GraphicsApi graphics_api{GraphicsApi::Auto};
    // Render the GE on the GPU (decoded PSP textures, persistent framebuffer feedback, depth, MSAA, direct
    // swapchain present). Off with Backend=GPU only presents the software GE through the GPU.
    bool gpu_ge{false};
    // SMAA 1x, the spatial variant. The temporal ones need per-pixel motion
    // vectors, which this port has no way to produce. Off keeps PSP parity.
    bool smaa{false};
    bool experimental_gpu_color_preview{false};
    bool gpu_geometry_debug_colors{false};
    std::uint64_t dump_gpu_frame_vblank{0u};
};

[[nodiscard]] InternalResolutionDimensions resolve_internal_resolution(
    const RenderingConfiguration &configuration) noexcept;

struct AudioConfiguration {
    bool enabled{true};
    // Percent of the guest's own volume. 100 reproduces the PSP mix.
    std::uint32_t volume{100u};
    // Keep a compact queue-health log beside the executable. This is cheap
    // (one line every two seconds) and makes intermittent underruns observable.
    bool diagnostics{true};
    std::uint32_t prebuffer_blocks{6u};
    std::uint32_t recovery_prebuffer_blocks{12u};
};

struct TimingConfiguration {
    // Game frame rate in the story. 60 (default): the story runs one game frame per 59.94 Hz vblank instead of the
    // game's own two (see tt_fps_setup in tt_profile.cpp); 30: the game's own pacing everywhere. The game keeps its
    // speed either way, because it measures its frame time in vblanks.
    std::uint32_t frame_rate{60u};
    bool realtime_speed_diagnostics{false};
    std::uint64_t realtime_speed_interval_vblanks{120u};
};

struct DiagnosticsConfiguration {
    // Optional text log beside the executable. Used for startup failures,
    // DirectX 12 device/present errors, missing-asset reports and other host
    // faults that may not stay visible on a closed console window.
    bool log_to_file{false};
    std::string log_file{"TTNative.log"};
    bool flush_every_line{true};
};

struct TtConfiguration {
    DisplayConfiguration display{};
    RenderingConfiguration rendering{};
    AudioConfiguration audio{};
    TimingConfiguration timing{};
    DiagnosticsConfiguration diagnostics{};
    std::filesystem::path source_path{};
    // Where the executable lives. Saves go beside it rather than into the game
    // data, so a player who points the runtime at a read-only or shared copy of
    // the game still has somewhere to write, and so nobody has to go looking
    // inside the extracted disc for their progress.
    std::filesystem::path executable_directory{};
    bool initialized{false};
    bool loaded_from_file{false};
    std::vector<std::string> warnings{};
};

// Parses one INI without modifying the process-global configuration. Exposed
// for deterministic tests and small configuration tools.
[[nodiscard]] TtConfiguration load_tt_configuration(const std::filesystem::path &path);

// Loads PSPRECOMP_CONFIG when set, otherwise <executable_dir>/TTNative.ini.
// Missing files are not errors: defaults deliberately reproduce PSP 480x272.
void initialize_tt_configuration(const std::filesystem::path &executable_directory);

[[nodiscard]] const TtConfiguration &tt_configuration();

// The live configuration, for settings the F10 overlay changes while the game runs (filter, aspect, FPS counter,
// internal scale, volume). Only the emulation thread writes it; the readers of these fields poll them per frame or per
// audio submission and tolerate seeing the old value once.
[[nodiscard]] TtConfiguration &tt_configuration_mutable();

// Writes one key back into an INI file, keeping its comments, order and other keys. The key is replaced in place when
// the section has it, added at the end of the section otherwise, and the section is appended when it is missing.
// Section and key match case-insensitively. Returns false when the file cannot be written.
[[nodiscard]] bool save_ini_value(const std::filesystem::path &path, std::string_view section,
                                  std::string_view key, std::string_view value);

// save_ini_value on the INI the configuration was loaded from (PSPRECOMP_CONFIG or TTNative.ini beside the
// executable), so a choice made in the F10 overlay is there on the next start.
bool save_tt_configuration_value(std::string_view section, std::string_view key, std::string_view value);
[[nodiscard]] const char *display_resolution_mode_name(DisplayResolutionMode mode) noexcept;
[[nodiscard]] const char *display_aspect_mode_name(DisplayAspectMode mode) noexcept;
[[nodiscard]] const char *display_upscale_filter_name(DisplayUpscaleFilter filter) noexcept;
[[nodiscard]] const char *internal_resolution_mode_name(InternalResolutionMode mode) noexcept;
[[nodiscard]] const char *rendering_backend_name(RenderingBackend backend) noexcept;
[[nodiscard]] const char *graphics_api_name(GraphicsApi api) noexcept;
// The APIs this build can ask Dawn for on this platform, Auto first (the F10 menu's choices).
[[nodiscard]] std::vector<GraphicsApi> platform_graphics_apis();

} // namespace tt

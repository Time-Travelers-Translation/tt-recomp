#include "tt_overlay.hpp"

#include "display_window.hpp"
#include "ge_gpu_backend.hpp"
#include "tt_config.hpp"
#include "tt_runtime_log.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <backends/imgui_impl_wgpu.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace tt {
namespace {

using Clock = std::chrono::steady_clock;

// Shown in the startup banner and at the left of the F10 bar.
constexpr const char *kProductTitle = "Time Travelers: Recompilation";
constexpr const char *kProductSubtitle = "TTNative - PSP NPJH50597 v1.04";

// How long the startup banner stays, and the fade at its end.
constexpr double kBannerSeconds = 8.0;
constexpr double kBannerFadeSeconds = 1.5;

// Internal scales offered in the Render menu (Rendering.InternalScale accepts 1-8; 7x adds nothing over 6x and 8x).
constexpr std::array<std::uint32_t, 7> kInternalScales{1u, 2u, 3u, 4u, 5u, 6u, 8u};

// ---- Event loop (main thread) -> emulation thread ------------------------------------------------------------------

enum class InputKind : std::uint8_t { MousePos, MouseButton, MouseWheel, Focus };
struct InputEvent {
    InputKind kind;
    float a;
    float b;
};

std::mutex g_input_mutex;
std::vector<InputEvent> g_input_events;
std::atomic<bool> g_bar_visible{false};
std::atomic<bool> g_exit_prompt_open{false};
std::atomic<float> g_display_scale{1.0f};

void queue_input(InputKind kind, float a, float b = 0.0f) {
    std::lock_guard<std::mutex> guard(g_input_mutex);
    // Mouse moves arrive faster than frames while the game is loading; only the newest position matters.
    if (kind == InputKind::MousePos && !g_input_events.empty() && g_input_events.back().kind == InputKind::MousePos) {
        g_input_events.back() = {kind, a, b};
        return;
    }
    if (g_input_events.size() < 4096u) g_input_events.push_back({kind, a, b});
}

[[nodiscard]] bool pointer_needed() noexcept {
    return g_bar_visible.load(std::memory_order_relaxed) || g_exit_prompt_open.load(std::memory_order_relaxed);
}

// ---- Emulation thread ------------------------------------------------------------------------------------------------

bool g_context_created = false;
bool g_backend_ready = false;
bool g_backend_failed = false;
unsigned g_backend_format = 0u;
Clock::time_point g_first_frame{};
Clock::time_point g_last_frame{};
bool g_banner_dismissed = false;
std::string g_graphics_api;

// FPS: presented frames counted over half-second windows.
Clock::time_point g_fps_window_start{};
std::uint32_t g_fps_window_frames{};
double g_fps{};

// A proportional UI font from the system, else ImGui's own bitmap font. The window is often 2x the PSP or larger,
// where the 13 px bitmap font is tiny.
std::string system_ui_font() {
    std::vector<std::filesystem::path> candidates;
#if defined(_WIN32)
    if (const char *windir = std::getenv("WINDIR")) candidates.emplace_back(std::filesystem::path(windir) / "Fonts" / "segoeui.ttf");
    candidates.emplace_back("C:/Windows/Fonts/segoeui.ttf");
#elif defined(__APPLE__)
    candidates.emplace_back("/System/Library/Fonts/SFNS.ttf");
    candidates.emplace_back("/System/Library/Fonts/Supplemental/Arial.ttf");
    candidates.emplace_back("/Library/Fonts/Arial.ttf");
#else
    candidates.emplace_back("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
    candidates.emplace_back("/usr/share/fonts/TTF/DejaVuSans.ttf");
    candidates.emplace_back("/usr/share/fonts/dejavu/DejaVuSans.ttf");
    candidates.emplace_back("/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf");
    candidates.emplace_back("/usr/share/fonts/noto/NotoSans-Regular.ttf");
#endif
    for (const auto &path : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec)) return path.string();
    }
    return {};
}

void create_context() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // The event loop owns the cursor (display_window.cpp shows it while overlay_wants_cursor()).
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.BackendPlatformName = "ttnative_sdl3_queue";

    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.FrameRounding = 3.0f;
    const float scale = std::max(1.0f, g_display_scale.load(std::memory_order_relaxed));
    style.ScaleAllSizes(scale);
    ImFont *font = nullptr;
    if (const std::string path = system_ui_font(); !path.empty())
        font = io.Fonts->AddFontFromFileTTF(path.c_str(), std::round(18.0f * scale));
    if (font == nullptr) {
        ImFontConfig config;
        config.SizePixels = std::round(13.0f * scale);
        io.Fonts->AddFontDefault(&config);
    }
    g_context_created = true;
}

bool create_backend(WGPUDevice device, unsigned surface_format, unsigned frames_in_flight) {
    ImGui_ImplWGPU_InitInfo info;
    info.Device = device;
    info.NumFramesInFlight = static_cast<int>(std::max(1u, frames_in_flight));
    info.RenderTargetFormat = static_cast<WGPUTextureFormat>(surface_format);
    info.DepthStencilFormat = WGPUTextureFormat_Undefined;
    if (!ImGui_ImplWGPU_Init(&info)) {
        runtime_log_error("overlay", "ImGui_ImplWGPU_Init failed");
        return false;
    }
    g_backend_format = surface_format;
    runtime_log_line("overlay ready (Dear ImGui " IMGUI_VERSION ", WebGPU)");
    return true;
}

void drain_input() {
    std::vector<InputEvent> events;
    {
        std::lock_guard<std::mutex> guard(g_input_mutex);
        events.swap(g_input_events);
    }
    ImGuiIO &io = ImGui::GetIO();
    for (const InputEvent &event : events) {
        switch (event.kind) {
        case InputKind::MousePos: io.AddMousePosEvent(event.a, event.b); break;
        case InputKind::MouseButton: io.AddMouseButtonEvent(static_cast<int>(event.a), event.b != 0.0f); break;
        case InputKind::MouseWheel: io.AddMouseWheelEvent(event.a, event.b); break;
        case InputKind::Focus: io.AddFocusEvent(event.a != 0.0f); break;
        }
    }
}


void save_value(const char *section, const char *key, const std::string &value) {
    if (!save_tt_configuration_value(section, key, value))
        runtime_log_error("overlay", std::string("could not save ") + section + "." + key + " to the INI");
}

void set_internal_scale(std::uint32_t scale) {
    TtConfiguration &config = tt_configuration_mutable();
    if (config.rendering.internal_resolution_mode == InternalResolutionMode::Scale &&
        config.rendering.internal_scale == scale)
        return;
    config.rendering.internal_resolution_mode = InternalResolutionMode::Scale;
    config.rendering.internal_scale = scale;
    ge_gpu_backend_request_internal_resolution_change();
    save_value("Rendering", "InternalResolutionMode", "Scale");
    save_value("Rendering", "InternalScale", std::to_string(scale));
}

void request_exit() { display_window_request_close(); }

// "4x  1920x1088" for the Render menu; the PSP's own size is marked.
std::string describe_scale(std::uint32_t scale) {
    char text[64];
    std::snprintf(text, sizeof(text), "%ux  %ux%u%s", scale, 480u * scale, 272u * scale,
                  scale == 1u ? "  (PSP)" : "");
    return text;
}

// The current internal resolution as the bar shows it.
std::string current_render_size() {
    const RenderingConfiguration &rendering = tt_configuration().rendering;
    switch (rendering.internal_resolution_mode) {
    case InternalResolutionMode::PspNative: return "1x";
    case InternalResolutionMode::Scale: return std::to_string(rendering.internal_scale) + "x";
    case InternalResolutionMode::Desktop: return "desktop";
    case InternalResolutionMode::Custom: break;
    }
    const InternalResolutionDimensions size = resolve_internal_resolution(rendering);
    return std::to_string(size.width) + "x" + std::to_string(size.height);
}

[[nodiscard]] bool scale_is_current(std::uint32_t scale) {
    const RenderingConfiguration &rendering = tt_configuration().rendering;
    if (rendering.internal_resolution_mode == InternalResolutionMode::PspNative) return scale == 1u;
    return rendering.internal_resolution_mode == InternalResolutionMode::Scale && rendering.internal_scale == scale;
}

// Darkens the game picture behind the open bar so the menus read clearly.
void shade_game_picture() {
    const ImGuiIO &io = ImGui::GetIO();
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize, IM_COL32(0, 0, 0, 110));
}

// FPS badge: drawn straight onto the foreground list, no ImGui window, so it never takes focus or input. Green at
// the game's own 30 frames per second, amber below it.
void draw_fps_badge() {
    if (!tt_configuration().display.show_fps) return;
    char text[32];
    if (g_fps > 0.0)
        std::snprintf(text, sizeof(text), "%.1f fps", g_fps);
    else
        std::snprintf(text, sizeof(text), "-- fps");
    const ImGuiIO &io = ImGui::GetIO();
    const float pad = ImGui::GetFontSize() * 0.4f;
    const ImVec2 size = ImGui::CalcTextSize(text);
    const float top = (g_bar_visible.load(std::memory_order_relaxed) ? ImGui::GetFrameHeight() : 0.0f) + pad * 2.0f;
    const ImVec2 max(io.DisplaySize.x - pad * 2.0f, top + size.y + pad * 2.0f);
    const ImVec2 min(max.x - size.x - pad * 3.0f, top);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(min, max, IM_COL32(12, 12, 16, 170), pad);
    const ImU32 color = g_fps >= 29.0 ? IM_COL32(140, 230, 140, 255) : IM_COL32(255, 200, 90, 255);
    draw->AddText(ImVec2(min.x + pad * 1.5f, min.y + pad), color, text);
}

// The line along the bottom edge while the bar is open.
void draw_bar_status_line() {
    constexpr const char *kText = "Game input is off while this menu is open.  F10 or Esc goes back to the game.";
    const ImGuiIO &io = ImGui::GetIO();
    const ImVec2 size = ImGui::CalcTextSize(kText);
    const float pad = ImGui::GetFontSize() * 0.5f;
    const ImVec2 min(0.0f, io.DisplaySize.y - size.y - pad * 2.0f);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(min, io.DisplaySize, IM_COL32(10, 10, 14, 200));
    draw->AddText(ImVec2((io.DisplaySize.x - size.x) * 0.5f, min.y + pad), IM_COL32(230, 230, 230, 255), kText);
}

constexpr ImGuiWindowFlags kBannerFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;

void draw_startup_banner(Clock::time_point now) {
    if (g_banner_dismissed) return;
    const double age = std::chrono::duration<double>(now - g_first_frame).count();
    if (age >= kBannerSeconds) {
        g_banner_dismissed = true;
        return;
    }
    const float alpha = age > kBannerSeconds - kBannerFadeSeconds
        ? static_cast<float>((kBannerSeconds - age) / kBannerFadeSeconds) : 1.0f;
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                   viewport->Pos.y + viewport->Size.y - viewport->Size.y * 0.06f),
                            ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.72f * alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 12.0f));
    if (ImGui::Begin("Startup banner", nullptr, kBannerFlags)) {
        const auto centered = [](const char *text, float scale, const ImVec4 *color) {
            ImGui::SetWindowFontScale(scale);
            const float width = ImGui::CalcTextSize(text).x;
            ImGui::SetCursorPosX(std::max(ImGui::GetStyle().WindowPadding.x,
                                          (ImGui::GetWindowWidth() - width) * 0.5f));
            if (color != nullptr)
                ImGui::TextColored(*color, "%s", text);
            else
                ImGui::TextUnformatted(text);
        };
        // Lay the lines out once at full width so the window sizes itself, then center each one.
        centered(kProductTitle, 1.6f, nullptr);
        const ImVec4 dim(0.78f, 0.78f, 0.78f, 1.0f);
        centered(kProductSubtitle, 0.9f, &dim);
        ImGui::Spacing();
        const ImVec4 accent(1.0f, 0.85f, 0.35f, 1.0f);
        centered("Press F10 to open settings", 1.0f, &accent);
        ImGui::SetWindowFontScale(1.0f);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void draw_graphics_menu(const char *adapter_name) {
    TtConfiguration &config = tt_configuration_mutable();
    if (ImGui::Checkbox("Show FPS", &config.display.show_fps))
        save_value("Display", "ShowFPS", config.display.show_fps ? "true" : "false");

    int filter = config.display.upscale_filter == DisplayUpscaleFilter::Bilinear ? 1 : 0;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (ImGui::Combo("Upscale filter", &filter, "Nearest\0Bilinear\0")) {
        config.display.upscale_filter = filter == 1 ? DisplayUpscaleFilter::Bilinear : DisplayUpscaleFilter::Nearest;
        save_value("Display", "UpscaleFilter", filter == 1 ? "Bilinear" : "Nearest");
    }
    int aspect = config.display.aspect_mode == DisplayAspectMode::Stretch ? 1 : 0;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (ImGui::Combo("Aspect ratio", &aspect, "Keep 480:272\0Stretch to window\0")) {
        config.display.aspect_mode = aspect == 1 ? DisplayAspectMode::Stretch : DisplayAspectMode::Preserve;
        save_value("Display", "AspectRatio", aspect == 1 ? "Stretch" : "Preserve");
    }
    if (ImGui::Checkbox("Integer scaling", &config.display.integer_scale))
        save_value("Display", "IntegerScale", config.display.integer_scale ? "true" : "false");
    ImGui::TextDisabled("Whole multiples of the internal image only, black bars around it.");
    ImGui::Separator();
    const InternalResolutionDimensions internal = resolve_internal_resolution(config.rendering);
    ImGui::Text("Internal resolution: %ux%u", internal.width, internal.height);
    ImGui::Text("Renderer: %s (Dawn) on %s", g_graphics_api.c_str(), adapter_name != nullptr ? adapter_name : "an unknown adapter");
    // Like Aurora's graphics_api: the API is chosen when the device is created, so a change applies on the next start.
    const std::vector<GraphicsApi> apis = platform_graphics_apis();
    int selected = 0;
    for (std::size_t i = 0; i < apis.size(); ++i)
        if (apis[i] == config.rendering.graphics_api) selected = static_cast<int>(i);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (ImGui::BeginCombo("Graphics API", graphics_api_name(apis[static_cast<std::size_t>(selected)]))) {
        for (std::size_t i = 0; i < apis.size(); ++i) {
            if (ImGui::Selectable(graphics_api_name(apis[i]), static_cast<int>(i) == selected)) {
                config.rendering.graphics_api = apis[i];
                save_value("Rendering", "GraphicsApi", graphics_api_name(apis[i]));
            }
        }
        ImGui::EndCombo();
    }
    if (std::string(graphics_api_name(config.rendering.graphics_api)) != g_graphics_api &&
        config.rendering.graphics_api != GraphicsApi::Auto)
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "Restart the game to switch to %s.",
                           graphics_api_name(config.rendering.graphics_api));
    ImGui::TextDisabled("Settings are saved to %s", config.source_path.filename().string().c_str());
}

void draw_audio_menu() {
    TtConfiguration &config = tt_configuration_mutable();
    int volume = static_cast<int>(std::min<std::uint32_t>(config.audio.volume, 200u));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::SliderInt("Volume", &volume, 0, 200, "%d%%", ImGuiSliderFlags_AlwaysClamp))
        config.audio.volume = static_cast<std::uint32_t>(volume);
    // Save once the slider is let go, not on every step of a drag.
    if (ImGui::IsItemDeactivatedAfterEdit()) save_value("Audio", "Volume", std::to_string(config.audio.volume));
    ImGui::TextDisabled("100%% is the PSP's own mix.");
}

// "Quit the game?" as a fixed window in the middle of the screen (not a popup, so the F10 bar's menus and Esc keep
// their meaning while it is up). Quit closes the window like the title-bar X; the game is not asked to save first.
void draw_quit_window() {
    if (!g_exit_prompt_open.load(std::memory_order_relaxed)) return;
    const ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowFocus();
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_AlwaysAutoResize;
    bool keep = true;
    if (ImGui::Begin("Quit Time Travelers?", &keep, kFlags)) {
        ImGui::TextUnformatted("Anything not saved in the game will be lost.");
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize() * 0.4f));
        const float button = ImGui::CalcTextSize("Keep playing").x + ImGui::GetStyle().FramePadding.x * 4.0f;
        if (ImGui::Button("Quit", ImVec2(button, 0.0f))) {
            keep = false;
            request_exit();
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep playing", ImVec2(button, 0.0f))) keep = false;
    }
    ImGui::End();
    if (!keep) g_exit_prompt_open.store(false, std::memory_order_relaxed);
}

void draw_render_menu() {
    for (const std::uint32_t scale : kInternalScales) {
        const std::string label = describe_scale(scale);
        if (ImGui::MenuItem(label.c_str(), nullptr, scale_is_current(scale))) set_internal_scale(scale);
    }
    ImGui::Separator();
    ImGui::TextDisabled("Size the game is drawn at before it is scaled to the window.");
}

// The F10 bar: game title, then the Render / Graphics / Sound menus, then Close and Quit at the right edge.
void draw_settings_bar(const char *adapter_name) {
    if (!g_bar_visible.load(std::memory_order_relaxed)) return;
    shade_game_picture();
    draw_bar_status_line();
    if (!ImGui::BeginMainMenuBar()) return;

    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f), "%s", kProductTitle);
    ImGui::Dummy(ImVec2(ImGui::GetFontSize() * 0.5f, 0.0f));
    const std::string render_title = "Render: " + current_render_size();
    if (ImGui::BeginMenu(render_title.c_str())) {
        draw_render_menu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Graphics")) {
        draw_graphics_menu(adapter_name);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Sound")) {
        draw_audio_menu();
        ImGui::EndMenu();
    }

    // Right edge: measure both entries and start them where they end flush with the bar.
    constexpr const char *kClose = "Close (F10)";
    constexpr const char *kQuit = "Quit";
    const ImGuiStyle &style = ImGui::GetStyle();
    const float entries = ImGui::CalcTextSize(kClose).x + ImGui::CalcTextSize(kQuit).x +
                          style.ItemSpacing.x * 3.0f + style.WindowPadding.x;
    const float start = ImGui::GetWindowWidth() - entries;
    if (start > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(start);
    if (ImGui::MenuItem(kClose)) g_bar_visible.store(false, std::memory_order_relaxed);
    if (ImGui::MenuItem(kQuit)) g_exit_prompt_open.store(true, std::memory_order_relaxed);
    ImGui::EndMainMenuBar();
}

} // namespace

bool overlay_handle_sdl_event(const SDL_Event &event, float pixel_density, float display_scale) noexcept {
    g_display_scale.store(display_scale > 0.0f ? display_scale : 1.0f, std::memory_order_relaxed);
    const bool open = pointer_needed();
    const float density = pixel_density > 0.0f ? pixel_density : 1.0f;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_F10) {
            if (!event.key.repeat) g_bar_visible.store(!g_bar_visible.load(std::memory_order_relaxed));
            return true;
        }
        if (event.key.key == SDLK_ESCAPE && open) {
            if (g_exit_prompt_open.load(std::memory_order_relaxed))
                g_exit_prompt_open.store(false, std::memory_order_relaxed);
            else
                g_bar_visible.store(false, std::memory_order_relaxed);
            return true;
        }
        return false;
    case SDL_EVENT_KEY_UP:
        return event.key.key == SDLK_F10;
    case SDL_EVENT_MOUSE_MOTION:
        // SDL reports window coordinates; the overlay draws in pixels.
        queue_input(InputKind::MousePos, event.motion.x * density, event.motion.y * density);
        return open;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const int button = event.button.button == SDL_BUTTON_LEFT ? 0 : event.button.button == SDL_BUTTON_RIGHT ? 1 : 2;
        queue_input(InputKind::MousePos, event.button.x * density, event.button.y * density);
        queue_input(InputKind::MouseButton, static_cast<float>(button), event.button.down ? 1.0f : 0.0f);
        return open;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (open) {
            queue_input(InputKind::MouseWheel, event.wheel.x, event.wheel.y);
            return true;
        }
        return false;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        queue_input(InputKind::Focus, 1.0f);
        return false;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        queue_input(InputKind::Focus, 0.0f);
        return false;
    default:
        return false;
    }
}

bool overlay_wants_cursor() noexcept { return pointer_needed(); }

bool overlay_blocks_game_input() noexcept { return pointer_needed(); }

void overlay_render_wgpu(WGPUDevice device, WGPURenderPassEncoder pass, std::uint32_t width, std::uint32_t height,
                         unsigned surface_format, unsigned frames_in_flight, const char *adapter_name,
                         const char *graphics_api) noexcept {
    if (g_backend_failed || device == nullptr || pass == nullptr || width == 0u || height == 0u) return;
    if (!g_context_created) create_context();
    if (g_backend_ready && g_backend_format != surface_format) {
        // The swapchain format changed (new surface): rebuild the pipeline for it.
        ImGui_ImplWGPU_Shutdown();
        g_backend_ready = false;
    }
    if (!g_backend_ready) {
        g_backend_ready = create_backend(device, surface_format, frames_in_flight);
        if (!g_backend_ready) {
            g_backend_failed = true;
            return;
        }
    }
    g_graphics_api = graphics_api != nullptr ? graphics_api : "";

    const Clock::time_point now = Clock::now();
    if (g_first_frame == Clock::time_point{}) g_first_frame = g_last_frame = now;
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime = std::max(1.0f / 1000.0f, std::chrono::duration<float>(now - g_last_frame).count());
    g_last_frame = now;
    drain_input();
    if (g_bar_visible.load(std::memory_order_relaxed)) g_banner_dismissed = true;

    ImGui_ImplWGPU_NewFrame();
    ImGui::NewFrame();
    draw_startup_banner(now);
    draw_fps_badge();
    draw_settings_bar(adapter_name);
    draw_quit_window();
    ImGui::Render();
    if (ImDrawData *draw_data = ImGui::GetDrawData(); draw_data != nullptr && draw_data->CmdListsCount != 0)
        ImGui_ImplWGPU_RenderDrawData(draw_data, pass);
}

void overlay_note_presented_frame() noexcept {
    const Clock::time_point now = Clock::now();
    if (g_fps_window_start == Clock::time_point{}) {
        g_fps_window_start = now;
        g_fps_window_frames = 0u;
        return;
    }
    ++g_fps_window_frames;
    const double seconds = std::chrono::duration<double>(now - g_fps_window_start).count();
    if (seconds >= 0.5) {
        g_fps = static_cast<double>(g_fps_window_frames) / seconds;
        g_fps_window_frames = 0u;
        g_fps_window_start = now;
    }
}

void overlay_shutdown_wgpu() noexcept {
    if (g_backend_ready) ImGui_ImplWGPU_Shutdown();
    g_backend_ready = false;
    g_backend_failed = false;
    if (g_context_created) ImGui::DestroyContext();
    g_context_created = false;
}

} // namespace tt

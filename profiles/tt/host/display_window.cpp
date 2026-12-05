#include "display_window.hpp"
#include "ge_gpu_backend.hpp"
#include "tt_config.hpp"
#include "tt_icon.hpp"
#include "tt_overlay.hpp"
#include "tt_runtime_log.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tt {
namespace {

constexpr std::uint32_t kPspSelect = 0x000001u;
constexpr std::uint32_t kPspStart = 0x000008u;
constexpr std::uint32_t kPspUp = 0x000010u;
constexpr std::uint32_t kPspRight = 0x000020u;
constexpr std::uint32_t kPspDown = 0x000040u;
constexpr std::uint32_t kPspLeft = 0x000080u;
constexpr std::uint32_t kPspLTrigger = 0x000100u;
constexpr std::uint32_t kPspRTrigger = 0x000200u;
constexpr std::uint32_t kPspTriangle = 0x001000u;
constexpr std::uint32_t kPspCircle = 0x002000u;
constexpr std::uint32_t kPspCross = 0x004000u;
constexpr std::uint32_t kPspSquare = 0x008000u;

struct KeyBinding {
    SDL_Keycode key;
    std::uint32_t psp_button;
};

// Keyboard: the same keys PPSSPP uses for this game on this machine (its default controls.ini with the QWERTZ swap),
// so playing in PPSSPP (programs/PpssppHarness/play.mjs) and in TTNative feels the same. Arrows are the D-pad, I/J/K/L
// the analog stick. Both Y and Z give Cross so a QWERTY keyboard works too. Keycodes, not scancodes: the letters
// follow the keyboard layout, as the Win32 virtual keys did.
constexpr KeyBinding kKeyBindings[] = {
    {SDLK_X, kPspCircle},          // confirm in Time Travelers
    {SDLK_Y, kPspCross},           {SDLK_Z, kPspCross},
    {SDLK_A, kPspSquare},
    {SDLK_S, kPspTriangle},
    {SDLK_Q, kPspLTrigger},
    {SDLK_W, kPspRTrigger},
    {SDLK_SPACE, kPspStart},
    {SDLK_V, kPspSelect},
    {SDLK_UP, kPspUp},             {SDLK_DOWN, kPspDown},
    {SDLK_LEFT, kPspLeft},         {SDLK_RIGHT, kPspRight},
};
constexpr SDL_Keycode kStickUp = SDLK_I;
constexpr SDL_Keycode kStickDown = SDLK_K;
constexpr SDL_Keycode kStickLeft = SDLK_J;
constexpr SDL_Keycode kStickRight = SDLK_L;

struct WindowState {
    bool sdl_started{};
    bool video{};
    SDL_Window *window{};
    SDL_MetalView metal_view{};
    NativeWindowSurface surface{};
    DisplayConfiguration configuration{};
    int client_width{480};
    int client_height{272};

    // Published by the event loop, read by the emulation thread.
    std::atomic<std::uint32_t> buttons{0u};
    std::atomic<std::uint32_t> analog{0x8080u};
    std::atomic<bool> focused{false};
    std::atomic<bool> close_requested{false};
    std::atomic<bool> aspect_lock{false};
    std::atomic<std::uint32_t> pixel_width{0u};
    std::atomic<std::uint32_t> pixel_height{0u};

    // Main-thread input state.
    std::vector<SDL_Keycode> held_keys;
    SDL_Gamepad *gamepad{};

    std::mutex mutex;
    // Software frames waiting for the SDL renderer (only when the GPU backend is not presenting).
    std::vector<std::uint32_t> pixels; // 0xAARRGGBB
    std::uint32_t pixel_frame_width{};
    std::uint32_t pixel_frame_height{};
    std::uint64_t frame_index{};
    std::uint64_t drawn_frame_index{};
    SDL_Renderer *renderer{};
    SDL_Texture *texture{};
    std::uint32_t texture_width{};
    std::uint32_t texture_height{};
};

WindowState &window_state() {
    static WindowState state;
    return state;
}

int legacy_configured_scale() {
    const char *text = std::getenv("PSPRECOMP_WINDOW_SCALE");
    if (text == nullptr || *text == '\0') return 0;
    char *end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < 1 || value > 16) return 0;
    return static_cast<int>(value);
}

void resolve_client_size(WindowState &state) {
    const SDL_DisplayID display = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *mode = display != 0 ? SDL_GetDesktopDisplayMode(display) : nullptr;
    const int desktop_width = mode != nullptr ? std::max(1, mode->w) : 1920;
    const int desktop_height = mode != nullptr ? std::max(1, mode->h) : 1080;
    if (state.configuration.fullscreen ||
        state.configuration.resolution_mode == DisplayResolutionMode::Desktop) {
        state.client_width = desktop_width;
        state.client_height = desktop_height;
    } else if (state.configuration.resolution_mode == DisplayResolutionMode::Custom) {
        state.client_width = static_cast<int>(state.configuration.custom_width);
        state.client_height = static_cast<int>(state.configuration.custom_height);
    } else {
        state.client_width = 480;
        state.client_height = 272;
    }
    if (!state.configuration.fullscreen) {
        if (const int scale = legacy_configured_scale(); scale != 0) {
            state.client_width = 480 * scale;
            state.client_height = 272 * scale;
        }
        // Keep the whole window, frame included, on the usable part of the desktop.
        SDL_Rect usable{};
        if (display != 0 && SDL_GetDisplayUsableBounds(display, &usable)) {
            state.client_width = std::clamp(state.client_width, 1, std::max(1, usable.w - 16));
            state.client_height = std::clamp(state.client_height, 1, std::max(1, usable.h - 48));
        }
    }
}

void capture_native_surface(WindowState &state) {
    NativeWindowSurface surface{};
    const SDL_PropertiesID props = SDL_GetWindowProperties(state.window);
#if defined(SDL_PLATFORM_WIN32)
    surface.kind = NativeWindowSurface::Kind::Win32;
    surface.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
    surface.window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(SDL_PLATFORM_MACOS)
    // The Metal view and its CAMetalLayer have to be made on the main thread; Dawn presents into the layer from the
    // emulation thread.
    state.metal_view = SDL_Metal_CreateView(state.window);
    if (state.metal_view != nullptr) {
        surface.kind = NativeWindowSurface::Kind::MetalLayer;
        surface.window = SDL_Metal_GetLayer(state.metal_view);
    }
#elif defined(SDL_PLATFORM_LINUX)
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver != nullptr && std::strcmp(driver, "wayland") == 0) {
        surface.kind = NativeWindowSurface::Kind::Wayland;
        surface.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        surface.window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else if (driver != nullptr && std::strcmp(driver, "x11") == 0) {
        surface.kind = NativeWindowSurface::Kind::Xlib;
        surface.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        surface.x11_window =
            static_cast<std::uint64_t>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    }
#endif
    (void)props;
    state.surface = surface;
    if (surface.kind == NativeWindowSurface::Kind::None)
        runtime_log_error("window", "no native surface for this SDL video driver; the GPU cannot present");
}

void update_pixel_size(WindowState &state) {
    int width = 0, height = 0;
    if (state.window != nullptr) SDL_GetWindowSizeInPixels(state.window, &width, &height);
    state.pixel_width.store(static_cast<std::uint32_t>(std::max(0, width)), std::memory_order_relaxed);
    state.pixel_height.store(static_cast<std::uint32_t>(std::max(0, height)), std::memory_order_relaxed);
}

bool key_held(const WindowState &state, SDL_Keycode key) {
    return std::find(state.held_keys.begin(), state.held_keys.end(), key) != state.held_keys.end();
}

// Analog sticks arrive as signed 16-bit and leave as the PSP's 0..255 with 128 at rest. The dead zone is applied
// before the rescale so the rest position is exactly 128.
std::uint8_t stick_to_psp(std::int16_t value) noexcept {
    constexpr int kDeadZone = 7849; // XInput's documented left-stick figure
    int magnitude = std::abs(static_cast<int>(value));
    if (magnitude <= kDeadZone) return 128u;
    magnitude = std::min(32767, (magnitude - kDeadZone) * 32767 / (32767 - kDeadZone));
    const int signed_value = value < 0 ? -magnitude : magnitude;
    return static_cast<std::uint8_t>(std::clamp(128 + signed_value * 127 / 32767, 0, 255));
}

void publish_input(WindowState &state) {
    std::uint32_t buttons = 0u;
    for (const KeyBinding &binding : kKeyBindings)
        if (key_held(state, binding.key)) buttons |= binding.psp_button;
    int move_x = 0, move_y = 0;
    if (key_held(state, kStickLeft)) move_x -= 1;
    if (key_held(state, kStickRight)) move_x += 1;
    if (key_held(state, kStickUp)) move_y -= 1;
    if (key_held(state, kStickDown)) move_y += 1;
    std::uint8_t analog_x = static_cast<std::uint8_t>(std::clamp(128 + move_x * 127, 0, 255));
    std::uint8_t analog_y = static_cast<std::uint8_t>(std::clamp(128 + move_y * 127, 0, 255));

    if (SDL_Gamepad *pad = state.gamepad) {
        // Positional layout: south = Cross, east = Circle, west = Square, north = Triangle.
        const auto held = [pad](SDL_GamepadButton button) { return SDL_GetGamepadButton(pad, button); };
        if (held(SDL_GAMEPAD_BUTTON_SOUTH)) buttons |= kPspCross;
        if (held(SDL_GAMEPAD_BUTTON_EAST)) buttons |= kPspCircle;
        if (held(SDL_GAMEPAD_BUTTON_WEST)) buttons |= kPspSquare;
        if (held(SDL_GAMEPAD_BUTTON_NORTH)) buttons |= kPspTriangle;
        if (held(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) buttons |= kPspLTrigger;
        if (held(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) buttons |= kPspRTrigger;
        if (held(SDL_GAMEPAD_BUTTON_START)) buttons |= kPspStart;
        if (held(SDL_GAMEPAD_BUTTON_BACK)) buttons |= kPspSelect;
        if (held(SDL_GAMEPAD_BUTTON_DPAD_UP)) buttons |= kPspUp;
        if (held(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) buttons |= kPspDown;
        if (held(SDL_GAMEPAD_BUTTON_DPAD_LEFT)) buttons |= kPspLeft;
        if (held(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) buttons |= kPspRight;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000) buttons |= kPspLTrigger;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000) buttons |= kPspRTrigger;
        // SDL's stick Y grows downwards like the PSP's.
        const std::uint8_t pad_x = stick_to_psp(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX));
        const std::uint8_t pad_y = stick_to_psp(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
        if (pad_x != 128u || pad_y != 128u) {
            analog_x = pad_x;
            analog_y = pad_y;
        }
    }
    state.buttons.store(buttons, std::memory_order_relaxed);
    state.analog.store(static_cast<std::uint32_t>(analog_x) | (static_cast<std::uint32_t>(analog_y) << 8u),
                       std::memory_order_relaxed);
}

void handle_event(WindowState &state, const SDL_Event &event) {
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        state.close_requested.store(true, std::memory_order_relaxed);
        return;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        state.focused.store(true, std::memory_order_relaxed);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        state.focused.store(false, std::memory_order_relaxed);
        state.held_keys.clear();
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
        update_pixel_size(state);
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (state.gamepad == nullptr) state.gamepad = SDL_OpenGamepad(event.gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (state.gamepad != nullptr && SDL_GetGamepadID(state.gamepad) == event.gdevice.which) {
            SDL_CloseGamepad(state.gamepad);
            state.gamepad = nullptr;
        }
        break;
    default:
        break;
    }
    // The overlay sees input first: F10, and the mouse and Escape while its bar is open.
    if (overlay_handle_sdl_event(event, state.window != nullptr ? SDL_GetWindowPixelDensity(state.window) : 1.0f,
                                 state.window != nullptr ? SDL_GetWindowDisplayScale(state.window) : 1.0f))
        return;
    if (event.type == SDL_EVENT_KEY_DOWN) {
        if (!key_held(state, event.key.key)) state.held_keys.push_back(event.key.key);
    } else if (event.type == SDL_EVENT_KEY_UP) {
        state.held_keys.erase(std::remove(state.held_keys.begin(), state.held_keys.end(), event.key.key),
                              state.held_keys.end());
    }
}

// The window title: the product name only, the same one the startup banner and the F10 bar show.
constexpr const char *kWindowTitle = "Time Travelers: Recompilation";

// The game hides the pointer (nothing in it is pointed at), the F10 bar shows it.
void update_cursor() {
    const bool want = overlay_wants_cursor();
    if (want != SDL_CursorVisible()) {
        if (want) SDL_ShowCursor(); else SDL_HideCursor();
    }
}

// Shows software frames when no GPU backend presents (Dawn found no adapter): SDL's own renderer, main thread only.
void draw_software_frame(WindowState &state) {
    if (ge_gpu_backend_presenter_active()) return;
    std::lock_guard<std::mutex> guard(state.mutex);
    if (state.frame_index == state.drawn_frame_index || state.pixels.empty()) return;
    if (state.renderer == nullptr) {
        state.renderer = SDL_CreateRenderer(state.window, nullptr);
        if (state.renderer == nullptr) return;
        runtime_log_line(std::string("window: SDL renderer fallback ") + SDL_GetRendererName(state.renderer));
    }
    if (state.texture == nullptr || state.texture_width != state.pixel_frame_width ||
        state.texture_height != state.pixel_frame_height) {
        if (state.texture != nullptr) SDL_DestroyTexture(state.texture);
        state.texture = SDL_CreateTexture(state.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                          static_cast<int>(state.pixel_frame_width),
                                          static_cast<int>(state.pixel_frame_height));
        state.texture_width = state.pixel_frame_width;
        state.texture_height = state.pixel_frame_height;
        if (state.texture == nullptr) return;
    }
    SDL_SetTextureScaleMode(state.texture, tt_configuration().display.upscale_filter == DisplayUpscaleFilter::Bilinear
                                               ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_UpdateTexture(state.texture, nullptr, state.pixels.data(), static_cast<int>(state.pixel_frame_width * 4u));
    int width = 0, height = 0;
    SDL_GetCurrentRenderOutputSize(state.renderer, &width, &height);
    const PresentationRectangle rect = calculate_presentation_rectangle(
        static_cast<std::uint32_t>(std::max(0, width)), static_cast<std::uint32_t>(std::max(0, height)),
        state.pixel_frame_width, state.pixel_frame_height,
        state.aspect_lock.load(std::memory_order_relaxed) ? DisplayAspectMode::Preserve
                                                          : tt_configuration().display.aspect_mode,
        tt_configuration().display.integer_scale);
    SDL_SetRenderDrawColor(state.renderer, 0, 0, 0, 255);
    SDL_RenderClear(state.renderer);
    const SDL_FRect destination{static_cast<float>(rect.x), static_cast<float>(rect.y),
                                static_cast<float>(rect.width), static_cast<float>(rect.height)};
    SDL_RenderTexture(state.renderer, state.texture, nullptr, &destination);
    SDL_RenderPresent(state.renderer);
    state.drawn_frame_index = state.frame_index;
}

struct EmulationThread {
    const std::function<int()> *body{};
    int result{};
    std::atomic<bool> done{false};
};

int SDLCALL emulation_entry(void *data) {
    auto *thread = static_cast<EmulationThread *>(data);
    thread->result = (*thread->body)();
    thread->done.store(true, std::memory_order_release);
    // Wake the event loop so it notices at once.
    SDL_Event wake{};
    wake.type = SDL_EVENT_USER;
    SDL_PushEvent(&wake);
    return thread->result;
}

} // namespace

bool display_window_enabled() {
    static const bool enabled = [] {
        const char *text = std::getenv("PSPRECOMP_WINDOW");
        if (text != nullptr && *text != '\0') return std::string(text) != "0";
        const TtConfiguration &configuration = tt_configuration();
        return configuration.initialized && configuration.display.enabled;
    }();
    return enabled;
}

void display_window_start() {
    WindowState &state = window_state();
    if (state.sdl_started) return;
    state.configuration = tt_configuration().display;
    SDL_SetHint(SDL_HINT_APP_NAME, "TTNative");
    const SDL_InitFlags flags = SDL_INIT_AUDIO |
        (display_window_enabled() ? (SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD) : 0u);
    if (!SDL_Init(flags)) {
        runtime_log_error("SDL_Init", SDL_GetError());
        std::cerr << "[window] SDL_Init failed: " << SDL_GetError() << "\n";
        // Audio alone is still useful headless.
        if (!SDL_Init(SDL_INIT_AUDIO)) return;
        state.sdl_started = true;
        return;
    }
    state.sdl_started = true;
    if (!display_window_enabled()) return;
    state.video = true;

    resolve_client_size(state);
    SDL_WindowFlags window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#if defined(SDL_PLATFORM_MACOS)
    window_flags |= SDL_WINDOW_METAL;
#endif
    state.window = SDL_CreateWindow(kWindowTitle, state.client_width, state.client_height, window_flags);
    if (state.window == nullptr) {
        runtime_log_error("SDL_CreateWindow", SDL_GetError());
        std::cerr << "[window] SDL_CreateWindow failed: " << SDL_GetError() << "\n";
        state.video = false;
        return;
    }
    if (state.configuration.fullscreen) SDL_SetWindowFullscreen(state.window, true);
    SDL_ShowWindow(state.window);
    SDL_RaiseWindow(state.window);
    state.focused.store(true, std::memory_order_relaxed);
    update_pixel_size(state);
    capture_native_surface(state);
    // A pad that is already plugged in.
    int count = 0;
    if (SDL_JoystickID *pads = SDL_GetGamepads(&count)) {
        if (count > 0) state.gamepad = SDL_OpenGamepad(pads[0]);
        SDL_free(pads);
    }
    runtime_log_line(std::string("window: SDL ") + SDL_GetCurrentVideoDriver() + " " +
                     std::to_string(state.client_width) + "x" + std::to_string(state.client_height));
}

int display_window_run(const std::function<int()> &emulation) {
    WindowState &state = window_state();
    if (!state.sdl_started) return emulation();
    EmulationThread thread_state{};
    thread_state.body = &emulation;
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER,
                           reinterpret_cast<void *>(&emulation_entry));
    SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "TTNative emulation");
    SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_USERDATA_POINTER, &thread_state);
    // The generated code and the guest's deep call chains run on this thread; the old main thread had 64 MiB.
    SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, 64ll * 1024ll * 1024ll);
    SDL_Thread *thread = SDL_CreateThreadWithProperties(props);
    SDL_DestroyProperties(props);
    if (thread == nullptr) {
        runtime_log_error("SDL_CreateThread", SDL_GetError());
        return emulation();
    }

    while (!thread_state.done.load(std::memory_order_acquire)) {
        if (!state.video) {
            SDL_Delay(20);
            continue;
        }
        SDL_Event event{};
        if (SDL_WaitEventTimeout(&event, 4)) {
            handle_event(state, event);
            while (SDL_PollEvent(&event)) handle_event(state, event);
        }
        publish_input(state);
        update_cursor();
        draw_software_frame(state);
    }
    SDL_WaitThread(thread, nullptr);
    return thread_state.result;
}

void display_window_set_icon(const std::filesystem::path &icon0_png) {
    WindowState &state = window_state();
    if (state.window == nullptr) return;
    // 256 px: the system scales it for the title bar, the task bar and Alt-Tab.
    SDL_Surface *icon = load_game_icon(icon0_png, 256);
    if (icon == nullptr) {
        runtime_log_line("window: no game icon at " + icon0_png.string());
        return;
    }
    SDL_SetWindowIcon(state.window, icon);
    SDL_DestroySurface(icon);
}

void display_window_set_aspect_lock(bool locked) noexcept {
    window_state().aspect_lock.store(locked, std::memory_order_relaxed);
}

bool display_window_aspect_lock() noexcept {
    return window_state().aspect_lock.load(std::memory_order_relaxed);
}

void display_window_present(const psprecomp::GuestMemory &memory, const FramebufferDescription &description) {
    if (!display_window_enabled() || description.address == 0u || description.width == 0u ||
        description.height == 0u || description.stride == 0u)
        return;
    std::vector<std::byte> rgba;
    try {
        rgba = decode_framebuffer_rgba(memory, description);
    } catch (const std::exception &) {
        // A transient framebuffer pointer outside EDRAM must never take the host down; the last frame stays.
        return;
    }
    display_window_present_rgba(rgba, description.width, description.height);
}

void display_window_present_rgba(std::span<const std::byte> rgba, std::uint32_t width, std::uint32_t height) {
    if (!display_window_enabled() || width == 0u || height == 0u) return;
    const std::size_t pixel_count = static_cast<std::size_t>(width) * height;
    if (rgba.size() < pixel_count * 4u) return;
    if (ge_gpu_backend_present_rgba(rgba, width, height, display_window_aspect_lock())) return;
    WindowState &state = window_state();
    std::lock_guard<std::mutex> guard(state.mutex);
    state.pixel_frame_width = width;
    state.pixel_frame_height = height;
    state.pixels.resize(pixel_count);
    for (std::size_t index = 0u; index < pixel_count; ++index) {
        std::uint32_t source = 0u;
        std::memcpy(&source, rgba.data() + index * 4u, sizeof(source));
        // RGBA bytes -> 0xAARRGGBB
        state.pixels[index] = 0xFF000000u | ((source & 0xFFu) << 16u) | (source & 0xFF00u) |
                              ((source >> 16u) & 0xFFu);
    }
    ++state.frame_index;
}

std::uint32_t display_window_buttons() { return display_window_input().buttons; }

void display_window_analog(std::uint8_t &x, std::uint8_t &y) {
    const HostInputState input = display_window_input();
    x = input.analog_x;
    y = input.analog_y;
}

HostInputState display_window_input() {
    HostInputState input{};
    if (!display_window_enabled()) return input;
    WindowState &state = window_state();
    if (!state.focused.load(std::memory_order_relaxed)) return input;
    // While the F10 bar or a prompt is open, clicks and keys belong to it; the game sees an idle pad.
    if (overlay_blocks_game_input()) return input;
    input.buttons = state.buttons.load(std::memory_order_relaxed);
    const std::uint32_t analog = state.analog.load(std::memory_order_relaxed);
    input.analog_x = static_cast<std::uint8_t>(analog & 0xFFu);
    input.analog_y = static_cast<std::uint8_t>((analog >> 8u) & 0xFFu);
    return input;
}

bool display_window_close_requested() {
    return display_window_enabled() && window_state().close_requested.load(std::memory_order_relaxed);
}

void display_window_request_close() noexcept {
    window_state().close_requested.store(true, std::memory_order_relaxed);
}

void display_window_hold_until_closed() {
    WindowState &state = window_state();
    if (!display_window_enabled() || state.window == nullptr) return;
    const char *hold = std::getenv("PSPRECOMP_WINDOW_HOLD");
    if (hold != nullptr && std::string(hold) == "0") return;
    while (!state.close_requested.load(std::memory_order_relaxed))
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

void display_window_shutdown() {
    WindowState &state = window_state();
    if (state.texture != nullptr) SDL_DestroyTexture(state.texture);
    if (state.renderer != nullptr) SDL_DestroyRenderer(state.renderer);
    state.texture = nullptr;
    state.renderer = nullptr;
    if (state.gamepad != nullptr) SDL_CloseGamepad(state.gamepad);
    state.gamepad = nullptr;
    if (state.metal_view != nullptr) SDL_Metal_DestroyView(state.metal_view);
    state.metal_view = nullptr;
    if (state.window != nullptr) SDL_DestroyWindow(state.window);
    state.window = nullptr;
    state.surface = {};
    if (state.sdl_started) SDL_Quit();
    state.sdl_started = false;
}

NativeWindowSurface display_window_native_surface() { return window_state().surface; }

WindowPixelSize display_window_pixel_size() {
    const WindowState &state = window_state();
    return {state.pixel_width.load(std::memory_order_relaxed), state.pixel_height.load(std::memory_order_relaxed)};
}

} // namespace tt

#pragma once

#include "framebuffer_capture.hpp"
#include "psprecomp/guest_memory.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>

namespace tt {

// The host window, input and event loop, on SDL3 (Windows, Linux, macOS).
//
// SDL wants its window and event pump on the process's main thread (macOS requires it), so the main thread runs the
// event loop and the emulation runs on a second thread with a large stack (display_window_run). The emulation thread
// renders and presents through the GPU backend, which draws into the window's native surface; it only reads input
// snapshots that the event loop publishes.
//
// Enabled by Display.Enabled or PSPRECOMP_WINDOW=1. Without a window the host stays headless (SDL still provides
// audio). PSPRECOMP_WINDOW_SCALE=N overrides the windowed client size with N times 480x272.
[[nodiscard]] bool display_window_enabled();

// Main thread, before display_window_run: initializes SDL and opens the window so the GPU backend finds its surface.
void display_window_start();

// Main thread: runs `emulation` on its own thread (64 MiB stack) and pumps window events until it returns. Returns
// its result.
int display_window_run(const std::function<int()> &emulation);

// Publishes one PSP display frame decoded from guest memory (software GE path).
void display_window_present(const psprecomp::GuestMemory &memory,
                            const FramebufferDescription &description);

// Publishes a tightly packed RGBA8 host frame.
void display_window_present_rgba(std::span<const std::byte> rgba,
                                 std::uint32_t width,
                                 std::uint32_t height);

// Pins the next frames to the source aspect, black-barred, whatever Display.AspectRatio says (full-motion video: a
// 480x272 movie frame has no more image at the sides, so filling a wider window can only stretch it).
void display_window_set_aspect_lock(bool locked) noexcept;
[[nodiscard]] bool display_window_aspect_lock() noexcept;

// Live PSP button mask from the keyboard and the first gamepad, or 0 when the window is unfocused or the F10 bar is
// open. ORed with the scripted vblank pulses.
[[nodiscard]] std::uint32_t display_window_buttons();

// Analog stick (128,128 when centered).
void display_window_analog(std::uint8_t &x, std::uint8_t &y);

struct HostInputState {
    std::uint32_t buttons{};
    std::uint8_t analog_x{128u};
    std::uint8_t analog_y{128u};
};
[[nodiscard]] HostInputState display_window_input();

// True once the user closed the window (or chose Quit in the F10 bar).
[[nodiscard]] bool display_window_close_requested();
void display_window_request_close() noexcept;

// Emulation thread, after the run: keeps the last frame on screen until the window is closed. PSPRECOMP_WINDOW_HOLD=0
// returns at once.
void display_window_hold_until_closed();

// Main thread, after display_window_start: sets the window and task-bar icon from the game's PSP_GAME/ICON0.PNG
// (host/tt_icon.hpp). Nothing happens when the file is missing.
void display_window_set_icon(const std::filesystem::path &icon0_png);

// Main thread, after display_window_run: closes the window and shuts SDL down.
void display_window_shutdown();

// What the GPU backend needs to create a WebGPU surface for the window: the platform's native handles, captured on
// the main thread when the window opened. `kind` None means headless.
struct NativeWindowSurface {
    enum class Kind : std::uint8_t { None, Win32, Xlib, Wayland, MetalLayer };
    Kind kind{Kind::None};
    void *display{};       // HINSTANCE, X11 Display*, wl_display*
    void *window{};        // HWND, wl_surface*, CAMetalLayer*
    std::uint64_t x11_window{};
};
[[nodiscard]] NativeWindowSurface display_window_native_surface();

// Current drawable size of the window in pixels (0 when headless or minimized).
struct WindowPixelSize {
    std::uint32_t width{};
    std::uint32_t height{};
};
[[nodiscard]] WindowPixelSize display_window_pixel_size();

} // namespace tt

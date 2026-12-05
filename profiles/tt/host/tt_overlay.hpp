#pragma once

#include <cstdint>

union SDL_Event;
typedef struct WGPUDeviceImpl *WGPUDevice;
typedef struct WGPURenderPassEncoderImpl *WGPURenderPassEncoder;

namespace tt {

// Host overlay drawn with Dear ImGui over the swapchain image, after the game frame and before Present:
//   - the startup banner (game title and the F10 shortcut) for the first seconds of the run,
//   - the FPS counter (Display.ShowFPS), top right,
//   - the F10 settings bar: render (internal) resolution, graphics (incl. the graphics API), sound, close, quit.
// The feature set was asked for to match the One Piece Unlimited Cruise recompilations (an F10 bar, an FPS counter, a
// resolution menu, a startup banner). Their runtime is GPL-3.0 and this profile is MIT, so this file is written from
// that behaviour only, not from their source (docs/SOURCE_PROVENANCE.md).
//
// Two threads take part. The SDL event loop (main thread, display_window.cpp) passes every event to
// overlay_handle_sdl_event; the overlay only queues them. The emulation thread presents the GPU frame and calls
// overlay_render_wgpu, which drains the queue, builds the ImGui frame and records its draws. ImGui itself is only
// touched on the emulation thread.

// Event loop. Returns true when the overlay consumed the event (F10, Escape while the bar is open, the mouse while the
// bar is open). `pixel_density` converts SDL window coordinates to pixels; `display_scale` sizes the UI font.
[[nodiscard]] bool overlay_handle_sdl_event(const SDL_Event &event, float pixel_density, float display_scale) noexcept;

// Event loop: true while the pointer is needed (bar or a prompt open).
[[nodiscard]] bool overlay_wants_cursor() noexcept;

// Any thread: true while the bar or a prompt is open; the pad and keyboard then read as idle to the game.
[[nodiscard]] bool overlay_blocks_game_input() noexcept;

// Emulation thread, inside the GPU present pass: builds the overlay frame for a width x height swapchain image and
// records it into `pass`. `surface_format` is the swapchain's WGPUTextureFormat. The first call creates the ImGui
// context and its WebGPU pipeline.
void overlay_render_wgpu(WGPUDevice device, WGPURenderPassEncoder pass, std::uint32_t width, std::uint32_t height,
                         unsigned surface_format, unsigned frames_in_flight, const char *adapter_name,
                         const char *graphics_api) noexcept;

// Emulation thread, after a successful Present. Counts presented frames for the FPS counter.
void overlay_note_presented_frame() noexcept;

// Emulation thread, before the GPU device goes away.
void overlay_shutdown_wgpu() noexcept;

} // namespace tt

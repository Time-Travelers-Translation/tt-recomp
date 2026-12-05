#pragma once
#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <string>

namespace tt {
void install_profile(psprecomp::Runtime &runtime, std::uint32_t user_arena_start);

// Installs the timer-interrupt stand-in that keeps a purely computational guest
// loop from starving the PSP threads it is waiting on.
void install_starvation_preemption();

// Prints how much of the emulated UMD was served from real files and how much
// was silently zero-filled because no registered file covered the sector.
void report_disc_read_stats();

// Prints how each vblank reached the window: the Vulkan swapchain, or a GDI
// blit of the guest framebuffer the software GE filled.  The second number is
// what decides whether PSPRECOMP_GE_GPU_SKIP_DISPLAYED_RASTER is safe.
void report_present_stats();

// Prints every PSP thread with its state, wait reason and resume PC (shutdown diagnostics).
void report_thread_states();
[[nodiscard]] bool run_profile_self_tests(std::string &error);
}

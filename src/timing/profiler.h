// Sampling profiler for the game's main (render/present) thread.
//
// Enabled with [Diagnostics] Profiler=1 in FableVulkanEnhanced.ini. A background thread
// suspends the main thread about 1000 times a second, records where it is (EIP) and which
// functions it is inside (call return addresses found on its stack), and every 60 seconds
// appends a report to FableVulkanEnhanced.profile.log:
//   - time per module (Fable.exe, DXVK, drivers, Windows waits, ...)
//   - hottest code locations (exclusive time)
//   - Fable.exe functions with the most time spent inside them, callees included
// Nothing is changed in the game; the overhead is a few percent at most.
#pragma once
struct IDirect3DDevice9;

namespace fve {
// Call from the game's present path, on the thread to profile. Starts once if enabled.
void ProfilerFrame();
// GPU timestamps around each frame and the CPU time spent pacing and inside Present.
void ProfilerGpuBeforePresent(IDirect3DDevice9* dev);
void ProfilerGpuAfterPresent(IDirect3DDevice9* dev);
void ProfilerPresentCosts(double paceMs, double presentMs);
void ProfilerDeviceGone();
// Back buffer size and present interval of a new device or Reset (starts a new report).
void ProfilerSetMode(unsigned w, unsigned h, unsigned interval);
}

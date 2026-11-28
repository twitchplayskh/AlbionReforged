# Verification report — build 0.1.0 (2026-11-17)

Test system: the user's PC, with an RTX 4070, a 3840×2160 high-refresh primary monitor and
Windows 11. The game is Steam Fable.exe, SHA-256 `41dc9109…09ac10`. The tests were run
remotely: the game was launched through Steam, then results were read from screenshots and
`FableVulkanEnhanced.log`.

Status key: **LIVE** = observed in the running game; **STATIC** = compiled, and the patch sites
were verified against the executable bytes, but the feature was not exercised in play;
**NO** = not implemented.

| Feature | Status | Evidence |
|---|---|---|
| d3d9.dll proxy loads, no ASI loader, exe untouched | LIVE | log: `compat: recognised Fable TLC Steam`; Fable.exe hash unchanged |
| Vulkan through DXVK | LIVE | log: `VULKAN ACTIVE - DXVK device confirmed … GPU: NVIDIA GeForce RTX 4070 (Vulkan 1.4.357)`, read through DXVK's `ID3D9VkInteropDevice` and `vkGetPhysicalDeviceProperties`; title screen, main menu and Options rendered |
| Original D3D9 fallback | STATIC | `VulkanRenderer=off` loads `%SystemRoot%\SysWOW64\d3d9.dll`; there is also an automatic fallback if DXVK or the Vulkan loader is missing. Not yet launched that way |
| Renderer choice persisted / restart semantics | STATIC | read once at the first D3D call (`EnsureBackend`), stored in the ini |
| Modern fullscreen (borderless) | LIVE | exclusive 1024×768 request turned into a 3840×2160 borderless window; survived the game's own `Reset`; no mode switch |
| Aspect-correct borderless scaling | STATIC | added after the live run (the first run stretched 4:3 to 16:9) |
| Improved frame pacing | LIVE | GPU run-ahead bound to one frame (event queries); log at ~240 fps: mean 4.15 ms, jitter 0.35–0.46 ms, `gpuWaits` rising every frame |
| Frame-rate limiter | STATIC | waitable timer + spin, anchored schedule; not yet run with a cap |
| Smooth Menu Cursor | PARTIAL LIVE | `CMouseCursor::ProcessEvent` hook ran in the front end: 1,728 cursor events, gain self-calibrated to exactly 1.0, predicted frames applied. Not yet observed in the in-game (15 Hz) menus, which is where it matters |
| UI Refresh Rate | STATIC | caps the per-frame cursor prediction (log shows `rate<=144Hz`) |
| Enhanced Camera Smoothing | STATIC | both `CMainGameComponent::Render` call sites verified and patched (log); needs a loaded save to produce its `camera:` comparison line (ours vs retail interpolation jitter) |
| Experimental Render Interpolation | STATIC | off by default; tick-phase and front-end clock call sites verified |
| Native Advanced Graphics menu | NO | see `MENU_INTEGRATION.md`; settings live in the ini for now |
| Crash logging | LIVE | caught and diagnosed a crash in the first build (a pure-virtual call that GCC devirtualised to `call 0`), now fixed |

Not yet tested: new game, loading saves, region loads, cutscenes, combat, Alt-Tab, resolution
change, long sessions, D3D9 fallback, limiter values, every setting toggled at runtime.

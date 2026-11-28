// Modern fullscreen handling: exclusive fullscreen requests become a borderless window that
// covers the monitor the game window is on. The back buffer keeps the resolution the game
// asked for and is scaled by the presentation engine, so the image is unchanged; there is
// no display-mode switch, so Alt-Tab and multi-monitor setups behave like modern games.
#pragma once
#include <d3d9.h>

namespace fve {

struct FullscreenState {
    bool borderlessActive = false;
    HWND window = nullptr;
    LONG savedStyle = 0, savedExStyle = 0;
    bool savedValid = false;
};

// Adjusts parameters in place before CreateDevice/Reset. Returns true if converted.
// `force`: convert even with the setting off (the requested size is not a real display mode).
bool PrepareModernFullscreen(D3DPRESENT_PARAMETERS* pp, HWND focusWindow, bool force = false);
// After a successful CreateDevice/Reset: positions the window for the converted mode.
void ApplyWindowForMode(const D3DPRESENT_PARAMETERS& pp, HWND focusWindow);
const FullscreenState& GetFullscreenState();
void EnableDpiAwareness();
// Destination rectangle that fits the back buffer into the window with its aspect ratio.
bool AspectFitRect(const D3DPRESENT_PARAMETERS& pp, HWND focus, RECT* out);

}  // namespace fve

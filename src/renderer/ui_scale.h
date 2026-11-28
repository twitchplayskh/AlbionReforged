// UI Scale: lays the 2D interface (NUI menus, HUD, subtitles, text) out for a smaller
// "virtual" screen and maps that space onto the full back buffer, so every element grows by
// the same factor and stays sharp.
//
// Fable's 2D code obtains the screen size from one function, CDisplay::GetScreenSize
// (0x9BEDC0); everything 2D (layout caches, pixel<->virtual conversions, and the final
// pixel->clip mapping in the text, sprite and 2D renderers) derives from it. That function
// is redirected to report the virtual size to 2D callers, while the 3D renderer, render
// targets, occlusion and the profile's resolution defaults keep the real size (identified by
// return address). The two places that turn a 2D rectangle into a D3D viewport are scaled back
// to real pixels.
#pragma once

namespace fve {
void InstallUiScale();
float UiScaleFactor();   // 1 when inactive
// Interface size for a w x h target; false when UI Scale is off or does not change it.
void UiScaleSetBackBuffer(int w, int h);   // device creation / reset
bool UiScaleVirtualSize(int w, int h, int& vw, int& vh);
// Screen size the game's 2D code works in (the virtual size while UI Scale is on); false if unknown.
bool UiScreenSize2D(int& w, int& h);
}

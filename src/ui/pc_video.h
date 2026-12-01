// The mod's settings in the in-game (keyboard and mouse) Options -> Video Options page,
// below the game's own rows, and the game's Apply / Cancel for that page.
#pragma once
namespace fve {
void InstallPcVideo();
void PcVideoFrame();
// The page is open: its Screen Aspect Ratio row shows `value` (the resolution changed it).
bool PcVideoShowAspect(int value);
bool PcVideoShowResolution(int value);   // same for the Resolution slider
}  // namespace fve

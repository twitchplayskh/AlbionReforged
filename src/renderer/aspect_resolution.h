// Screen Aspect Ratio -> resolution. Choosing 4:3 switches the resolution to the 4:3 one of
// the same height (e.g. 3840x2160 -> 2880x2160), so the game lays out and draws a genuine 4:3
// picture (HUD included), shown pillarboxed. Choosing 16:9 switches back the same way.
#pragma once
namespace fve {
void InstallAspectResolution();
// Called by the Video Options Apply hook before the game applies: moves the profile's
// resolution to the one matching the Screen Aspect Ratio (4:3 or 16:9) at the same height.
void AdjustResolutionForAspect(void* profile);

}

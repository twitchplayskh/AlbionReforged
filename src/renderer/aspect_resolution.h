// Screen Aspect Ratio -> resolution. The aspect setting decides which resolutions can be chosen:
// 4:3 offers only 4:3 ones (up to 2880x2160 on a 4K screen), 16:9 only 16:9 ones (up to
// 3840x2160), Auto the monitor's shape. Choosing an aspect moves the resolution to that shape at
// the same height, so the game lays out and draws a genuine 4:3 picture, shown pillarboxed.
#pragma once
namespace fve {
void InstallAspectResolution();
// Called by the Video Options Apply hook and on profile load: moves the profile's resolution to
// the one matching the Screen Aspect Ratio at the same height.
void AdjustResolutionForAspect(void* profile, bool profileLoad = false);
}

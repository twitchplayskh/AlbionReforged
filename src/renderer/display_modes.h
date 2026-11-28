// Resolution list offered to the game.
//
// Fable lists every display mode Direct3D reports (CUserProfileManager ApplyVideoValues ->
// 0x9C02D0, filtered only by a minimum size and a 32767x32767 maximum). Modern monitors
// report few or no 4:3 modes and nothing like 2880x2160, so the game's Resolution option
// can't reach them. With Modern Fullscreen the game draws into a borderless window and the
// back buffer can be any size, so we add the standard 16:9 and 4:3 resolutions up to 4K to
// the list. With exclusive fullscreen only the monitor's real modes are offered, because
// those are the only ones the display can switch to.
#pragma once
#include <d3d9.h>
#include <vector>

namespace fve {
// Mode list for (adapter, format): the backend's modes, plus the synthetic ones when
// borderless presentation will be used.
const std::vector<D3DDISPLAYMODE>& ModesFor(IDirect3D9* real, UINT adapter, D3DFORMAT fmt);
}  // namespace fve

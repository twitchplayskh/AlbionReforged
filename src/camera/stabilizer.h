// Walking Camera Bob: steadies the vertical motion of the third-person camera that comes from
// the hero's gait. The game camera is computed once per world update in
// CGameCameraManager::FrameUpdate (0x69B790); the camera mode writes the new camera, then
// ApplyQuakes (0x698540) adds earthquake / explosion shake. The filter runs on the camera mode's
// output just before the quakes are added, so deliberate shakes are unchanged, and it is
// bypassed while a scripted (cutscene) camera is active.
#pragma once
namespace fve {
void InstallCameraStabilizer();
// True once the game camera has run, i.e. a save has been loaded (latched).
bool WorldSeen();
void ResetWorldSeen();
}

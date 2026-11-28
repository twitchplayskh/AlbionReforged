// Field of View: adds the chosen angle to the camera the game renders with
// (CGameCameraManager::GetRenderCamera) and to its own view-frustum tests, so objects at the
// wider edges are not culled. Camera FOV is stored in turns (degrees / 360; see the
// script FOV setter at 0x49EECD), so a whole-degree offset is exact.
#pragma once
namespace fve {
void InstallFieldOfView();
// Widescreen correction: the frustum tests are widened by this factor on the tangent of the
// half angle (1 = off), so objects at the wider edges are not culled.
void SetWidescreenCull(float factor);
}

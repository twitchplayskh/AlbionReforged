// Modern controller camera (see orbit_camera.cpp).
#pragma once
namespace fve {
void InstallOrbitCamera();
void OrbitCameraApply(void* renderCamera, void* cameraManager, float t);   // from the render-camera hook
bool OrbitCameraActive();
}

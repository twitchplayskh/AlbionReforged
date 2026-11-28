#include <cstring>
#include "camera/fov.h"
#include "camera/orbit_camera.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "settings/settings.h"

#include <cmath>
#include <cstdint>
#include <memory>

namespace fve {
namespace {

constexpr uint32_t kGetInterpolatedCamera = 0x006978D0;   // stdcall(CCamera* out, float t, a, b), ret 0x10
constexpr uint32_t kRenderCameraSite = 0x00697F43;         // in CGameCameraManager::GetRenderCamera
constexpr uint32_t kGetFov = 0x00A0BEB0;                   // float thiscall CCamera::GetFOV() { return +0x2C }
constexpr uint32_t kFrustumSites[] = {0x00697F5D, 0x00697F8E, 0x00698179};   // Is{Pos,2DArea,Volume}InViewingFrustrum
constexpr uint32_t kFovOffset = 0x2C;

using InterpFn = void*(__stdcall*)(void*, uint32_t, void*, void*);
float g_extra = 0;   // turns
std::unique_ptr<CallSitePatch> g_render, g_frustum[3];
double g_loggedBase = -1;

float Widen(float fov) {
    if (!(fov > 0.0f && fov < 0.5f)) return fov;   // only sane perspective cameras
    float f = fov + g_extra;
    if (f > 150.0f / 360.0f) f = 150.0f / 360.0f;
    return f;
}

void* __stdcall RenderCamera(void* out, uint32_t t, void* a, void* b) {
    void* r = reinterpret_cast<InterpFn>(kGetInterpolatedCamera)(out, t, a, b);
    float tf;
    std::memcpy(&tf, &t, 4);
    OrbitCameraApply(out, a ? static_cast<uint8_t*>(a) - 4 : nullptr, tf);   // a = &manager->current camera (+4)
    float& fov = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(out) + kFovOffset);
    static int lines = 0;
    if (lines < 20 && (fov - g_loggedBase > 0.01 || g_loggedBase - fov > 0.01)) {
        g_loggedBase = fov;
        ++lines;
        FVE_LOG("fov: render camera base %.4f turns (%.1f degrees)", fov, fov * 360.0f);
    }
    if (g_extra != 0) fov = Widen(fov);
    return r;
}

float g_cull = 1.0f;

__attribute__((thiscall)) float FrustumFov(uint8_t* camera) {
    float fov = *reinterpret_cast<float*>(camera + kFovOffset);
    if (g_extra != 0) fov = Widen(fov);
    if (g_cull > 1.001f && fov > 0.0f && fov < 0.5f) {
        const float pi = 3.14159265f;
        fov = atanf(tanf(fov * pi) * g_cull) / pi;   // full angle in turns: half = fov * pi rad
    }
    return fov;
}

void SetExtraDegrees(int degrees) {
    g_extra = degrees / 360.0f;
}

}  // namespace

void SetWidescreenCull(float factor) { g_cull = factor; }

void InstallFieldOfView() {
    auto& s = Settings::Get();
    auto unavailable = [&](const char* why) {
        FVE_LOG("fov: %s - Field of View unavailable", why);
        for (int i = 1; i < (int)s.Def(SettingId::FieldOfView).values.size(); ++i)
            s.SetAvailability(SettingId::FieldOfView, i, false, L"Unsupported Fable.exe");
    };
    if (!ActiveProfile()) return unavailable("unknown executable");
    g_render = std::make_unique<CallSitePatch>("FieldOfView/RenderCamera", kRenderCameraSite, kGetInterpolatedCamera,
                                               (void*)&RenderCamera);
    if (!g_render->Verify()) return unavailable("render camera call not recognised");
    for (int i = 0; i < 3; ++i) {
        g_frustum[i] = std::make_unique<CallSitePatch>("FieldOfView/Frustum", kFrustumSites[i], kGetFov,
                                                       (void*)&FrustumFov);
        if (!g_frustum[i]->Verify()) return unavailable("frustum test call not recognised");
    }
    g_render->Enable();
    for (auto& p : g_frustum) p->Enable();
    SetExtraDegrees(s.ActiveNumber(SettingId::FieldOfView));
    s.OnChange(SettingId::FieldOfView, [](SettingId, int deg) { SetExtraDegrees(deg); });
    FVE_LOG("fov: installed (+%d degrees)", s.ActiveNumber(SettingId::FieldOfView));
}

}  // namespace fve

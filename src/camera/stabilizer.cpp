#include "camera/stabilizer.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "settings/settings.h"

#include <cmath>
#include <cstdint>
#include <memory>

namespace fve {
namespace {

bool g_worldSeen = false;   // a game world has been updated (a save is loaded)

#define TC __attribute__((thiscall))
constexpr uint32_t kApplyQuakes = 0x00698540;
constexpr uint32_t kApplyQuakesSite = 0x0069B809;
constexpr uint32_t kIsUsingScriptedCamera = 0x00697AE0;
constexpr uint32_t kWorldFps = 15;

struct V3 { float x, y, z; };
V3 Sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 Add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 Mul(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Len(V3 a) { return std::sqrt(Dot(a, a)); }
V3 Norm(V3 a) { const float l = Len(a); return l > 1e-6f ? Mul(a, 1.0f / l) : a; }

std::unique_ptr<CallSitePatch> g_site;
bool g_on = false;          // stabilising (setting Off)
bool g_valid = false;
V3 g_lastP{};
float g_zP = 0, g_zT = 0;
constexpr float kLookDist = 8.0f;     // metres ahead of the camera used as the look point
constexpr float kTau = 0.3f;          // smoothing time constant (s)
// statistics for the log: mean absolute second difference of height, raw vs steadied
double g_rawAcc = 0, g_outAcc = 0;
int g_samples = 0;
float g_raw1 = 0, g_raw2 = 0, g_out1 = 0, g_out2 = 0;

void Stat(float raw, float out) {
    if (g_samples > 1) {
        g_rawAcc += std::fabs(raw - 2 * g_raw1 + g_raw2);
        g_outAcc += std::fabs(out - 2 * g_out1 + g_out2);
    }
    g_raw2 = g_raw1; g_raw1 = raw;
    g_out2 = g_out1; g_out1 = out;
    if (++g_samples >= 15 * 20) {
        FVE_LOG("camera-bob: look-height jitter raw %.4f -> steadied %.4f (per world frame)", g_rawAcc / g_samples,
                g_outAcc / g_samples);
        g_samples = 0;
        g_rawAcc = g_outAcc = 0;
    }
}

TC void Steady(uint8_t* mgr) {
    g_worldSeen = true;
    using IsScripted = bool(TC*)(void*);
    if (g_on && !reinterpret_cast<IsScripted>(kIsUsingScriptedCamera)(mgr)) {
        V3& P = *reinterpret_cast<V3*>(mgr + 0x04);
        V3& F = *reinterpret_cast<V3*>(mgr + 0x10);
        V3& U = *reinterpret_cast<V3*>(mgr + 0x1C);
        const V3 dir = Norm(F);
        const V3 T = Add(P, Mul(dir, kLookDist));
        const bool sane = std::isfinite(P.x) && std::isfinite(P.z) && Len(F) > 0.1f;
        // Cuts, teleports and big height changes snap instead of easing.
        if (!sane || !g_valid || Len(Sub(P, g_lastP)) > 4.0f || std::fabs(P.z - g_zP) > 1.5f ||
            std::fabs(T.z - g_zT) > 1.5f) {
            g_zP = P.z;
            g_zT = T.z;
            g_valid = sane;
        } else {
            const float a = 1.0f - std::exp(-1.0f / (kWorldFps * kTau));
            g_zP += (P.z - g_zP) * a;
            g_zT += (T.z - g_zT) * a;
            Stat(T.z, g_zT);
            const V3 P2{P.x, P.y, g_zP};
            const V3 F2 = Norm(Sub(V3{T.x, T.y, g_zT}, P2));
            const float fl = Len(F);
            P = P2;
            F = Mul(F2, fl);
            // Keep the up vector perpendicular when it was the usual world-up based one.
            if (Dot(Norm(U), V3{0, 0, 1}) > 0.5f) {
                const float ul = Len(U);
                U = Mul(Norm(Sub(V3{0, 0, 1}, Mul(F2, F2.z))), ul);
            }
        }
        g_lastP = P;
    } else {
        g_valid = false;
    }
    reinterpret_cast<void(TC*)(void*)>(kApplyQuakes)(mgr);
}

}  // namespace

bool WorldSeen() { return g_worldSeen; }
void ResetWorldSeen() { g_worldSeen = false; }

void InstallCameraStabilizer() {
    auto& s = Settings::Get();
    if (!ActiveProfile()) return;
    g_site = std::make_unique<CallSitePatch>("CameraBob/BeforeQuakes", kApplyQuakesSite, kApplyQuakes, (void*)&Steady);
    if (!g_site->Verify() || !g_site->Enable()) {
        FVE_LOG("camera-bob: camera update not recognised - option unavailable");
        s.SetAvailability(SettingId::CameraBob, 1, false, L"Unsupported Fable.exe");
        return;
    }
    g_on = s.ActiveNumber(SettingId::CameraBob) == 0;
    s.OnChange(SettingId::CameraBob, [](SettingId, int bob) {
        g_on = bob == 0;
        g_valid = false;
    });
    FVE_LOG("camera-bob: installed (%s)", g_on ? "steadied" : "original");
}

}  // namespace fve

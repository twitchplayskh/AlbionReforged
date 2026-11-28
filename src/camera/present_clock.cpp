#include "camera/present_clock.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "settings/settings.h"
#include "timing/frame_timing.h"

#include <cmath>
#include <cstdint>
#include <memory>

namespace fve {
namespace {

using GFGetTimeFn = double(__cdecl*)();
using PredictFn = double(__attribute__((thiscall))*)(void*);

const GameProfile* P = nullptr;
GFGetTimeFn GameTime = nullptr;
PredictFn RetailPredict = nullptr;

std::unique_ptr<CallSitePatch> g_renderA, g_renderB, g_tick, g_frontend;
PresentClockStats g_stats;

// Running statistics of the per-frame interpolation step, ours vs retail, for the log.
struct StepStat {
    double last = -1, mean = 0, jitter = 0;
    void Add(double frac) {
        if (last >= 0) {
            double step = frac - last;
            if (step < -0.5) step += 1.0;   // crossed a world frame
            if (step >= 0 && step < 1.0) {
                mean += (step - mean) * 0.05;
                jitter += (std::fabs(step - mean) - jitter) * 0.05;
            }
        }
        last = frac;
    }
} g_ours, g_retail;

// Present time of the frame being built, on the game's GFGetTime clock.
double PredictedPresentOnGameClock() {
    const double now = GameTime();
    const double ahead = FrameTiming::Get().PredictNextPresent() - QpcSeconds();
    return now + (ahead > 0 ? ahead : 0);
}

double FractionOf(void* game, double gameTime) {
    const int frame = *reinterpret_cast<int*>(reinterpret_cast<uint8_t*>(game) + 0x48);   // CurrentServerFrame
    const int wfps = *reinterpret_cast<int*>(P->worldFramesPerSecond);
    double f = gameTime * wfps - frame;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

// Replacement for GetGameTimeOfNextPresentCompletion at the Render call sites.
__attribute__((thiscall)) double RenderPredict(void* game) {
    const double start = *reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(game) + P->mainGameStartTimeOffset);
    const double t = PredictedPresentOnGameClock() - start;

    // Measurement: compare with what retail would have produced for this same frame.
    g_stats.calls++;
    const double ours = FractionOf(game, t);
    g_ours.Add(ours);
    g_retail.Add(FractionOf(game, RetailPredict(game)));
    g_stats.lastFraction = ours;
    g_stats.fractionStepJitter = g_ours.jitter;
    return t;
}

// Replacement at the IsTimeForServerUpdate call site (world-tick phase).
__attribute__((thiscall)) double TickPredict(void* game) {
    const double start = *reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(game) + P->mainGameStartTimeOffset);
    return PredictedPresentOnGameClock() - start;
}

// Replacement for the GFGetTime() call inside the front-end UpdateInterpolation (0x42DBFA).
double __cdecl FrontendClock() { return PredictedPresentOnGameClock(); }

}  // namespace

void InstallPresentClock() {
    P = ActiveProfile();
    if (!P) return;
    GameTime = reinterpret_cast<GFGetTimeFn>(P->GFGetTime);
    RetailPredict = reinterpret_cast<PredictFn>(P->GetGameTimeOfNextPresentCompletion);
    g_renderA = std::make_unique<CallSitePatch>("CameraSmoothing/Render#1", P->callPredict_RenderA,
                                                P->GetGameTimeOfNextPresentCompletion, (void*)&RenderPredict);
    g_renderB = std::make_unique<CallSitePatch>("CameraSmoothing/Render#2", P->callPredict_RenderB,
                                                P->GetGameTimeOfNextPresentCompletion, (void*)&RenderPredict);
    g_tick = std::make_unique<CallSitePatch>("RenderInterpolation/WorldTickPhase", P->callPredict_IsTimeForServerUpdate,
                                             P->GetGameTimeOfNextPresentCompletion, (void*)&TickPredict);
    g_frontend = std::make_unique<CallSitePatch>("RenderInterpolation/FrontEndClock",
                                                 P->frontendUpdateInterpolation_callGFGetTime, P->GFGetTime,
                                                 (void*)&FrontendClock);
    auto& s = Settings::Get();
    const bool okA = g_renderA->Verify() && g_renderB->Verify();
    const bool okB = g_tick->Verify() && g_frontend->Verify();
    if (!okA) {
        s.SetAvailability(SettingId::CameraSmoothing, 1, false, L"Unsupported Fable.exe: patch sites not recognised");
        FVE_LOG("camera: Render call sites not recognised - Camera Smoothing unavailable");
    }
    if (!okB) {
        s.SetAvailability(SettingId::RenderInterpolation, 1, false, L"Unsupported Fable.exe: patch sites not recognised");
        FVE_LOG("camera: tick/front-end call sites not recognised - Render Interpolation unavailable");
    }
    s.OnChange(SettingId::CameraSmoothing, [](SettingId, int) { ApplyPresentClockSettings(); });
    s.OnChange(SettingId::RenderInterpolation, [](SettingId, int) { ApplyPresentClockSettings(); });
    ApplyPresentClockSettings();
}

void ApplyPresentClockSettings() {
    if (!P) return;
    auto& s = Settings::Get();
    const bool cam = s.ActiveOn(SettingId::CameraSmoothing) && s.IsAvailable(SettingId::CameraSmoothing, 1);
    const bool interp = s.ActiveOn(SettingId::RenderInterpolation) && s.IsAvailable(SettingId::RenderInterpolation, 1);
    g_renderA->Set(cam);
    g_renderB->Set(cam);
    g_tick->Set(interp);
    g_frontend->Set(interp);
}

const PresentClockStats& GetPresentClockStats() { return g_stats; }

}  // namespace fve

// Present-synchronised interpolation clock.
//
// Fable advances the world at a fixed 15 Hz and renders interpolated states in between
// (CMainGameComponent::Render builds CInterpolationInfo from
//  fraction = GetGameTimeOfNextPresentCompletion() * 15 - CurrentServerFrame, clamped to [0,1]).
// The retail GetGameTimeOfNextPresentCompletion (0x4166E2) predicts the next present from the
// last VSync callback and the display refresh period. With VSync off, a frame cap, VRR or a
// translation layer that prediction is wrong in a frame-to-frame varying way, so the
// fraction steps unevenly and the camera and every interpolated object judder.
//
// The replacement returns the time at which the frame being built will actually be presented,
// taken from our presentation scheduler (limiter deadline, or measured present period). The
// game's semantics are unchanged: same return type, same clock (GFGetTime), same
// "never earlier than now" rule, same subtraction of GameStartTime.
//
//   Enhanced Camera Smoothing      -> the two call sites in CMainGameComponent::Render
//   Experimental Render Interpolation -> the call site in IsTimeForServerUpdate (world-tick
//                                     phase) and the front-end scene clock (0x42DBFA)
#pragma once

namespace fve {
void InstallPresentClock();
void ApplyPresentClockSettings();
struct PresentClockStats {
    unsigned long long calls = 0;
    double lastFraction = 0, fractionStepJitter = 0;
};
const PresentClockStats& GetPresentClockStats();
}  // namespace fve

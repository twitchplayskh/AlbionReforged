// Presentation timing: frame-rate limiter, frame-pacing policy and present-time prediction.
//
// All times are seconds on QueryPerformanceCounter, the same clock the game's GFGetTime()
// uses (GFGetTime = (QPC - base) / freq). Compiled with SSE math so the x87 precision
// control that Direct3D 9 / DXVK set (24-bit, no FPU_PRESERVE) does not affect us.
#pragma once
#include <cstdint>

struct IDirect3DDevice9;
struct IDirect3DQuery9;

namespace fve {

double QpcSeconds();

struct FrameStats {
    uint64_t frames = 0;
    double lastIntervalMs = 0, meanIntervalMs = 0, jitterMs = 0;   // EMA of |interval - mean|
    double limiterSleepMs = 0;
    uint32_t pacingWaits = 0;
};

class FrameTiming {
public:
    static FrameTiming& Get();

    // Called by the device wrapper around every IDirect3DDevice9::Present.
    void BeforePresent(IDirect3DDevice9* dev);
    void AfterPresent(IDirect3DDevice9* dev);
    void OnDeviceLost();      // release GPU queries before Reset
    void OnDeviceRelease();

    // Predicted QPC time at which the frame that is about to be rendered will be presented.
    // Uses the limiter deadline when a limit is active, otherwise the measured present period.
    double PredictNextPresent() const;

    // Measured refresh/present period (seconds), smoothed.
    double PresentPeriod() const { return m_period; }

    const FrameStats& Stats() const { return m_stats; }
    void SetDisplayRefreshHz(int hz) { m_refreshHz = hz; }

private:
    FrameTiming();
    void WaitUntil(double t);
    void PaceGpu(IDirect3DDevice9* dev);

    double m_lastPresentEnd = 0, m_nextDeadline = 0, m_period = 1.0 / 60.0;
    int m_refreshHz = 60;
    IDirect3DQuery9* m_query[2] = {};
    int m_queryIdx = 0;
    bool m_queryFailed = false;
    void* m_timer = nullptr;   // high-resolution waitable timer
    FrameStats m_stats;
    double m_lastLogTime = 0;
};

}  // namespace fve

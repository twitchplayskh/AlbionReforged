#include "timing/frame_timing.h"
#include "renderer/backend.h"
#include "common/log.h"
#include "settings/settings.h"
#include "renderer/fullscreen.h"

#include <windows.h>
#include <mmsystem.h>
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "common/paths.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace fve {

double QpcSeconds() {
    static const double inv = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1.0 / (double)f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * inv;
}

// Refresh rate of the monitor the game window is on, re-read every 2 seconds (it can change
// when the window moves or the desktop mode changes).
int DisplayRefreshHz() {
    static int hz = 0;
    static double next = 0;
    const double now = QpcSeconds();
    if (now < next) return hz;
    next = now + 2.0;
    HWND w = GetFullscreenState().window;
    HMONITOR mon = w ? MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY) : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    int found = 0;
    if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm))
        found = (int)dm.dmDisplayFrequency;
    if (found != hz) FVE_LOG("timing: display refresh %d Hz", found);
    hz = found;
    return hz;
}

int EffectiveFrameLimit() {
    const int limit = Settings::Get().ActiveNumber(SettingId::FrameRateLimit);
    if (limit >= 0) return limit;
    const int hz = DisplayRefreshHz();
    return hz >= 48 ? hz - 3 : 0;   // unknown or odd refresh: no cap
}

// Frame-time window for percentile lows (1% / 0.1%, as PresentMon defines them: the frame
// rate at the 99th / 99.9th percentile frame time), logged with each timing line. With
// [Diagnostics] FrameLog=1 every frame time is also written to FableVulkanEnhanced.frames.csv.
namespace {
std::vector<float> g_win;
std::vector<char> g_csv;
FILE* g_csvFile = nullptr;
int g_frameLog = -1;
double g_csvStart = 0;

void FrameLogOpen() {
    g_frameLog = GetPrivateProfileIntW(L"Diagnostics", L"FrameLog", 0, ConfigPath().c_str()) ? 1 : 0;
    if (!g_frameLog) return;
    // One file per launch in the FrameLogs folder, named after the settings file, the renderer
    // build and the start time, so runs never overwrite each other.
    std::wstring stem = ConfigPath();
    const size_t slash = stem.find_last_of(L"\\/");
    if (slash != std::wstring::npos) stem = stem.substr(slash + 1);
    if (stem.size() > 4 && _wcsicmp(stem.c_str() + stem.size() - 4, L".ini") == 0) stem.resize(stem.size() - 4);
    const auto& s = Settings::Get();
    const auto& be = EnsureBackend();
    wchar_t module[MAX_PATH] = L"";
    if (be.module) GetModuleFileNameW(be.module, module, MAX_PATH);
    const bool custom = wcsstr(module, L"dxvk_d3d9_fve") != nullptr;
    const wchar_t* tag = be.backend != Backend::Dxvk ? L"d3d9" : custom ? L"dxvk-custom" : L"dxvk-stock";
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[160];
    swprintf(name, 160, L"%ls.%ls.%04u%02u%02u-%02u%02u%02u.frames.csv", stem.c_str(), tag, st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring dir = GameDir() + L"\\FrameLogs";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\" + name;
    g_csvFile = _wfopen(path.c_str(), L"w");
    if (!g_csvFile) { g_frameLog = 0; return; }
    fprintf(g_csvFile, "# renderer=%s build=%ls settings=%ls\ntime_s,frame_ms\n",
            s.ActiveNumber(SettingId::VulkanRenderer) == 1 ? "vulkan" : "d3d9", module[0] ? module : L"system d3d9",
            ConfigPath().c_str());
    FVE_LOG("timing: writing every frame time to %ls", path.c_str());
}
}  // namespace

FrameTiming& FrameTiming::Get() {
    static FrameTiming t;
    return t;
}

FrameTiming::FrameTiming() {
    m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!m_timer) {
        m_timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        timeBeginPeriod(1);
        FVE_LOG("timing: high-resolution waitable timer unavailable, using 1 ms timer period");
    }
}

void FrameTiming::WaitUntil(double t) {
    // Sleep on the waitable timer until ~0.6 ms before the deadline, then spin. Keeps
    // accuracy within a few microseconds without burning a core for the whole interval.
    const double spinWindow = 0.0006;
    double now = QpcSeconds();
    const double start = now;
    if (t - now > spinWindow && m_timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)((t - now - spinWindow) * 1e7);   // 100 ns units, relative
        if (SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(m_timer, INFINITE);
    }
    while ((now = QpcSeconds()) < t) YieldProcessor();
    m_stats.limiterSleepMs = (now - start) * 1000.0;
}

void FrameTiming::PaceGpu(IDirect3DDevice9* dev) {
    // Wait until the GPU has finished the previous frame (event query issued after its
    // Present). This bounds CPU run-ahead to one frame: lower latency, steadier frame times.
    if (m_queryFailed) return;
    IDirect3DQuery9* q = m_query[m_queryIdx ^ 1];
    if (!q) return;
    const double deadline = QpcSeconds() + 0.1;   // never stall more than 100 ms
    BOOL done = FALSE;
    bool waited = false;
    while (q->GetData(&done, sizeof(done), D3DGETDATA_FLUSH) == S_FALSE) {
        waited = true;
        if (QpcSeconds() > deadline) break;
        SwitchToThread();
    }
    if (waited) m_stats.pacingWaits++;
    (void)dev;
}

void FrameTiming::BeforePresent(IDirect3DDevice9* dev) {
    auto& s = Settings::Get();
    const bool pacing = s.ActiveOn(SettingId::FramePacing);
    const int limit = EffectiveFrameLimit();

    // Uncapped: pacing would only trade peak frame rate for latency nobody asked for, so the
    // GPU wait steps aside and the CPU may run ahead like the original game.
    if (pacing && limit > 0) PaceGpu(dev);

    if (limit > 0) {
        const double period = 1.0 / limit;
        const double now = QpcSeconds();
        if (pacing) {
            // Anchored schedule: deadlines advance by exactly one period; if we fell more than
            // a period behind (load hitch), re-anchor instead of bursting to catch up.
            if (m_nextDeadline == 0 || now - m_nextDeadline > period) m_nextDeadline = now;
            WaitUntil(m_nextDeadline);
            m_nextDeadline += period;
        } else {
            // Unanchored: simply keep at least one period since the last present.
            const double t = m_lastPresentEnd + period;
            if (t > now) WaitUntil(t);
            m_nextDeadline = std::max(QpcSeconds(), t) + period;
        }
    } else {
        m_nextDeadline = 0;
    }
}

void FrameTiming::AfterPresent(IDirect3DDevice9* dev) {
    const double now = QpcSeconds();
    double frameMs = -1;   // this frame's interval; loads and pauses over 1 s are left out of the lows
    if (m_lastPresentEnd > 0) {
        const double dt = now - m_lastPresentEnd;
        if (dt > 0 && dt < 1.0) {
            frameMs = dt * 1000.0;
            if (g_win.size() < 200000) g_win.push_back((float)frameMs);
        }
        if (dt > 0 && dt < 0.25) {
            m_period += (dt - m_period) * 0.1;
            const double ms = dt * 1000.0;
            m_stats.lastIntervalMs = ms;
            m_stats.meanIntervalMs += (ms - m_stats.meanIntervalMs) * 0.05;
            m_stats.jitterMs += (std::fabs(ms - m_stats.meanIntervalMs) - m_stats.jitterMs) * 0.05;
        }
    }
    m_lastPresentEnd = now;
    m_stats.frames++;

    if (Settings::Get().ActiveOn(SettingId::FramePacing) && EffectiveFrameLimit() > 0 && !m_queryFailed) {
        IDirect3DQuery9*& q = m_query[m_queryIdx];
        if (!q && FAILED(dev->CreateQuery(D3DQUERYTYPE_EVENT, &q))) {
            m_queryFailed = true;
            FVE_LOG("timing: event queries unsupported; GPU run-ahead bound disabled");
        }
        if (q) q->Issue(D3DISSUE_END);
        m_queryIdx ^= 1;
    }

    if (g_frameLog < 0) FrameLogOpen();
    if (g_frameLog > 0 && frameMs > 0) {
        if (g_csvStart == 0) {
            g_csvStart = now;
            SYSTEMTIME st;
            GetLocalTime(&st);
            char hdr[64];
            const int h = snprintf(hdr, sizeof hdr, "# time_s 0 = %02d:%02d:%02d.%03d local\n", st.wHour, st.wMinute,
                                   st.wSecond, st.wMilliseconds);
            g_csv.insert(g_csv.end(), hdr, hdr + h);
        }
        char line[48];
        const int n = snprintf(line, sizeof line, "%.4f,%.3f\n", now - g_csvStart, frameMs);
        g_csv.insert(g_csv.end(), line, line + n);
    }
    if (now - m_lastLogTime > 10.0) {
        m_lastLogTime = now;
        if (!g_win.empty()) {
            std::vector<float> w = g_win;
            std::sort(w.begin(), w.end());
            double sum = 0;
            for (float v : w) sum += v;
            const auto at = [&](double q) { return (double)w[(size_t)(q * (w.size() - 1))]; };
            FVE_LOG("timing: window %zu frames avg %.1f fps, 1%% low %.1f fps, 0.1%% low %.1f fps, worst %.2f ms",
                    w.size(), 1000.0 * w.size() / sum, 1000.0 / at(0.99), 1000.0 / at(0.999), (double)w.back());
            g_win.clear();
        }
        if (g_csvFile && !g_csv.empty()) {
            fwrite(g_csv.data(), 1, g_csv.size(), g_csvFile);
            fflush(g_csvFile);
            g_csv.clear();
        }
        FVE_LOG("timing: frames=%llu interval=%.2fms mean=%.2fms jitter=%.3fms limit=%d pacing=%d gpuWaits=%u",
                (unsigned long long)m_stats.frames, m_stats.lastIntervalMs, m_stats.meanIntervalMs,
                m_stats.jitterMs, EffectiveFrameLimit(),
                (int)Settings::Get().ActiveOn(SettingId::FramePacing), m_stats.pacingWaits);
    }
}

double FrameTiming::PredictNextPresent() const {
    const double now = QpcSeconds();
    double t = m_nextDeadline > 0 ? m_nextDeadline : m_lastPresentEnd + m_period;
    if (m_lastPresentEnd == 0) t = now;
    return std::max(t, now);
}

void FrameTiming::OnDeviceLost() {
    for (auto*& q : m_query)
        if (q) { q->Release(); q = nullptr; }
}

void FrameTiming::OnDeviceRelease() { OnDeviceLost(); }

}  // namespace fve

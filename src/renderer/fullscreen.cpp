#include "renderer/fullscreen.h"
#include "renderer/backend.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "settings/settings.h"

#include <cstdint>

#include <windows.h>

namespace fve {
namespace {
FullscreenState g_fs;
}

const FullscreenState& GetFullscreenState() { return g_fs; }

void EnableDpiAwareness() {
    // Without this, Windows bitmap-scales the window on >100% DPI displays (blurry image,
    // wrong window size for borderless). Per-monitor v2 where available.
    HMODULE user = GetModuleHandleW(L"user32.dll");
    using SetCtx = BOOL(WINAPI*)(HANDLE);
    if (auto f = reinterpret_cast<SetCtx>(GetProcAddress(user, "SetProcessDpiAwarenessContext"))) {
        if (f(reinterpret_cast<HANDLE>(-4))) {   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
            FVE_LOG("fullscreen: per-monitor DPI awareness v2 enabled");
            return;
        }
    }
    using SetAware = BOOL(WINAPI*)();
    if (auto f = reinterpret_cast<SetAware>(GetProcAddress(user, "SetProcessDPIAware"))) f();
}

bool PrepareModernFullscreen(D3DPRESENT_PARAMETERS* pp, HWND focusWindow, bool force) {
    auto& s = Settings::Get();
    s.CommitDeviceResetSettings();
    const bool want = s.ActiveOn(SettingId::ModernFullscreen) || force;
    if (!pp) return false;
    if (!want || pp->Windowed) {
        g_fs.borderlessActive = false;
        return false;
    }
    FVE_LOG("fullscreen: converting exclusive %ux%u@%uHz to borderless window", pp->BackBufferWidth,
            pp->BackBufferHeight, pp->FullScreen_RefreshRateInHz);
    pp->Windowed = TRUE;
    pp->FullScreen_RefreshRateInHz = 0;
    if (pp->BackBufferFormat == D3DFMT_UNKNOWN) pp->BackBufferFormat = D3DFMT_X8R8G8B8;
    // Windowed DISCARD with a single back buffer behaves like D3DSWAPEFFECT_COPY. DXVK presents
    // such a swapchain into a sub-rectangle (our aspect-correct image) through a GDI fallback:
    // a CPU readback plus StretchBlt every frame, ~8 ms at 2880x2160, and no Vulkan present for
    // overlays or PresentMon to see. Two back buffers keep it on the Vulkan swapchain path.
    // Exclusive-fullscreen DISCARD never promised the old contents, so this changes nothing
    // the game can rely on.
    // DXVK only: Microsoft's D3D9 rejects a present rectangle (D3DERR_INVALIDCALL) for a
    // DISCARD swapchain with more than one back buffer, while one back buffer works there.
    if (EnsureBackend().backend == Backend::Dxvk && pp->SwapEffect == D3DSWAPEFFECT_DISCARD &&
        pp->BackBufferCount <= 1) {
        pp->BackBufferCount = 2;
        FVE_LOG("fullscreen: 2 back buffers (keeps DXVK on the Vulkan present path)");
    }
    g_fs.borderlessActive = true;
    g_fs.window = pp->hDeviceWindow ? pp->hDeviceWindow : focusWindow;
    return true;
}

void ApplyWindowForMode(const D3DPRESENT_PARAMETERS& pp, HWND focusWindow) {
    HWND w = pp.hDeviceWindow ? pp.hDeviceWindow : focusWindow;
    if (!w) return;
    if (g_fs.borderlessActive) {
        if (!g_fs.savedValid) {
            g_fs.savedStyle = GetWindowLongW(w, GWL_STYLE);
            g_fs.savedExStyle = GetWindowLongW(w, GWL_EXSTYLE);
            g_fs.savedValid = true;
        }
        HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        const RECT& r = mi.rcMonitor;
        SetWindowLongW(w, GWL_STYLE, (g_fs.savedStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU |
                                                          WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_BORDER)) |
                                         WS_POPUP | WS_VISIBLE);
        SetWindowLongW(w, GWL_EXSTYLE, g_fs.savedExStyle & ~(WS_EX_TOPMOST | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE |
                                                             WS_EX_DLGMODALFRAME));
        SetWindowPos(w, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
        FVE_LOG("fullscreen: borderless window %ldx%ld at (%ld,%ld), back buffer %ux%u", r.right - r.left,
                r.bottom - r.top, r.left, r.top, pp.BackBufferWidth, pp.BackBufferHeight);
    } else if (g_fs.savedValid) {
        SetWindowLongW(w, GWL_STYLE, g_fs.savedStyle);
        SetWindowLongW(w, GWL_EXSTYLE, g_fs.savedExStyle);
        SetWindowPos(w, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
        g_fs.savedValid = false;
    }
}

// Display shape of the image: the back buffer's own shape. The game's Screen Aspect Ratio
// option (CUserProfileManager+0x74) is not used here: the game already draws correctly
// proportioned images for the back buffer with either setting (a round minimap stays round),
// so squeezing a 16:9 buffer into 4:3 distorted it. A 4:3 resolution is pillarboxed.
static void IntendedAspect(const D3DPRESENT_PARAMETERS& pp, long long* num, long long* den) {
    *num = pp.BackBufferWidth;
    *den = pp.BackBufferHeight;
}

bool AspectFitRect(const D3DPRESENT_PARAMETERS& pp, HWND focus, RECT* out) {
    HWND w = pp.hDeviceWindow ? pp.hDeviceWindow : focus;
    RECT c;
    if (!w || !GetClientRect(w, &c) || !pp.BackBufferWidth || !pp.BackBufferHeight) return false;
    const LONG cw = c.right - c.left, ch = c.bottom - c.top;
    if (cw <= 0 || ch <= 0) return false;
    long long an, ad;
    IntendedAspect(pp, &an, &ad);
    // Compare an/ad with cw/ch using integers. Same shape -> plain full-window present
    // (this includes 16:9 rendered into a 4:3 buffer on a 16:9 screen: stretched, as intended).
    const long long lhs = an * ch, rhs = (long long)cw * ad;
    static long long lastAn = -1, lastAd = -1;
    if (an != lastAn || ad != lastAd) {
        lastAn = an; lastAd = ad;
        FVE_LOG("fullscreen: game aspect setting -> %lld:%lld for a %ux%u back buffer", an, ad, pp.BackBufferWidth,
                pp.BackBufferHeight);
    }
    if (lhs == rhs) return false;
    LONG w2 = cw, h2 = ch;
    if (lhs < rhs) w2 = (LONG)((long long)ch * an / ad);   // narrower than the screen: pillarbox
    else h2 = (LONG)((long long)cw * ad / an);             // wider than the screen: letterbox
    if (w2 >= cw - 1 && h2 >= ch - 1) return false;        // rounding only
    out->left = (cw - w2) / 2;
    out->top = (ch - h2) / 2;
    out->right = out->left + w2;
    out->bottom = out->top + h2;
    static LONG lastW = -1, lastH = -1;
    if (w2 != lastW || h2 != lastH) {
        lastW = w2; lastH = h2;
        FVE_LOG("fullscreen: aspect %lld:%lld -> image %ldx%ld centred in %ldx%ld window", an, ad, w2, h2, cw, ch);
    }
    return true;
}

}  // namespace fve

#include "renderer/ui_scale.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "settings/settings.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>

namespace fve {
namespace {

#define TC __attribute__((thiscall))

constexpr uint32_t kGetScreenSize = 0x009BEDC0;
constexpr uint8_t kGetScreenSizeBytes[] = {0x8B, 0x91, 0x98, 0x01, 0x00, 0x00, 0x8B, 0x89, 0x94, 0x01, 0x00,
                                           0x00, 0x8B, 0x44, 0x24, 0x04, 0x89, 0x08, 0x89, 0x50, 0x04, 0xC2};
constexpr uint32_t kSetViewportFromRect = 0x009BF490;   // thiscall(CDisplay*, const float rect[4])
constexpr uint32_t kViewportSites[] = {
    0x00A0B57E,   // 3D view viewport from a virtual box (CDisplayView OnCreate)
    0x00BE2072,   // CEngineInternalPrimitive2DViewport::Render (3D inside a 2D rectangle)
};

// Callers that must see the real back-buffer size (return addresses).
constexpr uint32_t kRealCallers[] = {
    0x004056E0,                           // CUserProfileManager::Initialise
    0x00409525, 0x00409540,               // SetDefaultValuesVideo
    0x00409D66, 0x00409D81,               // SetDefaultValuesForNewProfile
    0x0040C93D, 0x0040C958,               // SetDefaultValues
    0x009D93DF,                           // ClearRenderTarget
    0x009FA85F,                           // BltToRenderTargetWithGPU
    0x00B327A6,                           // CEnginePrimitiveRenderer::FrameStart (3D pools)
    0x00B8E31A,                           // CEngineOcclusionManager::FrameEnd
};

// The older immediate 2D path (Add2DTri / Add2DLine, used by movies, loading screens and some
// text) maps pixel coordinates to clip space with the view rectangle at CDisplay+0x204 (in real
// pixels, from GetViewRect 0xA0AAA0). Its callers now work in interface pixels, so those reads
// get the rectangle in interface pixels too. AddText (0x9DB700: loading-screen hints, movie
// subtitles) keeps the rectangle with its text, so it gets the same.
constexpr uint32_t kGetViewRect = 0x00A0AAA0;
constexpr uint32_t kViewRectSites[] = {0x009DC05E, 0x009DC07A, 0x009DC0F7, 0x009DC113, 0x009DC184, 0x009DC1A0,
                                       0x009DC23A, 0x009DC2EE, 0x009DC30A, 0x009DC387, 0x009DC3A3, 0x009DC43D,
                                       0x009DB738};
std::unique_ptr<CallSitePatch> g_rectSites[sizeof(kViewRectSites) / sizeof(kViewRectSites[0])];

int g_percent = 100;   // 0 = auto
bool g_active = false;
std::unique_ptr<CallSitePatch> g_vp[2];
float g_lastScale = 1.0f;
int g_lastW = 0, g_lastH = 0;
int g_bbW = 0, g_bbH = 0;   // back buffer: the only target the interface is scaled on

struct SeenLog {
    int n = 0;
    float keys[24][4];
    bool First(const float* k) {
        for (int i = 0; i < n; ++i)
            if (!memcmp(keys[i], k, sizeof(float) * 4)) return false;
        if (n >= 24) return false;
        memcpy(keys[n++], k, sizeof(float) * 4);
        return true;
    }
};

float ScaleFor(int w, int h) {
    if (w <= 0 || h <= 0 || w != g_bbW || h != g_bbH) return 1.0f;   // render-to-texture targets stay 1:1
    float s = g_percent == 0 ? (float)h / 1080.0f : g_percent / 100.0f;
    // Keep the virtual screen at least 1024x768: below that the game shrinks its sprites
    // (CManager::GetUIScale), which would undo part of the enlargement.
    const float maxS = std::fmin((float)w / 1024.0f, (float)h / 768.0f);
    if (s > maxS) s = maxS;
    return s < 1.0f ? 1.0f : s;
}

void Virtual(int w, int h, int& vw, int& vh) {
    const float s = ScaleFor(w, h);
    vw = (int)std::lround(w / s);
    vh = (int)std::lround(h / s);
    // The display reports the current render target, so small texture targets pass through
    // here constantly; only log changes of the screen-sized target.
    if (s > 1.0f && (w != g_lastW || h != g_lastH)) {
        g_lastW = w;
        g_lastH = h;
        g_lastScale = s;
        FVE_LOG("ui-scale: screen %dx%d -> interface laid out at %dx%d (x%.2f)", w, h, vw, vh, s);
    }
}

bool IsRealCaller(uint32_t ret) {
    for (uint32_t r : kRealCallers)
        if (r == ret) return true;
    return false;
}

// Replacement for CDisplay::GetScreenSize(int out[2]) (entered by a jmp at its first byte, so
// the return address is the original caller's).
TC int* GetScreenSize(uint8_t* display, int* out) {
    const int w = *reinterpret_cast<int*>(display + 0x194);
    const int h = *reinterpret_cast<int*>(display + 0x198);
    const uint32_t ret = reinterpret_cast<uint32_t>(__builtin_return_address(0));
    if (IsRealCaller(ret)) {
        out[0] = w;
        out[1] = h;
    } else {
        Virtual(w, h, out[0], out[1]);
    }
    return out;
}

using SetViewportFn = void(TC*)(void* display, const float* rect);
TC void SetViewportScaled(uint8_t* display, const float* rect) {
    const int w = *reinterpret_cast<int*>(display + 0x194);
    const int h = *reinterpret_cast<int*>(display + 0x198);
    int vw, vh;
    Virtual(w, h, vw, vh);
    const float sx = (float)w / (float)vw, sy = (float)h / (float)vh;
    const float r[4] = {rect[0] * sx, rect[1] * sy, rect[2] * sx, rect[3] * sy};
    static SeenLog seen;
    if (seen.First(rect))
        FVE_LOG("ui-scale: viewport %.0f,%.0f-%.0f,%.0f -> %.0f,%.0f-%.0f,%.0f", rect[0], rect[1], rect[2], rect[3], r[0], r[1],
                r[2], r[3]);
    reinterpret_cast<SetViewportFn>(kSetViewportFromRect)(display, r);
}

TC float* ViewRectVirtual(uint8_t* drawer) {
    uint8_t* display = *reinterpret_cast<uint8_t**>(drawer + 0x3A3C);
    const float* real = reinterpret_cast<float*>(display + 0x204);
    const int w = *reinterpret_cast<int*>(display + 0x194);
    const int h = *reinterpret_cast<int*>(display + 0x198);
    int vw, vh;
    Virtual(w, h, vw, vh);
    // The rectangle is whatever the game last asked for: real pixels when it came through the
    // scaled viewport path, interface pixels when a 2D path set it directly (the D3D viewport
    // is widened for those in the device wrapper). Only real-sized rectangles are converted.
    const bool realSized = std::fabs((real[2] - real[0]) - (float)w) < 2.5f || std::fabs((real[3] - real[1]) - (float)h) < 2.5f;
    const float sx = realSized ? (float)vw / (float)w : 1.0f, sy = realSized ? (float)vh / (float)h : 1.0f;
    static SeenLog seen;
    const float key[4] = {real[0], real[1], real[2], real[3]};
    if (seen.First(key))
        FVE_LOG("ui-scale: 2D draw rect %.0f,%.0f-%.0f,%.0f on %dx%d (interface %dx%d) -> %s", real[0], real[1], real[2],
                real[3], w, h, vw, vh, realSized ? "converted" : "kept");
    static float r[8];
    r[0] = real[0] * sx;
    r[1] = real[1] * sy;
    r[2] = real[2] * sx;
    r[3] = real[3] * sy;
    for (int i = 4; i < 8; ++i) r[i] = real[i];
    return r;
}

}  // namespace

float UiScaleFactor() { return g_active ? g_lastScale : 1.0f; }

void UiScaleSetBackBuffer(int w, int h) {
    g_bbW = w;
    g_bbH = h;
}

bool UiScaleVirtualSize(int w, int h, int& vw, int& vh) {
    if (!g_active) return false;
    Virtual(w, h, vw, vh);
    return vw != w || vh != h;
}

bool UiScreenSize2D(int& w, int& h) {
    if (g_bbW <= 0 || g_bbH <= 0) return false;
    w = g_bbW;
    h = g_bbH;
    if (g_active) Virtual(g_bbW, g_bbH, w, h);
    return true;
}

void InstallUiScale() {
    auto& s = Settings::Get();
    g_percent = s.ActiveNumber(SettingId::UiScale);
    if (g_percent == 100) {
        FVE_LOG("ui-scale: off (100%%)");
        return;
    }
    if (!ActiveProfile() || !BytesEqual(kGetScreenSize, kGetScreenSizeBytes, sizeof(kGetScreenSizeBytes))) {
        FVE_LOG("ui-scale: display code not recognised - UI Scale unavailable");
        for (int i = 1; i < (int)s.Def(SettingId::UiScale).values.size(); ++i)
            s.SetAvailability(SettingId::UiScale, i, false, L"Unsupported Fable.exe");
        return;
    }
    for (int i = 0; i < 2; ++i) {
        g_vp[i] = std::make_unique<CallSitePatch>("UiScale/SetViewport", kViewportSites[i], kSetViewportFromRect,
                                                  (void*)&SetViewportScaled);
        if (!g_vp[i]->Verify()) {
            FVE_LOG("ui-scale: viewport call site %08X not recognised - UI Scale unavailable", kViewportSites[i]);
            return;
        }
    }
    for (int i = 0; i < (int)(sizeof(kViewRectSites) / sizeof(kViewRectSites[0])); ++i) {
        g_rectSites[i] = std::make_unique<CallSitePatch>("UiScale/2DViewRect", kViewRectSites[i], kGetViewRect,
                                                         (void*)&ViewRectVirtual);
        if (!g_rectSites[i]->Verify()) {
            FVE_LOG("ui-scale: 2D call site %08X not recognised - UI Scale unavailable", kViewRectSites[i]);
            return;
        }
    }
    for (auto& p : g_vp) p->Enable();
    for (auto& p : g_rectSites) p->Enable();
    uint8_t jmp[5] = {0xE9};
    const int32_t rel = (int32_t)(reinterpret_cast<uint32_t>(&GetScreenSize) - (kGetScreenSize + 5));
    memcpy(jmp + 1, &rel, 4);
    if (!WriteCode(kGetScreenSize, jmp, 5)) {
        for (auto& p : g_vp) p->Disable();
        FVE_LOG("ui-scale: could not patch GetScreenSize");
        return;
    }
    g_active = true;
    if (g_percent == 0) FVE_LOG("ui-scale: Auto (1080p sizing) installed");
    else FVE_LOG("ui-scale: %d%% installed", g_percent);
}

}  // namespace fve

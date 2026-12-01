#include "renderer/aspect_resolution.h"
#include "common/log.h"
#include "hooks/patch.h"
#include "compatibility/version.h"
#include "ui/frontend_video.h"
#include "ui/pc_video.h"

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <windows.h>

namespace fve {
namespace {

// CUserProfileManager video setters, each (int value, bool save): store the value (and the
// pending copy when +0xC is set), ApplyValues, optionally Save.
constexpr uint32_t kSetResolution = 0x0040B690;   // +0x48 (pending +0x104)
constexpr uint32_t kSetAspect = 0x0040B710;       // +0x74 (pending +0x128)

struct Mode { uint32_t w, h, bpp, refresh; };   // resolution table (+0x80/+0x84)

using TC0 = void(__attribute__((thiscall))*)(void*);
uint8_t* P8(void* p) { return reinterpret_cast<uint8_t*>(p); }
int& I(void* p, uint32_t off) { return *reinterpret_cast<int*>(P8(p) + off); }

// Shape for a Screen Aspect Ratio value: 1 = 4:3, 2 = 16:9, 0 (Auto) = the monitor's own shape.
void ShapeFor(int aspect, uint32_t* num, uint32_t* den) {
    if (aspect == 1) { *num = 4; *den = 3; return; }
    if (aspect == 2) { *num = 16; *den = 9; return; }
    *num = (uint32_t)GetSystemMetrics(SM_CXSCREEN);
    *den = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
}

int MatchingResolution(void* prof, int aspect) {
    Mode* b = *reinterpret_cast<Mode**>(P8(prof) + 0x80);
    Mode* e = *reinterpret_cast<Mode**>(P8(prof) + 0x84);
    const int idx = I(prof, 0x48);
    if (!b || e <= b || idx < 0 || idx >= e - b) return -1;
    uint32_t num, den;
    ShapeFor(aspect, &num, &den);
    if (!num || !den) return -1;
    const Mode cur = b[idx];
    // Already that shape (within rounding, e.g. 1366x768 for 16:9): leave the player's choice.
    const long long diff = (long long)cur.w * den - (long long)cur.h * num;
    if ((diff < 0 ? -diff : diff) <= (long long)den * 8) return -1;
    const uint32_t w = cur.h * num / den;
    int best = -1;
    for (int i = 0; i < e - b; ++i) {
        if (b[i].w != w || b[i].h != cur.h || b[i].bpp != cur.bpp) continue;
        if (best < 0 || b[i].refresh == cur.refresh) best = i;
    }
    if (best < 0) {   // not offered (real display modes only): the tallest mode of that shape
        for (int i = 0; i < e - b; ++i) {
            const long long d = (long long)b[i].w * den - (long long)b[i].h * num;
            if ((d < 0 ? -d : d) > (long long)den * 8 || b[i].bpp != cur.bpp || b[i].h > cur.h) continue;
            if (best < 0 || b[i].h > b[best].h || (b[i].h == b[best].h && b[i].refresh == cur.refresh)) best = i;
        }
        if (best < 0) FVE_LOG("aspect: no %u:%u resolution in the list", num, den);
        else FVE_LOG("aspect: no %ux%u in the list - using %ux%u", w, cur.h, b[best].w, b[best].h);
        return best;
    }
    else FVE_LOG("aspect: setting %d -> resolution %ux%u (was %ux%u)", aspect, b[best].w, b[best].h, cur.w, cur.h);
    return best;
}

}  // namespace
}  // namespace fve

namespace fve {
// Screen Aspect Ratio decides which resolutions can be chosen: 4:3 offers only 4:3 resolutions
// (up to 2880x2160 on a 4K screen), 16:9 only 16:9 ones (up to 3840x2160), Auto the monitor's
// own shape. The resolution slider steps over the others; changing the aspect moves the
// resolution to that shape at the same height; Apply and profile load keep the two in step.
namespace {
bool Matches(const Mode& m, int aspect) {
    uint32_t num, den;
    ShapeFor(aspect, &num, &den);
    if (!num || !den) return true;
    const long long d = (long long)m.w * den - (long long)m.h * num;
    return (d < 0 ? -d : d) <= (long long)den * 8;
}
bool Table(void* prof, Mode*& b, int& n) {
    b = *reinterpret_cast<Mode**>(P8(prof) + 0x80);
    Mode* e = *reinterpret_cast<Mode**>(P8(prof) + 0x84);
    n = b && e > b ? (int)(e - b) : 0;
    return n > 0;
}
// The largest resolution of the aspect's shape that fits the monitor (e.g. 2880x2160 for 4:3 and
// 3840x2160 for 16:9 on a 4K screen), keeping the current colour depth and refresh rate if it can.
int MaxResolution(void* prof, int aspect) {
    Mode* b;
    int n;
    if (!Table(prof, b, n)) return -1;
    const int cur = I(prof, 0x48);
    const Mode now = cur >= 0 && cur < n ? b[cur] : b[0];
    const uint32_t sw = (uint32_t)GetSystemMetrics(SM_CXSCREEN), sh = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
    int best = -1;
    for (int i = 0; i < n; ++i) {
        if (!Matches(b[i], aspect) || b[i].bpp != now.bpp) continue;
        if (sw && sh && (b[i].w > sw || b[i].h > sh)) continue;
        if (best < 0 || b[i].h > b[best].h || (b[i].h == b[best].h && b[i].refresh == now.refresh)) best = i;
    }
    if (best >= 0) FVE_LOG("aspect: setting %d -> largest resolution %ux%u", aspect, b[best].w, b[best].h);
    return best;
}
void ShowResolution(int idx) {
    if (!FrontEndVideoShowResolution(idx)) PcVideoShowResolution(idx);
}
}  // namespace

void AdjustResolutionForAspect(void* prof, bool) {
    if (I(prof, 0x74) == 3) I(prof, 0x74) = 2;   // the retired "16:9+" value: plain 16:9
    const int a = I(prof, 0x74);
    if (a < 0 || a > 2) return;
    const int to = MatchingResolution(prof, a);
    if (to >= 0) {
        I(prof, 0x48) = to;
        if (P8(prof)[0xC]) I(prof, 0x104) = to;
        P8(prof)[0x33] = 1;   // video values changed: Apply runs ApplyVideoValues
    }
}

namespace {
// The options screens' Resolution and Screen Aspect Ratio sliders (UI action handler 0x41E641).
constexpr uint32_t kResolutionSliderSite = 0x00421256, kAspectSliderSite = 0x00421294;
CallSitePatch* g_resSlider = nullptr;
CallSitePatch* g_aspectSlider = nullptr;
using SetFn = void(__attribute__((thiscall))*)(void*, int, uint32_t);

__attribute__((thiscall)) void Hook_SetResolution(void* prof, int value, uint32_t save) {
    Mode* b;
    int n;
    const int a = I(prof, 0x74), old = I(prof, 0x48);
    if (a >= 0 && a <= 2 && Table(prof, b, n) && value >= 0 && value < n && !Matches(b[value], a)) {
        const int dir = value >= old ? 1 : -1;
        int pick = old;
        for (int i = value; i >= 0 && i < n; i += dir)
            if (Matches(b[i], a)) { pick = i; break; }
        if (pick < 0 || pick >= n || !Matches(b[pick], a)) pick = old;
        value = pick;
        ShowResolution(value);
    }
    reinterpret_cast<SetFn>(kSetResolution)(prof, value, save);
}

__attribute__((thiscall)) void Hook_SetAspect(void* prof, int value, uint32_t save) {
    reinterpret_cast<SetFn>(kSetAspect)(prof, value, save);
    if (value < 0 || value > 2) return;
    const int to = MaxResolution(prof, value);
    if (to < 0) return;
    reinterpret_cast<SetFn>(kSetResolution)(prof, to, save);
    ShowResolution(to);
}
}  // namespace
namespace {
// Loading a profile (CUserProfileManager::LoadGameState 0x40C6DB) or resetting it to defaults
// (0x40CC5D) applies its stored resolution: a profile made elsewhere can hold a resolution of the
// other shape than its Screen Aspect Ratio. The resolution follows the aspect setting there too.
constexpr uint32_t kApplyVideoValues = 0x0040A7F0;
constexpr uint32_t kApplyVideoSites[] = {0x0040C6DB, 0x0040CC5D};
CallSitePatch* g_applyVideo[2] = {};
__attribute__((thiscall)) void Hook_ApplyVideoValues(void* prof) {
    AdjustResolutionForAspect(prof, true);
    reinterpret_cast<TC0>(kApplyVideoValues)(prof);
}
}  // namespace
void InstallAspectResolution() {
    int n = 0;
    for (int i = 0; i < 2; ++i) {
        g_applyVideo[i] = new CallSitePatch("Aspect/ProfileVideo", kApplyVideoSites[i], kApplyVideoValues,
                                            (void*)&Hook_ApplyVideoValues);
        n += g_applyVideo[i]->Enable();
    }
    g_resSlider = new CallSitePatch("Aspect/ResolutionSlider", kResolutionSliderSite, kSetResolution, (void*)&Hook_SetResolution);
    g_aspectSlider = new CallSitePatch("Aspect/AspectSlider", kAspectSliderSite, kSetAspect, (void*)&Hook_SetAspect);
    const int sliders = g_resSlider->Enable() + g_aspectSlider->Enable();
    FVE_LOG("aspect: resolution follows Screen Aspect Ratio on Apply and profile load (%d/2), sliders %d/2", n, sliders);
}
}  // namespace fve

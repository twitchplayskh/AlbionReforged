#include "renderer/aspect_resolution.h"
#include "common/log.h"
#include "hooks/patch.h"
#include "compatibility/version.h"

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <windows.h>

namespace fve {
namespace {

// CUserProfileManager video setters, each (int value, bool save): store the value (and the
// pending copy when +0xC is set), ApplyValues, optionally Save. Reimplemented here so the
// Screen Aspect Ratio setter can move the resolution along with it.
constexpr uint32_t kSetResolution = 0x0040B690;   // +0x48 (pending +0x104)
constexpr uint32_t kSetAspect = 0x0040B710;       // +0x74 (pending +0x128)
constexpr uint32_t kApplyValues = 0x00407370;
constexpr uint32_t kSave = 0x0040A740;

struct Mode { uint32_t w, h, bpp, refresh; };   // resolution table (+0x80/+0x84)

using TC0 = void(__attribute__((thiscall))*)(void*);
uint8_t* P8(void* p) { return reinterpret_cast<uint8_t*>(p); }
int& I(void* p, uint32_t off) { return *reinterpret_cast<int*>(P8(p) + off); }

const char* ModeText(void* prof, int idx, char* buf) {
    Mode* b = *reinterpret_cast<Mode**>(P8(prof) + 0x80);
    Mode* e = *reinterpret_cast<Mode**>(P8(prof) + 0x84);
    if (!b || idx < 0 || idx >= e - b) { sprintf(buf, "#%d(out of %d)", idx, b ? (int)(e - b) : 0); return buf; }
    sprintf(buf, "#%d %ux%u bpp %u r %u", idx, b[idx].w, b[idx].h, b[idx].bpp, b[idx].refresh);
    return buf;
}

void Store(void* prof, uint32_t field, uint32_t pending, int v, bool save) {
    if (P8(prof)[0xC]) I(prof, pending) = v;
    I(prof, field) = v;
    reinterpret_cast<TC0>(kApplyValues)(prof);
    if (save) reinterpret_cast<TC0>(kSave)(prof);
}

// The aspect change moved the resolution from `from` to `to`; the options screen may then
// re-send its (unchanged) resolution choice, which must not undo that.
int g_from = -1, g_to = -1;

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
void AdjustResolutionForAspect(void* prof) {
    if (I(prof, 0x74) == 3) I(prof, 0x74) = 2;   // the retired "16:9+" value: plain 16:9
    const int a = I(prof, 0x74);
    if (a < 0 || a > 2) return;
    const int to = MatchingResolution(prof, a);
    if (to < 0) return;
    I(prof, 0x48) = to;
    if (P8(prof)[0xC]) I(prof, 0x104) = to;
    P8(prof)[0x33] = 1;   // video values changed: Apply runs ApplyVideoValues
}
namespace {
// Loading a profile (CUserProfileManager::LoadGameState 0x40C6DB) or resetting it to defaults
// (0x40CC5D) applies its stored resolution: a profile made elsewhere can hold a resolution of the
// other shape than its Screen Aspect Ratio. The resolution follows the aspect setting there too.
constexpr uint32_t kApplyVideoValues = 0x0040A7F0;
constexpr uint32_t kApplyVideoSites[] = {0x0040C6DB, 0x0040CC5D};
CallSitePatch* g_applyVideo[2] = {};
__attribute__((thiscall)) void Hook_ApplyVideoValues(void* prof) {
    AdjustResolutionForAspect(prof);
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
    FVE_LOG("aspect: resolution follows Screen Aspect Ratio on Apply and profile load (%d/2)", n);
}
}  // namespace fve

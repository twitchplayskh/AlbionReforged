// The mod's settings in the in-game PC Options -> Video Options list (PC_VIDEO_PREFS_LIST).
//
// CTCInventory::OpenPCOptionsMenu (0x58AF10) looks the list up (kept in its frame at
// [ebp+0x64]) and registers each data-defined row, wiring the row's arrows to its slider with
// NUISystem actions. Our rows are added at the same moment, built from the game's own On/Off row
// (PC_OPTIONS_TEXT_SLIDER_WHOLE_DECALS, shipped in game.bin but never used) and wired with the
// same actions, so they look and behave exactly like the retail rows.
//
// The page shows kVisibleRows rows and scrolls (mouse wheel, or the selection moving onto a row
// off the page). Our rows only draw in frames in which the retail Screen Aspect Ratio row drew,
// so they appear and disappear exactly with the page (the Options screen has several tabs).
#include "ui/pc_video.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "input/dinput_hook.h"
#include "renderer/aspect_resolution.h"
#include "settings/settings.h"
#include "ui/frontend_video.h"
#include "ui/nui.h"
#include "ui/settings_rows.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))
constexpr uint32_t kListVtbl = 0x012462E4;            // NUISystem::CList
constexpr uint32_t kPairCtor = 0x00592495;            // pair<CCharString,CCharString>(const char*)
constexpr uint32_t kSiteFirstMapInsert = 0x0058CC86;  // in OpenPCOptionsMenu, before the first row is registered
constexpr uint32_t kProfileApply = 0x0040BC80;        // CUserProfileManager::Apply
constexpr uint32_t kSitesApply[] = {0x004212C2, 0x004214AA};
constexpr uint32_t kChangePositionDelta = 0x0052EAF0;
constexpr int kVisibleRows = 18;

constexpr RowStyle kStyle = {"PC_OPTIONS_TEXT_SLIDER_WHOLE_DECALS", "PC_OPTIONS_SLIDER_TEXT_DECALS",
                             "PC_OPTIONS_DECALS_TEXT_SLIDER", "PC_OPTIONS_TEXT_IN_TEXT_SLIDER_TEMPLATE",
                             /*frontEnd*/ false, /*initialise*/ false};

SettingsRows g_rows;
std::unique_ptr<CallSitePatch> g_inject, g_apply[2];

// ---- the page ----
nui::Component* g_list = nullptr;
nui::Component *g_first = nullptr, *g_second = nullptr, *g_last = nullptr;   // Resolution, Refresh Rate, Aspect Ratio
uint32_t g_listVtbl = 0, g_lastVtbl = 0;
bool g_laidOut = false;
nui::Vec2 g_base{};
float g_pitch = 0.0f;
struct ListRow { nui::Component* c; float x; };
std::vector<ListRow> g_all;   // every row of the page in display order: the game's, then ours
int g_scroll = 0, g_appliedScroll = -1;
nui::CountedPtr g_thumb{};    // scroll bar thumb (PC_LIST_SCROLL_BAR_REPRESENTATION)
std::vector<nui::CountedPtr> g_retiredThumbs;

// ---- drawing with the page ----
uint32_t g_frame = 1, g_retailDrawnFrame = 0;
TC void Draw_Retail(nui::Component* c, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    g_retailDrawnFrame = g_frame;
    nui::OriginalDraw(c)(c, a, b, d, e, f);
}
TC void Draw_Ours(nui::Component* c, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    if (g_retailDrawnFrame + 1 >= g_frame) nui::OriginalDraw(c)(c, a, b, d, e, f);
}
void DrawWithPage(nui::Component* c, int depth = 0) {   // the row and everything in it
    if (!c || depth > 6) return;
    nui::ReplaceDraw(c, &Draw_Ours);
    for (int i = 0; i < nui::ChildCount(c); ++i) DrawWithPage(nui::Child(c, i), depth + 1);
}
bool PageVisible() { return g_retailDrawnFrame + 2 >= g_frame; }

// The list is not a scrolling list in the game's data; once it holds more rows than its view the
// game's selection code slides the whole list (frame and all). Our window scrolls instead.
TC void ListMoveFilter(nui::Component* list, const nui::Vec2* d, float dur, int flags) {
    if (list == g_list && !g_rows.empty()) return;
    reinterpret_cast<void(TC*)(nui::Component*, const nui::Vec2*, float, int)>(kChangePositionDelta)(list, d, dur, flags);
}

// The list and the retail row can be freed by the game's deferred UI teardown while our rows
// still hold references: check their memory and vtables before touching them.
bool PageAlive() {
    return g_list && g_last && nui::Readable(g_list) && nui::Readable(g_last) &&
           *reinterpret_cast<uint32_t*>(g_list) == g_listVtbl && *reinterpret_cast<uint32_t*>(g_last) == g_lastVtbl;
}

void Close() {
    if (g_rows.empty()) return;
    int released = 0;
    for (auto& r : g_rows.rows()) {
        nui::Die(r.row.ptr);   // the manager keeps drawing a component that still exists
        released += nui::ReleasePrimitives(r.row.ptr);
    }
    g_rows.Retire();
    if (g_thumb.ptr) {
        nui::Die(g_thumb.ptr);
        released += nui::ReleasePrimitives(g_thumb.ptr);
        g_retiredThumbs.push_back(g_thumb);
        g_thumb = {};
    }
    g_all.clear();
    g_list = g_first = g_second = g_last = nullptr;
    FVE_LOG("pc-video: rows removed (%d screen primitives released)", released);
}

void Build(nui::Component* list) {
    Close();
    if (const GameProfile* g = ActiveProfile()) {   // retired "16:9+" (3) -> 16:9 before the slider reads it
        if (auto* mgr = *reinterpret_cast<uint8_t**>(g->UserProfileManager_instancePtr)) {
            int& a = *reinterpret_cast<int*>(mgr + g->profile_screenAspectOffset);
            if (a == 3) a = 2;
        }
    }
    g_first = nui::FindChild(list, "PC_OPTIONS_TEXT_SLIDER_WHOLE_RESOLUTION");
    g_second = nui::FindChild(list, "PC_OPTIONS_TEXT_SLIDER_WHOLE_REFRESH_RATE");
    g_last = nui::FindChild(list, "PC_OPTIONS_TEXT_SLIDER_WHOLE_SCREEN_ASPECT_RATIO");
    if (!g_first || !g_second || !g_last) {
        FVE_LOG("pc-video: the game's rows were not found - settings not added");
        g_first = g_second = g_last = nullptr;
        return;
    }
    if (!g_rows.Create(kStyle, "pc-video")) return;
    g_rows.AddTo(list);
    for (auto& r : g_rows.rows()) {
        DrawWithPage(r.row.ptr);
        nui::WireRowArrows(list, r.row.ptr, r.slider);
    }
    nui::ReplaceDraw(g_last, &Draw_Retail);
    nui::ReplaceSlot(list, 0x84, (void*)&ListMoveFilter);
    g_list = list;
    g_listVtbl = *reinterpret_cast<uint32_t*>(list);
    g_lastVtbl = *reinterpret_cast<uint32_t*>(g_last);
    g_laidOut = false;
    g_scroll = 0;
    g_appliedScroll = -1;
    if (nui::Component* thumb = nui::CreateComponent("PC_LIST_SCROLL_BAR_REPRESENTATION")) {
        g_thumb = nui::MakeCounted(thumb);
        nui::CountedPtr add = nui::Copy(g_thumb);
        nui::AddChild(list, add);
        nui::Release(add);
        DrawWithPage(thumb);
        nui::SetPosition(thumb, {0.0f, -4000.0f});   // placed once the layout is known
    }
    FVE_LOG("pc-video: %u settings added to Video Options", (unsigned)g_rows.rows().size());
}

// Called (via thunk) right before OpenPCOptionsMenu registers its first row.
extern "C" void __cdecl fve_pc_video_build(uint8_t* frame) {
    if (!nui::Available()) return;
    auto* list = *reinterpret_cast<nui::Component**>(frame + 0x64);
    if (!list || nui::Vtable(list) != kListVtbl || nui::Name(list) != "PC_VIDEO_PREFS_LIST") {
        FVE_LOG("pc-video: video list not found at the expected place - settings not added");
        return;
    }
    Build(list);
}
extern "C" void fve_pc_video_thunk();
__asm__(
    ".globl _fve_pc_video_thunk\n"
    "_fve_pc_video_thunk:\n"
    "  pushal\n"
    "  pushl %ebp\n"              // OpenPCOptionsMenu's frame pointer
    "  call _fve_pc_video_build\n"
    "  addl $4, %esp\n"
    "  popal\n"
    "  movl $0x00592495, %eax\n"  // eax is free here (not an argument of the original)
    "  jmp *%eax\n");

// ---- layout and scrolling ----
void LayOut() {
    if (g_laidOut || !PageAlive()) return;
    const nui::Vec2 a = nui::Position(g_first), b = nui::Position(g_second), base = nui::Position(g_last);
    if (b.y - a.y <= 0.0f || base.y <= b.y) return;   // retail positions not applied yet
    g_base = a;
    g_pitch = b.y - a.y;
    g_laidOut = true;
    g_appliedScroll = -1;
    std::vector<std::pair<float, nui::Component*>> retail;
    const int n = nui::EntryCount(g_list);
    for (int i = 0; i < n; ++i) {
        nui::Component* c = nui::Entry(g_list, i);
        bool ours = false;
        for (auto& r : g_rows.rows()) ours = ours || r.row.ptr == c;
        if (ours || !c) continue;
        const nui::Vec2 p = nui::Position(c);
        if (p.y >= a.y - 1.0f && p.y <= base.y + 1.0f) retail.push_back({p.y, c});
    }
    std::sort(retail.begin(), retail.end(), [](const auto& l, const auto& r) { return l.first < r.first; });
    g_all.clear();
    for (auto& e : retail) g_all.push_back({e.second, nui::Position(e.second).x});
    for (auto& r : g_rows.rows()) g_all.push_back({r.row.ptr, base.x});
    FVE_LOG("pc-video: %u game rows + %u settings, %d on the page, %.0f apart", (unsigned)retail.size(),
            (unsigned)g_rows.rows().size(), kVisibleRows, g_pitch);
}

int MaxScroll() { return std::max(0, (int)g_all.size() - kVisibleRows); }

void PlaceThumb() {
    if (!g_thumb.ptr) return;
    const int n = (int)g_all.size();
    if (n <= kVisibleRows) { nui::SetHidden(g_thumb.ptr, true); return; }
    const float track = g_pitch * kVisibleRows - 6.0f;
    const float natural = 248.0f;   // thumb sprite length at zoom 1 (measured)
    const float len = track * kVisibleRows / n;
    const float y = g_base.y + 3.0f + (track - len) * (float)g_scroll / (float)MaxScroll();
    nui::SetZoom(g_thumb.ptr, {1.0f, len / natural});
    nui::SetPosition(g_thumb.ptr, {g_base.x + 630.0f, y});   // inside the right edge of the frame
}

void ApplyScroll() {
    if (!g_laidOut || g_all.empty()) return;
    g_scroll = std::max(0, std::min(g_scroll, MaxScroll()));
    bool moved = false;   // a state change animates a row back to its data position
    for (int i = 0; i < (int)g_all.size() && !moved; ++i) {
        const int slot = i - g_scroll;
        const float want = slot >= 0 && slot < kVisibleRows ? g_base.y + g_pitch * slot : -4000.0f;
        moved = std::fabs(nui::Position(g_all[i].c).y - want) > g_pitch * 0.5f;
    }
    if (g_scroll == g_appliedScroll && !moved) return;
    g_appliedScroll = g_scroll;
    for (int i = 0; i < (int)g_all.size(); ++i) {
        nui::Component* c = g_all[i].c;
        nui::SetHidden(c, false);
        const int slot = i - g_scroll;
        if (slot >= 0 && slot < kVisibleRows) {
            nui::SetPosition(c, {g_all[i].x, g_base.y + g_pitch * (float)slot});
        } else {
            nui::SetPosition(c, {g_all[i].x, -4000.0f});   // away from the mouse
            nui::ReleasePrimitives(c);                     // and its text and sprites off screen
        }
    }
    PlaceThumb();
}

void FollowInput() {
    const long wheel = MouseQueue::Get().TakeWheel();
    if (!g_laidOut || !PageVisible()) return;
    if (wheel) {
        static long acc = 0;
        acc += wheel;
        while (acc >= 120) { --g_scroll; acc -= 120; }
        while (acc <= -120) { ++g_scroll; acc += 120; }
        if (wheel > 0 && wheel < 120) --g_scroll;   // high-resolution wheels
        if (wheel < 0 && wheel > -120) ++g_scroll;
    }
    // Keyboard / controller moved the selection onto a row outside the window.
    static int lastSel = -1;
    int sel = -1;
    if (nui::Component* c = nui::Entry(g_list, nui::SelectedEntry(g_list)))
        for (int i = 0; i < (int)g_all.size(); ++i)
            if (g_all[i].c == c) sel = i;
    if (sel >= 0 && sel != lastSel) {
        if (sel < g_scroll) g_scroll = sel;
        else if (sel >= g_scroll + kVisibleRows) g_scroll = sel - kVisibleRows + 1;
    }
    lastSel = sel;
    ApplyScroll();
}

// ---- Apply ----
TC void Hook_Apply(void* profile) {
    AdjustResolutionForAspect(profile);
    reinterpret_cast<void(TC*)(void*)>(kProfileApply)(profile);
    if (g_rows.InUse() && PageAlive())
        if (const int n = g_rows.SaveChanges()) FVE_LOG("pc-video: %d setting(s) saved (Apply)", n);
    FrontEndVideoCommit();
}

}  // namespace

void InstallPcVideo() {
    if (!ActiveProfile() || !nui::Available()) {
        FVE_LOG("pc-video: unsupported executable - settings not added to the Options menu");
        return;
    }
    g_inject = std::make_unique<CallSitePatch>("PcVideo/Build", kSiteFirstMapInsert, kPairCtor, (void*)&fve_pc_video_thunk);
    bool ok = g_inject->Enable();
    for (int i = 0; i < 2; ++i) {
        g_apply[i] = std::make_unique<CallSitePatch>("PcVideo/Apply", kSitesApply[i], kProfileApply, (void*)&Hook_Apply);
        ok = g_apply[i]->Enable() && ok;
    }
    FVE_LOG("pc-video: %s", ok ? "installed" : "PARTIALLY installed");
}

void PcVideoFrame() {
    ++g_frame;
    if (g_rows.empty()) { MouseQueue::Get().TakeWheel(); return; }
    if (!g_rows.InUse() || !PageAlive()) {
        FVE_LOG("pc-video: Video Options closed");
        Close();
        return;
    }
    LayOut();
    FollowInput();
    // Not drawn (another tab, or the menu is closing): take our rows' primitives off the screen;
    // the game re-creates them when the page draws again.
    static bool cleared = false;
    if (!PageVisible()) {
        if (!cleared) {
            for (auto& r : g_rows.rows()) nui::ReleasePrimitives(r.row.ptr);
            if (g_thumb.ptr) nui::ReleasePrimitives(g_thumb.ptr);
            cleared = true;
        }
    } else {
        cleared = false;
    }
    if (const int n = g_rows.SaveChanges()) FVE_LOG("pc-video: %d setting(s) saved", n);
}

bool PcVideoShowAspect(int value) {
    if (!PageAlive()) return false;
    nui::Component* s = nui::FindChild(g_list, "PC_OPTIONS_SCREEN_ASPECT_RATIO_TEXT_SLIDER");
    if (!s) return false;
    nui::ChangeSliderIndex(s, value);
    return true;
}

bool PcVideoShowResolution(int value) {
    if (!PageAlive()) return false;
    nui::Component* s = nui::FindChild(g_list, "PC_OPTIONS_RESOLUTION_TEXT_SLIDER");
    if (!s) return false;
    nui::ChangeSliderIndex(s, value);
    return true;
}

}  // namespace fve

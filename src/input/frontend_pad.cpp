// Controller in the front end (main menu, profiles, options, prompts).
//
// The front end (CNewFrontendGameComponent::Input, 0x42E3EE) already turns Xbox pad events into
// menu messages: 0 up, 1 down, 2 left, 3 right, 4 accept (A/Start), 5 back (B/Back), 22 Y, 23 X.
// It drops a pad event when a main-player pad is assigned (singleton 0x13B89A0) and the event
// came from another device; with our controller connected every device is accepted.
// The PC menus keep their own look; what they lack for a pad is added here:
//   * up/down in front-end lists (the PC list's message handler is an empty stub);
//   * options lists that finish appearing and highlight the selected row;
//   * A / B / X / Y on screens built from PC mouse buttons (Accept, Back, Yes/No, Delete,
//     Restore Defaults), pressed exactly as a mouse click would;
//   * movies skipped with A / B / Start / Back; the mouse pointer hidden while the pad drives.
#include "input/frontend_pad.h"

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <utility>

#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"
#include "ui/frontend_video.h"
#include "ui/nui.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))
constexpr uint32_t kGetType = 0x00A03B40;      // CInputEvent::GetType: [ecx+0x28]
constexpr uint32_t kHasMainPad = 0x0049BB50;   // singleton: [ecx+8]

std::unique_ptr<CallSitePatch> g_gate, g_movie;

// GFPlayFullScreenXBoxMovie (0x6286F0) skips a movie on a key press of Esc, Space or Enter
// (event type 1, key at +0). A, B, Start or Back on the controller now count as Esc.
TC int MovieEventType(uint8_t* ev) {
    int type = *reinterpret_cast<int*>(ev + 0x28);
    if (type == 0x13) {
        const int b = ev[8];
        if (b == 4 || b == 5 || b == 11 || b == 12) {
            *reinterpret_cast<int*>(ev) = 1;   // DIK_ESCAPE
            type = 1;
        }
    }
    return type;
}
std::unique_ptr<VtableSlotPatch> g_msg;
constexpr uint32_t kMsgOrig = 0x0055CB10;   // CManager vt[0]: dispatch a UI message


const char* CompName(uint8_t* c) {
    if (!c || IsBadReadPtr(c + 0x20, 4)) return "?";
    auto** data = *reinterpret_cast<char***>(c + 0x20);
    if (!data || IsBadReadPtr(data, 4) || !*data || IsBadReadPtr(*data, 4)) return "-";
    return *data;
}
uint8_t* Parent(uint8_t* c) {
    if (IsBadReadPtr(c + 0x118, 4)) return nullptr;
    auto* p = *reinterpret_cast<uint8_t**>(c + 0x118);
    return p ? p : *reinterpret_cast<uint8_t**>(c + 0xC8);
}
std::unique_ptr<VtableSlotPatch> g_listState, g_screenState;
uint8_t* g_activeList = nullptr;     // CFrontEndList whose screen is up (state 3)
uint8_t* g_activeScreen = nullptr;   // CFrontEndScreen last shown (state 5)
bool InFrontEnd() { return *reinterpret_cast<void**>(0x013B86A0) == nullptr; }   // no world yet
// The screen on top of CFrontEndManager's screen stack (manager 0x595582, deque at +0x20,
// size 0x59A8F3(+0x30, +0x20), top 0x59B039(+0x20)).
uint8_t* TopScreen() {
    auto* fem = reinterpret_cast<uint8_t*(*)()>(0x00595582)();
    if (!fem) return nullptr;
    const int n = reinterpret_cast<int(TC*)(void*, void*)>(0x0059A8F3)(fem + 0x30, fem + 0x20);
    if (n <= 0) return nullptr;
    auto** top = reinterpret_cast<uint8_t**(TC*)(void*)>(0x0059B039)(fem + 0x20);
    return top ? *top : nullptr;
}
uint8_t* g_focus = nullptr;          // our selection on a screen without an Xbox list
uint8_t* g_helpers[8];               // the buttons under an options list (see HelperFocus)
int g_helperN = 0, g_helperSel = -1;
uint8_t* g_helperList = nullptr;
constexpr uint32_t kScreenVt = 0x012497E4, kButtonVt = 0x01249554, kNavButtonVt = 0x0124B04C;

TC void ListState(uint8_t* c, int state) {
    if (!strcmp(CompName(c), "UI_FRONTEND_LIST_VIDEO_MENU")) FrontEndVideoListState(c, state);
    if (state == 3 || state == 5) g_activeList = c;   // options lists stay in 5 on PC
    else if ((state == 6 || state == 0 || state == 4) && c == g_activeList) g_activeList = nullptr;
    reinterpret_cast<void(TC*)(void*, int)>(0x0054CBF0)(c, state);
}
// The title screen ("Press Left Mouse Button To Continue", UI_PRESS_START_TEXT) says to press
// any button while a controller is connected, and any controller button continues.
uint8_t* g_titleScreen = nullptr;
int g_titleShown = -1;   // -1 untouched, 0 the game's text, 1 ours
bool IsTitle(uint8_t* c) { return c && !strcmp(CompName(c), "UI_FRONTEND_PRESS_START_MENU"); }
TC void ScreenState(uint8_t* c, int state) {
    if (IsTitle(c)) {
        if (state == 5) { g_titleScreen = c; g_titleShown = -1; }
        else if (state == 6 || state == 0) g_titleScreen = nullptr;
    }
    if (state == 5 || state == 6 || state == 0) {   // a screen came or went: its buttons may be freed
        g_helperSel = -1;
        g_helperN = 0;
        g_helperList = nullptr;
        g_focus = nullptr;
    }
    if (state == 5) { g_activeScreen = c; g_focus = nullptr; }
    else if (state == 6 && c == g_activeScreen) { g_activeScreen = nullptr; g_focus = nullptr; }
    reinterpret_cast<void(TC*)(void*, int)>(0x0052CF40)(c, state);
}
// CFrontEndList's message handler (input interface, vtable 0x12491FC slot 1) is an empty
// "ret 4" in the PC build, although the list still registers for messages 0 (up) and 1 (down)
// when its screen is up (state 3, 0x54D056). The scrolling itself survives as the list's
// ScrollUp / ScrollDown (vtable 0x1249224 +0x2F0 / +0x2F4), so the handler is restored here.
std::unique_ptr<VtableSlotPatch> g_listMsg;
TC void ListMessage(uint8_t* in, int msg) {
    uint8_t* list = in - 4;
    auto** vt = *reinterpret_cast<void***>(list);
    if ((msg == 0 || msg == 1) && !strstr(CompName(list), "MAIN_MENU")) {   // options lists don't wrap
        auto** first = *reinterpret_cast<uint8_t***>(list + 0x164);
        auto** last = *reinterpret_cast<uint8_t***>(list + 0x168);
        const int count = first ? (int)(last - first) : 0;
        const int sel = *reinterpret_cast<int*>(list + 0x15C);
        if ((msg == 0 && sel <= 0) || (msg == 1 && sel >= count - 1)) return;
    }
    if (msg == 0) reinterpret_cast<void(TC*)(void*)>(vt[0x2F0 / 4])(list);
    else if (msg == 1) reinterpret_cast<void(TC*)(void*)>(vt[0x2F4 / 4])(list);
}

uint8_t* ScreenOf(uint8_t* c) {
    for (int d = 0; c && d < 12; ++d, c = Parent(c))
        if (*reinterpret_cast<uint32_t*>(c) == kScreenVt) return c;
    return nullptr;
}
void VCall0(uint8_t* c, uint32_t slot) { reinterpret_cast<void(TC*)(void*)>((*reinterpret_cast<uint32_t**>(c))[slot / 4])(c); }
void SetState(uint8_t* c, int st) {
    reinterpret_cast<void(TC*)(void*, int)>((*reinterpret_cast<uint32_t**>(c))[0xC0 / 4])(c, st);
}
// A mouse click on a front-end button without the mouse: press (+0x248) then release (+0x24C),
// the release running the button's action.
bool Click(uint8_t* c) {
    const uint32_t vt = *reinterpret_cast<uint32_t*>(c);
    if (vt != kButtonVt && vt != kNavButtonVt) return false;
    VCall0(c, 0x248);
    VCall0(c, 0x24C);
    return true;
}
uint8_t* ListSelection(uint8_t* list) {
    auto** b = *reinterpret_cast<uint8_t***>(list + 0x164);
    auto** e = *reinterpret_cast<uint8_t***>(list + 0x168);
    const uint32_t i = *reinterpret_cast<uint32_t*>(list + 0x15C);
    return (b && i < (uint32_t)(e - b)) ? b[i] : nullptr;
}
// The registered input listeners of a class on the active screen, in registration order.
int ScreenButtons(uint8_t* mgr, uint32_t vt, uint8_t** out, int max) {
    int n = 0;
    for (uint32_t head : {0x0Cu, 0x04u}) {
        auto* h = *reinterpret_cast<uint8_t**>(mgr + head);
        if (!h) continue;
        int i = 0;
        for (auto* e = *reinterpret_cast<uint8_t**>(h); e && e != h && i < 400 && n < max; e = *reinterpret_cast<uint8_t**>(e), ++i) {
            auto* in = *reinterpret_cast<uint8_t**>(e + 8);
            if (!in) continue;
            uint8_t* c = in - 4;
            if (*reinterpret_cast<uint32_t*>(c) != vt || ScreenOf(c) != g_activeScreen) continue;
            out[n++] = c;
        }
    }
    return n;
}
bool NameIs(uint8_t* c, const char* n) { return strcmp(CompName(c), n) == 0; }

// Scrolling lists of buttons built at run time (the save game list): NUISystem::CDynamicList.
// Its own ScrollSelectionUp / ScrollSelectionDown (vtable +0x244 / +0x248) move the highlight and
// scroll the visible rows with it; +0x16C is the selected row, +0x174/+0x178 the rows.
constexpr uint32_t kDynamicListVt = 0x01246E44;
uint8_t* DynamicListOf(uint8_t* c) {
    for (int d = 0; c && d < 4; ++d, c = Parent(c))
        if (*reinterpret_cast<uint32_t*>(c) == kDynamicListVt) return c;
    return nullptr;
}
uint8_t* DynamicRow(uint8_t* list, int i) {
    auto** b = *reinterpret_cast<uint8_t***>(list + 0x174);
    auto** e = *reinterpret_cast<uint8_t***>(list + 0x178);
    return (b && i >= 0 && i < (int)(e - b)) ? b[i] : nullptr;
}
// Lists of buttons that show a window of rows with scroll arrows (save games, profiles):
// NUISystem::CScrollableList. +0xB0/+0xB4 its rows (CCountedPointer, 8 bytes each), +0x15C the
// first row shown, +0x160 how many are shown. Its input handler (vtable at +4, slot 1) scrolls
// the window on events 0x24 (up) and 0x25 (down), as the mouse wheel does.
constexpr uint32_t kScrollableListVt = 0x0124A72C;
bool ScrollableListMove(uint8_t* mgr, int msg) {
    uint8_t* b[64];
    const int n = ScreenButtons(mgr, kButtonVt, b, 64);
    uint8_t* list = nullptr;
    for (int i = 0; i < n && !list; ++i) {
        uint8_t* p = Parent(b[i]);
        if (p && *reinterpret_cast<uint32_t*>(p) == kScrollableListVt) list = p;
    }
    if (!list) return false;
    auto* rb = *reinterpret_cast<uint8_t***>(list + 0xB0);
    auto* re = *reinterpret_cast<uint8_t***>(list + 0xB4);
    const int count = rb ? (int)((reinterpret_cast<uint8_t*>(re) - reinterpret_cast<uint8_t*>(rb)) / 8) : 0;
    if (count <= 0 || count > 256) return false;
    auto row = [&](int i) { return rb[i * 2]; };   // CCountedPointer: {pointer, reference block}
    auto isButton = [&](int i) { uint8_t* r = row(i); return r && *reinterpret_cast<uint32_t*>(r) == kButtonVt; };
    int& first = *reinterpret_cast<int*>(list + 0x15C);
    const int shown = *reinterpret_cast<int*>(list + 0x160);
    int cur = -1;
    for (int i = 0; i < count; ++i)
        if (row(i) == g_focus) cur = i;
    int next;
    if (cur < 0) {
        next = first >= 0 && first < count ? first : 0;
    } else {
        next = cur;
        for (int i = cur + (msg == 1 ? 1 : -1); i >= 0 && i < count; i += msg == 1 ? 1 : -1)
            if (isButton(i)) { next = i; break; }
    }
    if (!isButton(next)) return false;
    // Scroll the window until the row is in it (the list's own scrolling, as the wheel).
    auto* in = list + 4;
    auto handler = reinterpret_cast<void(TC*)(void*, int)>((*reinterpret_cast<uint32_t**>(in))[1]);
    for (int guard = 0; guard < count && next < first; ++guard) handler(in, 0x24);
    for (int guard = 0; guard < count && shown > 0 && next >= first + shown; ++guard) handler(in, 0x25);
    if (g_focus && g_focus != row(next)) SetState(g_focus, 4);   // un-highlight, as the mouse leaving
    g_focus = row(next);
    SetState(g_focus, 3);                                         // highlight, as the mouse arriving
    return true;
}

// Up / down in a dynamic list on the screen. Returns true when it handled the press.
bool DynamicListMove(uint8_t* mgr, int msg) {
    uint8_t* b[64];
    const int n = ScreenButtons(mgr, kButtonVt, b, 64);
    uint8_t* list = nullptr;
    for (int i = 0; i < n && !list; ++i) list = DynamicListOf(b[i]);
    static int diag = 0;
    if (!list) {
        if (n && diag++ < 3) {   // what the screen's buttons sit in, for screens not handled here
            char chain[256];
            int o = 0;
            uint8_t* c = b[0];
            for (int d = 0; c && d < 5 && o < 200; ++d, c = Parent(c))
                o += snprintf(chain + o, sizeof chain - o, " %s(%08X)", CompName(c), *reinterpret_cast<uint32_t*>(c));
            FVE_LOG("frontend-pad: up/down over %d buttons:%s", n, chain);
        }
        return false;
    }
    if (diag < 100 && diag++ >= 0) {
        auto** rb = *reinterpret_cast<uint8_t***>(list + 0x174);
        auto** re = *reinterpret_cast<uint8_t***>(list + 0x178);
        if (diag <= 3)
            FVE_LOG("frontend-pad: %s: list %s, %d rows, row %d selected, first shown %d of %d", msg ? "down" : "up",
                    CompName(list), rb ? (int)(re - rb) : 0, *reinterpret_cast<int*>(list + 0x16C),
                    *reinterpret_cast<int*>(list + 0x168), *reinterpret_cast<int*>(list + 0x170));
    }
    int& sel = *reinterpret_cast<int*>(list + 0x16C);
    if (sel < 0 || !DynamicRow(list, sel)) {   // nothing highlighted yet: start on the first row
        if (!DynamicRow(list, 0)) return false;
        sel = 0;
        SetState(DynamicRow(list, 0), 3);
    } else {
        reinterpret_cast<void(TC*)(void*)>((*reinterpret_cast<uint32_t**>(list))[(msg == 0 ? 0x244 : 0x248) / 4])(list);
    }
    if (g_focus && g_focus != DynamicRow(list, sel) && DynamicListOf(g_focus) != list) SetState(g_focus, 4);
    g_focus = DynamicRow(list, sel);   // A presses the highlighted row
    return true;
}
bool NameStarts(uint8_t* c, const char* n) { return strncmp(CompName(c), n, strlen(n)) == 0; }
// The buttons under an options list (Apply / Cancel / Defaults): down from the last row moves the
// pad onto them, left / right between them, up back into the list, A presses one.
bool HelperName(uint8_t* c) {
    for (const char* n : {"UI_ACCEPT", "UI_APPLY", "UI_OK", "UI_CANCEL", "UI_BACK", "UI_DEFAULTS", "UI_RESET"})
        if (NameStarts(c, n)) return true;
    return false;
}
int CollectHelpers(uint8_t* mgr) {
    uint8_t* nav[160];
    const int n = ScreenButtons(mgr, kNavButtonVt, nav, 160);
    g_helperN = 0;
    for (int i = 0; i < n && g_helperN < 8; ++i)
        if (HelperName(nav[i]) && !nui::IsHidden(nav[i])) g_helpers[g_helperN++] = nav[i];
    for (int i = 1; i < g_helperN; ++i)   // left to right as drawn
        for (int j = i; j > 0 && nui::Position(g_helpers[j]).x < nui::Position(g_helpers[j - 1]).x; --j)
            std::swap(g_helpers[j], g_helpers[j - 1]);
    return g_helperN;
}
void HelperFocus(int i) {
    if (g_helperSel >= 0 && g_helperSel < g_helperN) {
        SetState(g_helpers[g_helperSel], 4);
        nui::PadMark(g_helpers[g_helperSel], false);
    }
    g_helperSel = i;
    if (i >= 0 && i < g_helperN) {
        SetState(g_helpers[i], 3);
        nui::PadMark(g_helpers[i], true);
    }
}
void LeaveHelpers() {
    if (g_helperSel >= 0) HelperFocus(-1);
    g_helperSel = -1;
    g_helperList = nullptr;
}
bool InHelpers() { return g_helperSel >= 0; }

// Controller commands the PC front end has no Xbox handler for. Returns true when consumed.
bool PadCommand(uint8_t* mgr, int msg) {
    if (uint8_t* top = TopScreen()) {
        if (top != g_activeScreen) g_focus = nullptr;
        g_activeScreen = top;
    }
    if (!g_activeScreen) return false;
    const bool listUp = g_activeList && ScreenOf(g_activeList) == g_activeScreen;
    if (InHelpers() && (!listUp || g_helperList != g_activeList)) LeaveHelpers();
    if (InHelpers()) {
        if (msg == 2 || msg == 3) {
            const int next = g_helperSel + (msg == 3 ? 1 : -1);
            if (next >= 0 && next < g_helperN) HelperFocus(next);
            return true;
        }
        if (msg == 0) { LeaveHelpers(); return true; }
        if (msg == 1) return true;
        if (msg == 4) {
            uint8_t* b = g_helpers[g_helperSel];
            LeaveHelpers();
            return Click(b);
        }
    } else if (msg == 1 && listUp) {
        auto** first = *reinterpret_cast<uint8_t***>(g_activeList + 0x164);
        auto** last = *reinterpret_cast<uint8_t***>(g_activeList + 0x168);
        const int count = first ? (int)(last - first) : 0;
        const int sel = *reinterpret_cast<int*>(g_activeList + 0x15C);
        if (count > 0 && sel >= count - 1 && CollectHelpers(mgr) > 0) {
            int start = 0;
            for (int i = 0; i < g_helperN; ++i)
                if (NameStarts(g_helpers[i], "UI_ACCEPT") || NameStarts(g_helpers[i], "UI_APPLY")) start = i;
            g_helperList = g_activeList;
            if (uint8_t* row = ListSelection(g_activeList)) SetState(row, 4);
            HelperFocus(start);
            return true;
        }
    }
    if ((msg == 2 || msg == 3) && listUp) return false;   // the row's slider steps on 20/21 itself
    if (msg == 4) {   // A / Start: the highlighted item, or the screen's Accept / Apply
        uint8_t* c = listUp ? ListSelection(g_activeList) : g_focus;
        const uint32_t vt = c ? *reinterpret_cast<uint32_t*>(c) : 0;
        if (vt == kButtonVt || vt == kNavButtonVt) return Click(c);
        uint8_t* nav[160];
        const int n = ScreenButtons(mgr, kNavButtonVt, nav, 160);
        for (const char* want : {"UI_ACCEPT", "UI_APPLY", "UI_OK"})
            for (int i = 0; i < n; ++i)
                if (NameStarts(nav[i], want)) return Click(nav[i]);
        return false;
    }
    if (msg == 5) {   // B / Back: the screen's Back or Cancel button
        uint8_t* nav[64];
        const int n = ScreenButtons(mgr, kNavButtonVt, nav, 64);
        for (const char* want : {"UI_BACK", "UI_CANCEL"})
            for (int i = 0; i < n; ++i)
                if (NameIs(nav[i], want)) return Click(nav[i]);
        // Yes / No prompts (Quit, Delete Profile) have no Back button: B answers No.
        for (uint32_t vt : {kNavButtonVt, kButtonVt}) {
            uint8_t* b[64];
            const int m = ScreenButtons(mgr, vt, b, 64);
            for (int i = 0; i < m; ++i) {
                const char* nm = CompName(b[i]);
                const size_t l = strlen(nm);
                if (l >= 3 && !strcmp(nm + l - 3, "_NO")) return Click(b[i]);
            }
        }
        return false;
    }
    if (msg == 22 || msg == 23) {   // Y: Delete (profiles); X: Restore Defaults (options screens)
        uint8_t* nav[160];
        const int n = ScreenButtons(mgr, kNavButtonVt, nav, 160);
        static const char* const kDelete[] = {"UI_DELETE"};
        static const char* const kDefaults[] = {"UI_DEFAULTS_GAME", "UI_DEFAULTS_AUDIO", "UI_DEFAULTS_VIDEO", "UI_RESET"};
        const char* const* want = msg == 22 ? kDelete : kDefaults;
        const int count = msg == 22 ? 1 : 4;
        for (int k = 0; k < count; ++k)
            for (int i = 0; i < n; ++i)
                if (NameIs(nav[i], want[k])) return Click(nav[i]);
        return false;
    }
    if ((msg == 0 || msg == 1) && listUp) {   // up / down in the screen's list
        ListMessage(g_activeList + 4, msg);
        return true;
    }
    if (!listUp && (msg == 0 || msg == 1) && (ScrollableListMove(mgr, msg) || DynamicListMove(mgr, msg))) return true;
    if (!listUp && msg <= 3) {   // up/down/left/right over the screen's buttons (Yes / No prompts too)
        uint8_t* b[64];
        int n = ScreenButtons(mgr, kButtonVt, b, 64);
        if (n == 0) {   // prompts built from PC buttons: everything except Back / Cancel / arrows
            uint8_t* nav[64];
            const int m = ScreenButtons(mgr, kNavButtonVt, nav, 64);
            for (int i = 0; i < m && n < 64; ++i) {
                const char* nm = CompName(nav[i]);
                if (strstr(nm, "ARROW") || !strcmp(nm, "UI_BACK") || !strcmp(nm, "UI_CANCEL")) continue;
                b[n++] = nav[i];
            }
        }
        if (n == 0) return false;
        int cur = -1;
        for (int i = 0; i < n; ++i)
            if (b[i] == g_focus) cur = i;
        int next;
        if (cur < 0) {   // first press: start on "No" where there is one, so A never confirms by accident
            next = 0;
            for (int i = 0; i < n; ++i) {
                const char* nm = CompName(b[i]);
                const size_t l = strlen(nm);
                if (l >= 3 && !strcmp(nm + l - 3, "_NO")) next = i;
            }
        } else {
            next = (msg == 1 || msg == 3) ? (cur + 1) % n : (cur + n - 1) % n;
        }
        if (g_focus && cur >= 0) {
            SetState(g_focus, 4);   // un-highlight, as the mouse leaving
            nui::PadMark(g_focus, false);
        }
        g_focus = b[next];
        SetState(g_focus, 3);       // highlight, as the mouse arriving
        nui::PadMark(g_focus, true);
        return true;
    }
    return false;
}

// Pad vs mouse in the front end: once a controller command arrives, the mouse's "moved"
// message (0x19, sent every frame with the cursor position) stops reaching the menus until
// the mouse really moves, so the item under a resting cursor can't take the selection back.
POINT g_padCursor{};

// ---- Option lists, sliders and the pointer (approach as in AlbionSecrets' FableControllerSupport) ----
// CFrontEndList::Update (0x54C430) only moves a list from "appearing" (5) to "up" (3) when a
// PC-only transition check passes, which the options lists never do: their rows then never
// become selectable. Finish the move with the generic transition check (vtable +0xC4), and keep
// the selected row highlighted (3) and the others not (4).
std::unique_ptr<VtableSlotPatch> g_listUpdate, g_sliderEv, g_textSliderEv, g_sliderSt, g_textSliderSt, g_cursorDraw;
bool StatesToDoEmpty(uint8_t* c) {
    auto* head = *reinterpret_cast<uint8_t**>(c + 0x13C);
    return !head || *reinterpret_cast<uint8_t**>(head) == head;
}
void SelectionVisuals(uint8_t* list) {
    auto** b = *reinterpret_cast<uint8_t***>(list + 0x164);
    auto** e = *reinterpret_cast<uint8_t***>(list + 0x168);
    const int sel = *reinterpret_cast<int*>(list + 0x15C);
    for (int i = 0; b && b + i < e; ++i) {
        uint8_t* ch = b[i];
        if (!ch) continue;
        const uint32_t cur = *reinterpret_cast<uint32_t*>(ch + 0x144), req = *reinterpret_cast<uint32_t*>(ch + 0x14C);
        if (i == sel) { if (cur != 3 && cur != 8 && req != 3 && req != 8) SetState(ch, 3); }
        else if (cur != 4 && req != 4) SetState(ch, 4);
    }
}
TC void ListUpdate(uint8_t* list, float dt) {
    reinterpret_cast<void(TC*)(void*, float)>(0x0054C430)(list, dt);
    if (!InFrontEnd()) return;
    FrontEndVideoFrame(list);
    const uint32_t target = *reinterpret_cast<uint32_t*>(list + 0x14C);
    if ((target == 5 || target == 6) && StatesToDoEmpty(list) &&
        reinterpret_cast<bool(TC*)(void*)>((*reinterpret_cast<uint32_t**>(list))[0xC4 / 4])(list))
        SetState(list, target == 5 ? 3 : 0);
    if (*reinterpret_cast<uint32_t*>(list + 0x14C) == 3 && StatesToDoEmpty(list) && GamepadConnected() &&
        !(InHelpers() && list == g_helperList))
        SelectionVisuals(list);
}
// Front-end sliders step on left/right (20/21); their A/B (4/5) would open the console's modal
// slider pop-up, so those are dropped, as are events for sliders not on the top screen.
// Left / right (20 / 21, also sent by the left stick to every slider listening) only step the
// slider of the selected row; none while the pad is on the buttons under the list.
bool SliderOfSelectedRow(uint8_t* slider) {
    if (InHelpers()) return false;
    if (!g_activeList || ScreenOf(g_activeList) != TopScreen()) return true;
    uint8_t* row = ListSelection(g_activeList);
    if (!row) return true;
    for (uint8_t* c = slider; c && c != g_activeList; c = Parent(c))
        if (c == row) return true;
    return false;
}
TC void SliderEvent(uint8_t* in, int ev) {
    if (InFrontEnd() && (ev == 4 || ev == 5 || ScreenOf(in - 4) != TopScreen())) return;
    if (InFrontEnd() && (ev == 20 || ev == 21) && !SliderOfSelectedRow(in - 4)) return;
    reinterpret_cast<void(TC*)(void*, int)>(0x0054AC90)(in, ev);
}
TC void TextSliderEvent(uint8_t* in, int ev) {
    if (InFrontEnd() && (ev == 4 || ev == 5 || ScreenOf(in - 4) != TopScreen())) return;
    if (InFrontEnd() && (ev == 20 || ev == 21) && !SliderOfSelectedRow(in - 4)) return;
    reinterpret_cast<void(TC*)(void*, int)>(0x00549440)(in, ev);
}
// Sliders put back to "inactive" (0) stay registered for input; unregister them.
void SliderInactive(uint8_t* c, int state) {
    if (state == 0 && InFrontEnd()) {
        auto* mgr = reinterpret_cast<uint8_t*(*)()>(0x0041E5F2)();
        if (mgr) reinterpret_cast<void(TC*)(void*, void*)>((*reinterpret_cast<uint32_t**>(mgr))[0x14 / 4])(mgr, c + 4);
    }
}
TC void SliderState(uint8_t* c, int st) {
    reinterpret_cast<void(TC*)(void*, int)>(0x0054A990)(c, st);
    SliderInactive(c, st);
}
TC void TextSliderState(uint8_t* c, int st) {
    reinterpret_cast<void(TC*)(void*, int)>(0x00548F40)(c, st);
    SliderInactive(c, st);
}
bool g_padMode = false;
// The front end's mouse pointer (CMouseCursor::Draw, 0x41AFA0) is drawn invisible while the
// controller drives the menus: alpha (+0x97) 0 and "no render" (+0x170) for that draw.
uint8_t* g_cursor = nullptr;
DWORD g_cursorDrawn = 0;
TC void CursorDraw(uint8_t* c, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    using Fn = void(TC*)(void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    g_cursor = c;
    g_cursorDrawn = GetTickCount();
    static bool hidden = false;
    if (g_padMode && GamepadConnected()) {
        hidden = true;
        const uint8_t alpha = c[0x97];
        c[0x97] = 0;
        c[0x170] = 1;
        reinterpret_cast<Fn>(0x0041AFA0)(c, a, b, d, e, f);
        c[0x97] = alpha;
        return;
    }
    if (hidden) { c[0x170] = 0; hidden = false; }
    reinterpret_cast<Fn>(0x0041AFA0)(c, a, b, d, e, f);
}

// Pad commands first; the mouse's per-frame "moved" message is held back while the pad drives.
TC void Msg(uint8_t* mgr, int msg) {
    const uint32_t ret = (uint32_t)__builtin_return_address(0);
    const bool fromFrontEnd = ret >= 0x0042E3EE && ret < 0x0042E990;
    if (fromFrontEnd && (msg <= 5 || msg == 22 || msg == 23) && GamepadConnected()) {
        if (msg != 4 && IsTitle(TopScreen())) msg = 4;   // any button continues
        g_padMode = true;
        GetCursorPos(&g_padCursor);
        if (PadCommand(mgr, msg)) return;
    }
    if (fromFrontEnd && msg == 0x19 && g_padMode) {
        POINT p;
        GetCursorPos(&p);
        if (p.x == g_padCursor.x && p.y == g_padCursor.y) return;   // resting mouse: ignore
        g_padMode = false;
    }
    reinterpret_cast<void(TC*)(void*, int)>(kMsgOrig)(mgr, msg);
}

TC bool HasMainPad(void* single) {
    if (GamepadConnected()) return false;   // accept our controller whatever device it reports
    return reinterpret_cast<bool(TC*)(void*)>(kHasMainPad)(single);
}

}  // namespace

void FrontEndPadFrame() {
    auto isButton = [](uint8_t* c) {
        if (!c || IsBadReadPtr(c, 4)) return false;
        const uint32_t vt = *reinterpret_cast<uint32_t*>(c);
        return vt == kButtonVt || vt == kNavButtonVt;
    };
    if (!InFrontEnd()) {   // the front end is being torn down: its buttons are gone
        g_focus = nullptr;
        g_helperSel = -1;
        g_helperN = 0;
        g_helperList = nullptr;
    } else if (g_padMode && GamepadConnected()) {
        if (g_focus && !isButton(g_focus)) g_focus = nullptr;
        // A Yes / No prompt shows the pad's choice from the start: "No", so A never confirms by accident.
        uint8_t* top = TopScreen();
        if (top && !g_focus && !InHelpers() && !(g_activeList && ScreenOf(g_activeList) == top)) {
            if (auto* mgr = reinterpret_cast<uint8_t*(*)()>(0x0041E5F2)()) {
                for (uint32_t vt : {kNavButtonVt, kButtonVt}) {
                    uint8_t* b[64];
                    const int m = ScreenButtons(mgr, vt, b, 64);
                    for (int i = 0; i < m && !g_focus; ++i) {
                        const char* nm = CompName(b[i]);
                        const size_t l = strlen(nm);
                        if (l >= 3 && !strcmp(nm + l - 3, "_NO") && ScreenOf(b[i]) == top) {
                            g_focus = b[i];
                            SetState(g_focus, 3);
                        }
                    }
                }
            }
        }
        if (InHelpers() && g_helperSel < g_helperN && isButton(g_helpers[g_helperSel]))
            nui::PadMark(g_helpers[g_helperSel], true);
        else if (g_focus && ScreenOf(g_focus) == TopScreen()) nui::PadMark(g_focus, true);
    }
    if (!g_titleScreen || TopScreen() != g_titleScreen) return;
    const int want = GamepadConnected() ? 1 : 0;
    if (want == g_titleShown) return;
    auto* text = nui::FindChild(g_titleScreen, "UI_PRESS_START_TEXT");
    if (!text) return;
    nui::SetText(text, want ? L"Press Any Button To Continue" : L"TEXT_GUI_MENU_PRESS_BUTTON");
    g_titleShown = want;
    FVE_LOG("frontend-pad: title prompt -> %s", want ? "controller" : "mouse");
}

bool FrontEndCursor(float* x, float* y) {
    if (!g_cursor || GetTickCount() - g_cursorDrawn > 250) return false;
    *x = *reinterpret_cast<float*>(g_cursor + 0x34);
    *y = *reinterpret_cast<float*>(g_cursor + 0x38);
    return true;
}

void InstallFrontendPad() {
    g_gate = std::make_unique<CallSitePatch>("FrontendPad/Gate", 0x0042E737, kHasMainPad, (void*)&HasMainPad);
    g_msg = std::make_unique<VtableSlotPatch>("FrontendPad/Msg", 0x01230134, kMsgOrig, (void*)&Msg);
    g_movie = std::make_unique<CallSitePatch>("FrontendPad/MovieSkip", 0x00628A17, kGetType, (void*)&MovieEventType);
    FVE_LOG("frontend-pad: controller skips movies %s", g_movie->Enable() ? "on" : "failed");
    const bool b = g_gate->Enable();
    FVE_LOG("frontend-pad: pad commands %s", g_msg->Enable() ? "on" : "failed");
    g_listUpdate = std::make_unique<VtableSlotPatch>("FrontendPad/ListUpdate", 0x01249228, 0x0054C430, (void*)&ListUpdate);
    g_sliderEv = std::make_unique<VtableSlotPatch>("FrontendPad/SliderEvent", 0x01248CE4, 0x0054AC90, (void*)&SliderEvent);
    g_textSliderEv = std::make_unique<VtableSlotPatch>("FrontendPad/TextSliderEvent", 0x01248A6C, 0x00549440, (void*)&TextSliderEvent);
    g_sliderSt = std::make_unique<VtableSlotPatch>("FrontendPad/SliderState", 0x01248DC4, 0x0054A990, (void*)&SliderState);
    g_textSliderSt = std::make_unique<VtableSlotPatch>("FrontendPad/TextSliderState", 0x01248B4C, 0x00548F40, (void*)&TextSliderState);
    g_cursorDraw = std::make_unique<VtableSlotPatch>("FrontendPad/CursorDraw", 0x0124C234, 0x0041AFA0, (void*)&CursorDraw);
    FVE_LOG("frontend-pad: option lists %d sliders %d %d %d %d pointer %d", g_listUpdate->Enable(), g_sliderEv->Enable(),
            g_textSliderEv->Enable(), g_sliderSt->Enable(), g_textSliderSt->Enable(), g_cursorDraw->Enable());
    g_listMsg = std::make_unique<VtableSlotPatch>("FrontendPad/ListMessage", 0x012491FC + 4, 0x0054C420, (void*)&ListMessage);
    FVE_LOG("frontend-pad: front-end list up/down %s", g_listMsg->Enable() ? "restored" : "failed");
    g_listState = std::make_unique<VtableSlotPatch>("FrontendPad/ListState", 0x01249224 + 0xC0, 0x0054CBF0, (void*)&ListState);
    g_screenState = std::make_unique<VtableSlotPatch>("FrontendPad/ScreenState", 0x012497E4 + 0xC0, 0x0052CF40, (void*)&ScreenState);
    FVE_LOG("frontend-pad: screen tracking %d %d, device gate %s", g_listState->Enable(), g_screenState->Enable(),
            b ? "on" : "failed");
}

}  // namespace fve

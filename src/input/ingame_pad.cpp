// Controller navigation for the in-game PC screens (see ingame_pad.h).
//
// The game routes pad and keyboard events for the pause menu and its pop-ups through
// CInputProcessInventory::ProcessInput (vtable slot 0x01237708) and the quest-failed /
// hero-died screen through CInputProcessQuestCompletionUI::ProcessInput (0x01237E10). Both
// are replaced here: when a pad event arrives while one of the mouse-only screens is up, the
// pad drives it (left/right picks a button, A presses it, B backs out) and the event is marked
// as performed; anything else goes to the game's own handler unchanged.
//
// Game facts (offsets, type ids, component names) as documented by AlbionSecrets'
// FableControllerSupport; the code here is this mod's own.
#include "input/ingame_pad.h"

#include <windows.h>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <memory>
#include <unordered_map>

#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"
#include "ui/nui.h"
#include "ui/quest_screens.h"
#include "ui/exp_screen.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))

struct InputEvent {          // CInputEvent (0x34)
    uint8_t data[0x20];
    uint32_t device;         // 1 = joystick / pad
    int32_t number;
    uint32_t type;           // 17 = joystick position
    float currentTime, startTime;
};

constexpr uint32_t kInventoryInputSlot = 0x01237708, kInventoryInput = 0x00689DF0;
constexpr uint32_t kQuestInputSlot = 0x01237E10, kQuestInput = 0x00691130;
constexpr uint32_t kIsEventGameAction = 0x00687CF0;   // CInputProcess::IsEventGameAction(action, ev)
constexpr uint32_t kIsPressed = 0x00687A90, kIsReleased = 0x00687B30, kIsHeld = 0x00687BD0;
constexpr uint32_t kSetPerformed = 0x00A0D390;        // CProcessedInput::SetPerformed
constexpr uint32_t kJoystickPos = 0x00A043A0;         // CInputEvent::GetJoystickPos(float[2])
constexpr uint32_t kMainGame = 0x013B86A0;
constexpr uint32_t kGetMainPlayer = 0x00449970, kControlledCreature = 0x00487DC0, kMapLowerBound = 0x0040F020;
constexpr uint32_t kKeyRedefiner = 0x013B8AC8, kRedefinerList = 0x013B8AC4;

// Game actions (control scheme).
constexpr int kActSelect = 25, kActSelect2 = 33, kActBack = 34, kActUp = 37, kActDown = 38, kActLeft = 39, kActRight = 40;
// Thing component types.
constexpr int kTciInventory = 17, kTciQuestCompletion = 252;

std::unique_ptr<VtableSlotPatch> g_inventoryPatch, g_questPatch;
std::unordered_map<void*, int> g_pairSel;   // pop-up / container -> highlighted button (0/1)
bool g_stickLeft = false, g_stickRight = false;

bool Sane(const void* p) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return a >= 0x10000 && a < 0x7FFF0000;
}
template <class T> T At(const void* p, uint32_t off) { return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off); }
template <class F> F VSlot(void* c, uint32_t off) { return reinterpret_cast<F>((*reinterpret_cast<uint32_t**>(c))[off / 4]); }

// ---- UI component helpers ----
uint32_t TypeOf(void* c) { return VSlot<uint32_t(TC*)(void*)>(c, 0x104)(c); }
uint32_t TargetState(void* c) { return VSlot<uint32_t(TC*)(void*)>(c, 0x15C)(c); }
void SetState(void* c, uint32_t s) { VSlot<void(TC*)(void*, uint32_t)>(c, 0xC0)(c, s); }
void* ParentOf(void* c) { return VSlot<void*(TC*)(void*)>(c, 0xD0)(c); }
bool Observes(void* c, int event) {
    void* obs = static_cast<uint8_t*>(c) + 4;
    return VSlot<bool(TC*)(void*, int)>(obs, 0x08)(obs, event);
}
void* Child(void* c, const char* name) { return Sane(c) ? nui::FindChild(static_cast<nui::Component*>(c), name) : nullptr; }

// Every component named `name` under `c` (depth-first), until `fn` returns true.
template <class Fn> bool ForEachNamed(void* c, const char* name, Fn&& fn, int depth = 0) {
    if (!Sane(c) || depth > 12) return false;
    auto* comp = static_cast<nui::Component*>(c);
    if (nui::Name(comp) == name && fn(c)) return true;
    const int n = nui::ChildCount(comp);
    for (int i = 0; i < n; ++i)
        if (ForEachNamed(nui::Child(comp, i), name, fn, depth + 1)) return true;
    return false;
}

bool IsClickable(uint32_t type) {
    return type == 7 || type == 11 || type == 34 || type == 35 || type == 38 || type == 39 || type == 42;
}
// What a mouse click does: OnLeftUnclicked (vt+0x24C) from the inactive state.
void Press(void* c) {
    if (!Sane(c)) return;
    const uint32_t type = TypeOf(c);
    if (!IsClickable(type)) {
        FVE_LOG("ingame-pad: not a button (%s, type %u)", nui::Name(static_cast<nui::Component*>(c)).c_str(), type);
        return;
    }
    FVE_LOG("ingame-pad: pressing %s", nui::Name(static_cast<nui::Component*>(c)).c_str());
    *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(c) + 0x16C) = 0;
    VSlot<void(TC*)(void*)>(c, 0x24C)(c);
}

void* UiManager() {   // NUISystem::CManager instance
    void* m = *reinterpret_cast<void**>(0x013B8710);
    return Sane(m) ? m : nullptr;
}
void SendUiEvent(int id) {
    if (void* m = UiManager()) VSlot<void(TC*)(void*, int)>(m, 0x00)(m, id);
}
bool ExclusivelyObserved() {
    void* m = UiManager();
    return m && VSlot<bool(TC*)(void*)>(m, 0x20)(m);
}
bool CapturingKey() {
    if (Sane(*reinterpret_cast<void**>(kKeyRedefiner))) return true;
    void* list = *reinterpret_cast<void**>(kRedefinerList);
    return Sane(list) && At<uint8_t>(list, 380) && At<uint8_t>(list, 388);
}

// ---- game objects ----
void* MainPlayer() {
    void* game = *reinterpret_cast<void**>(kMainGame);
    if (!Sane(game)) return nullptr;
    void* players = At<void*>(game, 0x1C);
    if (!Sane(players) || At<uintptr_t>(players, 0x10) <= At<uintptr_t>(players, 0x0C)) return nullptr;
    return reinterpret_cast<void*(TC*)(void*)>(kGetMainPlayer)(players);
}
void* ThingComponent(void* player, int type) {
    if (!Sane(player)) return nullptr;
    void* creature = reinterpret_cast<void*(TC*)(void*)>(kControlledCreature)(player);
    if (!Sane(creature)) return nullptr;
    const uint32_t bits = At<uint32_t>(creature, 0x20 + 4 * (type >> 5));
    if (!(bits & (1u << (type & 31)))) return nullptr;
    void* map = static_cast<uint8_t*>(creature) + 0x44;
    int* it = reinterpret_cast<int*(TC*)(void*, const int*)>(kMapLowerBound)(map, &type);
    int* end = At<int*>(creature, 0x48);
    if (!it || it == end || *it > type) return nullptr;
    return *reinterpret_cast<void**>(it + 1);
}

// ---- the screens ----
// An OK or Yes/No pop-up (type 25) among the UI manager's exclusive observers (+0x0C list).
bool FindPopup(void*& dlg, void*& b0, void*& b1) {
    dlg = b0 = b1 = nullptr;
    void* m = UiManager();
    if (!m) return false;
    uintptr_t head = At<uintptr_t>(m, 0x0C);
    if (!Sane(reinterpret_cast<void*>(head))) return false;
    int guard = 0;
    for (uintptr_t node = *reinterpret_cast<uintptr_t*>(head); Sane(reinterpret_cast<void*>(node)) && node != head && guard < 256;
         node = *reinterpret_cast<uintptr_t*>(node), ++guard) {
        void* obs = *reinterpret_cast<void**>(node + 8);
        if (!Sane(obs)) continue;
        void* c = static_cast<uint8_t*>(obs) - 4;
        if (!Sane(*reinterpret_cast<void**>(c)) || TypeOf(c) != 25) continue;
        if (void* ok = Child(c, "PC_OK_GAME_OKBUTTON")) {
            dlg = c;
            b0 = ok;
            return true;
        }
        void* yes = Child(c, "PC_YESNO_GAME_YESBUTTON");
        void* no = Child(c, "PC_YESNO_GAME_NOBUTTON");
        if (yes && no) {
            dlg = c;
            b0 = yes;
            b1 = no;
            return true;
        }
    }
    return false;
}

// The save / load confirmation's Apply and Cancel (pause menu open: inventory +0x21C == 4).
bool FindSaveLoadConfirm(void* inv, void*& box, void*& apply, void*& cancel) {
    box = apply = cancel = nullptr;
    if (!Sane(inv) || At<uint32_t>(inv, 0x21C) != 4) return false;
    const uintptr_t first = At<uintptr_t>(inv, 0x0C), last = At<uintptr_t>(inv, 0x10);
    if (!first || last <= first || last - first > 0x400) return false;
    for (uintptr_t p = first; p + 4 <= last; p += 4) {
        void* root = *reinterpret_cast<void**>(p);
        if (!Sane(root)) continue;
        // The overwrite / confirm sub-list (a list, type 8; empty slots share the name).
        ForEachNamed(root, "COMPONENT_SAVE", [&](void* c) {
            if (TypeOf(c) != 8 || !(Observes(c, 1) || Observes(c, 2))) return false;
            void* a = Child(c, "PC_OPTIONS_ACCEPT_CHANGES_SAVE_LOAD");
            void* b = Child(c, "PC_OPTIONS_BACK_SAVE_LOAD");
            if (!a || !b) return false;
            box = c, apply = a, cancel = b;
            return true;
        });
        if (box) return true;
        ForEachNamed(root, "PC_UI_MENU_ENTRY_LOAD_CONFIRM", [&](void* c) {
            if (!Observes(c, 2)) return false;
            void* parent = ParentOf(c);
            void* a = Child(parent, "PC_OPTIONS_ACCEPT_CHANGES_SAVE_LOAD");
            void* b = Child(parent, "PC_OPTIONS_BACK_SAVE_LOAD");
            if (!a || !b) return false;
            box = parent, apply = a, cancel = b;
            return true;
        });
        if (box) return true;
    }
    return false;
}

// Quest failed / hero died: Respawn (reload) and Quit.
bool FindQuestFailed(void* qc, void*& respawn, void*& quit) {
    respawn = quit = nullptr;
    if (!Sane(qc) || !At<uint8_t>(qc, 12) || At<uint8_t>(qc, 28) || At<uint8_t>(qc, 192)) return false;
    const uint32_t kind = At<uint32_t>(qc, 32);
    if (kind != 2 && kind != 3) return false;   // quest failure / hero died
    const uintptr_t first = At<uintptr_t>(qc, 0x10), last = At<uintptr_t>(qc, 0x14);
    if (!first || last <= first || last - first > 0x400) return false;
    for (uintptr_t p = first; p + 4 <= last; p += 4) {
        void* c = *reinterpret_cast<void**>(p);
        if (!Sane(c)) continue;
        if (!respawn) respawn = Child(c, "PC_RESPAWN_HELPER");
        if (!quit) quit = Child(c, "PC_QUIT_HELPER");
        if (!respawn) respawn = Child(c, "UI_RESPAWN_HELPER");   // the console screens (ui/quest_screens)
        if (!quit) quit = Child(c, "UI_QUIT_HELPER");
    }
    return respawn != nullptr;
}

// ---- two-button (or single OK) navigation ----
void ShowPair(void* b0, void* b1, int sel) {
    SetState(b0, sel == 0 ? 1 : 0);
    if (b1) SetState(b1, sel == 1 ? 1 : 0);
    if (b1) {   // a single OK button needs no mark
        nui::PadMark(static_cast<nui::Component*>(b0), sel == 0);
        nui::PadMark(static_cast<nui::Component*>(b1), sel == 1);
    }
}
int& EnsureHighlight(void* key, void* b0, void* b1) {
    int& sel = g_pairSel[key];
    if (sel != 0 && sel != 1) sel = 0;
    if (b1 == nullptr) sel = 0;
    const bool h0 = TargetState(b0) == 1, h1 = b1 && TargetState(b1) == 1;
    if (!h0 && !h1) ShowPair(b0, b1, sel);
    else if (b1) nui::PadMark(static_cast<nui::Component*>(sel == 0 ? b0 : b1), true);
    return sel;
}

enum class Pair { Ok, YesNo, ButtonsWithBack, ButtonsNoBack };

bool IsAction(void* proc, int action, const InputEvent* ev) {
    return reinterpret_cast<bool(TC*)(void*, int, const InputEvent*)>(kIsEventGameAction)(proc, action, ev);
}
bool Pressed(const InputEvent* ev) { return reinterpret_cast<bool(__stdcall*)(const InputEvent*)>(kIsPressed)(ev); }
void Performed(void* processed) {
    if (processed) reinterpret_cast<void(TC*)(void*)>(kSetPerformed)(processed);
}

bool HandlePair(void* proc, const InputEvent* ev, void* processed, void* key, void* b0, void* b1, Pair mode) {
    int& sel = EnsureHighlight(key, b0, b1);
    const bool modal = mode == Pair::Ok || mode == Pair::YesNo;
    if (ev->type == 17) {   // left stick
        float xy[2] = {0, 0};
        reinterpret_cast<void(TC*)(const InputEvent*, float*)>(kJoystickPos)(ev, xy);
        if (std::fabs(xy[0]) < 0.35f) {
            g_stickLeft = g_stickRight = false;
        } else if (b1 && (xy[0] < -0.6f || xy[0] > 0.6f)) {
            const bool left = xy[0] < 0;
            if (left ? !g_stickLeft : !g_stickRight) {
                g_stickLeft = left;
                g_stickRight = !left;
                sel = left ? 0 : 1;
                ShowPair(b0, b1, sel);
            }
            Performed(processed);
            return true;
        }
        if (modal) {   // pop-ups take all input
            Performed(processed);
            return true;
        }
        return false;
    }
    const bool select = IsAction(proc, kActSelect, ev) || IsAction(proc, kActSelect2, ev);
    const bool back = mode != Pair::ButtonsNoBack && IsAction(proc, kActBack, ev);
    if (select || back) {
        if (Pressed(ev)) {
            const int chosen = sel;
            ShowPair(b0, b1, -1);
            g_pairSel.erase(key);
            if (mode == Pair::Ok) {
                SendUiEvent(4);
            } else if (mode == Pair::YesNo) {
                SendUiEvent(back || chosen == 1 ? 5 : 4);
            } else {
                Press((back || chosen == 1) && b1 ? b1 : b0);
            }
            FVE_LOG("ingame-pad: %s on %s (button %d)", back ? "back" : "accept",
                    nui::Name(static_cast<nui::Component*>(key)).c_str(), back ? 1 : chosen);
        }
        Performed(processed);
        return true;
    }
    if (Pressed(ev)) {
        if (b1 && (IsAction(proc, kActLeft, ev) || IsAction(proc, kActRight, ev))) {
            sel = IsAction(proc, kActLeft, ev) ? 0 : 1;
            ShowPair(b0, b1, sel);
            Performed(processed);
            return true;
        }
        if (modal && (IsAction(proc, kActUp, ev) || IsAction(proc, kActDown, ev) || IsAction(proc, kActLeft, ev) ||
                      IsAction(proc, kActRight, ev))) {
            Performed(processed);
            return true;
        }
    }
    return false;
}

// ---- shared helpers for the options sub-menus and the hotbar ----
bool Held(const InputEvent* ev) { return reinterpret_cast<bool(__stdcall*)(const InputEvent*)>(kIsHeld)(ev); }
bool Released(const InputEvent* ev) { return reinterpret_cast<bool(__stdcall*)(const InputEvent*)>(kIsReleased)(ev); }
void StickXY(const InputEvent* ev, float xy[2]) {
    xy[0] = xy[1] = 0;
    reinterpret_cast<void(TC*)(const InputEvent*, float*)>(kJoystickPos)(ev, xy);
}
bool WorldBusy() {   // loading, saving or resetting a region
    void* game = *reinterpret_cast<void**>(kMainGame);
    if (!Sane(game)) return true;
    void* world = At<void*>(game, 0x24);
    return !Sane(world) || At<uint32_t>(world, 248) || At<uint32_t>(world, 260);
}
uint32_t DwordCount(const void* obj, uint32_t firstOff, uint32_t lastOff) {
    if (!Sane(obj)) return 0;
    const uintptr_t a = At<uintptr_t>(obj, firstOff), b = At<uintptr_t>(obj, lastOff);
    return a && b > a && b - a < 0x1000 ? (uint32_t)((b - a) / 4) : 0;
}
// The row the list has selected (CList entries +0x164, selection +0x15C).
void* SelectedRow(void* list, int& sel, int& count) {
    sel = -1;
    count = (int)DwordCount(list, 0x164, 0x168);
    if (!count) return nullptr;
    const int s = At<int>(list, 0x15C);
    if (s < 0 || s >= count) return nullptr;
    sel = s;
    void* row = reinterpret_cast<void**>(At<uintptr_t>(list, 0x164))[s];
    return Sane(row) ? row : nullptr;
}
// 15 = slider (continuous), 16 = text slider (a few values), 0 = none.
uint32_t SliderKind(void* c, int depth = 0) {
    if (!Sane(c)) return 0;
    const uint32_t t = TypeOf(c);
    if (t == 15 || t == 16) return t;
    if (depth >= 3) return 0;
    auto* comp = static_cast<nui::Component*>(c);
    for (int i = 0; i < nui::ChildCount(comp); ++i)
        if (const uint32_t k = SliderKind(nui::Child(comp, i), depth + 1)) return k;
    return 0;
}
// Raw pad buttons of the Xbox scheme (CInputEvent data byte 8 on pad button events 19..21).
bool PadButton(const InputEvent* ev, uint8_t button) {
    return ev->device == 1 && (ev->type == 19 || ev->type == 20 || ev->type == 21) && ev->data[8] == button;
}
constexpr uint8_t kPadX = 1, kPadY = 2, kPadWhite = 3, kPadA = 4, kPadB = 5, kPadBlack = 6;
constexpr int kActX = 35, kActY = 36, kActCancel = 76;

// ---- in-game Options sub-menus (Gameplay, Audio, Video, Redefine Keys) ----
// Rows: up/down move (the list's own scrolling), left/right or A step the value. Past the first or
// last row the pad moves to the bottom buttons (Apply / Cancel / Restore Defaults), where left/right
// picks one and A presses it. B cancels the menu from anywhere.
struct BottomButton {
    void* c;
    bool restore, back;
    float x;
};
struct OptionsFocus {
    void* list = nullptr;
    bool bottom = false;
    int index = 0;
};
OptionsFocus g_opt;
int g_optStickX = 0, g_optStickY = 0;
DWORD g_optSliderTick = 0, g_optScrollTick = 0, g_optRowTick = 0;
int g_optLastSel = -1;

bool FindOptionsList(void* inv, void*& list, bool& redefine) {
    list = nullptr;
    redefine = false;
    if (!Sane(inv) || At<uint32_t>(inv, 0x21C) != 4) return false;
    const uintptr_t first = At<uintptr_t>(inv, 0x0C), last = At<uintptr_t>(inv, 0x10);
    if (!first || last <= first || last - first > 0x400) return false;
    static const struct { const char* name; bool redefine; } kLists[] = {
        {"PC_GAMEPLAY_PREFS_LIST", false}, {"PC_AUDIO_PREFS_LIST", false},
        {"PC_VIDEO_PREFS_LIST", false},    {"PC_REDEFINE_KEYS_LIST", true}};
    for (uintptr_t p = first; p + 4 <= last; p += 4) {
        void* root = *reinterpret_cast<void**>(p);
        if (!Sane(root)) continue;
        for (const auto& l : kLists) {
            void* c = Child(root, l.name);
            if (Sane(c) && TargetState(c) == 3) {
                list = c;
                redefine = l.redefine;
                return true;
            }
        }
    }
    return false;
}
// The visible bottom buttons, left to right.
int BottomButtons(void* list, BottomButton out[3]) {
    static const struct { const char* name; bool restore, back; } kButtons[] = {
        {"PC_OPTIONS_ACCEPT_CHANGES", false, false}, {"PC_OPTIONS_BACK", false, true},
        {"PC_OPTIONS_RESTORE_DEFAULTS", true, false}};
    int n = 0;
    for (const auto& d : kButtons) {
        void* b = Child(list, d.name);
        if (!Sane(b)) continue;
        if (At<uint8_t>(b, 0x87) == 0 && At<uint8_t>(b, 0x8B) == 0) continue;   // hidden (Redefine Keys' Restore)
        out[n++] = {b, d.restore, d.back, At<float>(b, 0x54)};
    }
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j)
            if (out[j].x < out[i].x) std::swap(out[i], out[j]);
    return n;
}
void ShowBottom(const BottomButton* b, int n, int active) {
    for (int i = 0; i < n; ++i) {
        SetState(b[i].c, i == active ? 1 : 0);
        nui::PadMark(static_cast<nui::Component*>(b[i].c), i == active);
    }
}
void EnterBottom(void* row, const BottomButton* b, int n) {
    g_opt.bottom = true;
    if (g_opt.index < 0 || g_opt.index >= n) g_opt.index = 0;
    if (row) SetState(row, 4);   // unselected: the row's slider stops listening without reverting
    ShowBottom(b, n, g_opt.index);
}
void LeaveBottom(void* row, const BottomButton* b, int n) {
    g_opt.bottom = false;
    ShowBottom(b, n, -1);
    if (row) SetState(row, 3);
}
bool RedefinerAtEdge(void* list, bool up) {
    void* r = Child(list, "PC_UI_REDEFINER_LIST");
    if (!Sane(r)) return true;
    const uint32_t top = At<uint32_t>(r, 0x15C), visible = At<uint32_t>(r, 0x160);
    const int total = nui::ChildCount(static_cast<nui::Component*>(r));
    return up ? top == 0 : (total == 0 || visible == 0 || top + visible >= (uint32_t)total);
}

bool HandleOptions(void* proc, void* inv, const InputEvent* ev, void* processed) {
    if (ExclusivelyObserved() || CapturingKey()) return false;
    void* list;
    bool redefine;
    if (!FindOptionsList(inv, list, redefine)) {
        g_opt = {};
        return false;
    }
    if (g_opt.list != list) g_opt = {list, false, 0};
    BottomButton btn[3];
    const int nb = BottomButtons(list, btn);
    if (nb <= 0) g_opt.bottom = false;
    else if (g_opt.index < 0 || g_opt.index >= nb) g_opt.index = 0;
    int sel = -1, rows = 0;
    void* row = redefine ? nullptr : SelectedRow(list, sel, rows);
    if (!redefine && sel != g_optLastSel) {
        g_optLastSel = sel;
        g_optRowTick = GetTickCount();
    }
    const DWORD now = GetTickCount();

    auto cancel = [&]() {
        ShowBottom(btn, nb, -1);
        g_opt = {};
        if (redefine) {   // the key list ignores the plain Back event
            for (int i = 0; i < nb; ++i)
                if (btn[i].back) return Press(btn[i].c);
            if (void* b = Child(list, "PC_OPTIONS_BACK")) Press(b);
            return;
        }
        if (row) SetState(row, 3);
        SendUiEvent(5);   // Back: reverts the sliders and closes the sub-menu
    };
    auto press = [&](const BottomButton& b) {
        if (b.restore) {
            SetState(b.c, 1);
            Press(b.c);
            return;
        }
        ShowBottom(btn, nb, -1);
        g_opt = {};
        if (row) SetState(row, 3);   // the row must be selected to receive Apply / Cancel
        Press(b.c);
    };
    auto step = [&](int dir) {   // left / right on the bottom buttons
        g_opt.index = (g_opt.index + dir + nb) % nb;
        ShowBottom(btn, nb, g_opt.index);
    };

    if (g_opt.bottom) {
        ShowBottom(btn, nb, g_opt.index);
        if (ev->type == 17) {
            float xy[2];
            StickXY(ev, xy);
            if (std::fabs(xy[0]) < 0.35f) g_optStickX = 0;
            if (std::fabs(xy[1]) < 0.35f) g_optStickY = 0;
            if (xy[0] < -0.6f || xy[0] > 0.6f) {
                const int d = xy[0] < 0 ? -1 : 1;
                if (g_optStickX != d) step(d);
                g_optStickX = d;
            } else if (xy[1] < -0.6f || xy[1] > 0.6f) {
                const int d = xy[1] < 0 ? 1 : -1;
                if (g_optStickY != d) LeaveBottom(row, btn, nb);
                g_optStickY = d;
            }
            Performed(processed);
            return true;
        }
        const bool select = IsAction(proc, kActSelect, ev) || IsAction(proc, kActSelect2, ev);
        const bool back = IsAction(proc, kActBack, ev);
        const bool left = IsAction(proc, kActLeft, ev), right = IsAction(proc, kActRight, ev);
        const bool up = IsAction(proc, kActUp, ev), down = IsAction(proc, kActDown, ev);
        if (!(select || back || left || right || up || down)) return false;
        if (Pressed(ev)) {
            if (left || right) step(left ? -1 : 1);
            else if (up || down) LeaveBottom(row, btn, nb);
            else if (select) press(btn[g_opt.index]);
            else cancel();
        }
        Performed(processed);
        return true;
    }

    if (ev->type == 17) {   // left stick on the rows
        float xy[2];
        StickXY(ev, xy);
        if (std::fabs(xy[0]) < 0.35f) g_optStickX = 0, g_optSliderTick = 0;
        if (std::fabs(xy[1]) < 0.35f) g_optStickY = 0, g_optScrollTick = 0;
        if (xy[0] < -0.6f || xy[0] > 0.6f) {
            const int d = xy[0] < 0 ? -1 : 1;
            if (!redefine) {
                bool fire = false;
                if (g_optStickX != d) fire = true;
                else if (SliderKind(row) == 15 && now - g_optSliderTick >= 110) fire = true;
                if (fire) {
                    g_optSliderTick = now;
                    SendUiEvent(d < 0 ? 20 : 21);
                }
            }
            g_optStickX = d;
            Performed(processed);
            return true;
        }
        if (xy[1] < -0.6f || xy[1] > 0.6f) {
            const bool up = xy[1] < 0;
            const int d = up ? 1 : -1;
            const bool fresh = g_optStickY != d;
            if (redefine) {
                const bool edge = RedefinerAtEdge(list, up);
                if (nb > 0 && fresh && edge) EnterBottom(nullptr, btn, nb);
                else if (!edge && (fresh || now - g_optScrollTick >= 110)) {
                    g_optScrollTick = now;
                    SendUiEvent(up ? 36 : 37);
                }
                g_optStickY = d;
                Performed(processed);
                return true;
            }
            const bool edge = rows > 0 && ((up && sel == 0) || (!up && sel == rows - 1));
            if (edge && nb > 0) {
                if (fresh || (now - g_optRowTick >= 250 && now - g_optScrollTick >= 250)) EnterBottom(row, btn, nb);
                g_optStickY = d;
                Performed(processed);
                return true;
            }
            g_optStickY = d;
            g_optScrollTick = now;
        }
        return false;
    }

    const bool left = IsAction(proc, kActLeft, ev), right = IsAction(proc, kActRight, ev);
    if (left || right) {   // step the value, never Apply / Back
        if (!redefine) {
            if (Pressed(ev)) {
                g_optSliderTick = now;
                SendUiEvent(left ? 20 : 21);
            } else if (Held(ev) && SliderKind(row) == 15 && now - g_optSliderTick >= 110) {
                g_optSliderTick = now;
                SendUiEvent(left ? 20 : 21);
            }
        }
        Performed(processed);
        return true;
    }
    const bool up = IsAction(proc, kActUp, ev), down = IsAction(proc, kActDown, ev);
    if (up || down) {
        if (redefine) {
            const bool edge = RedefinerAtEdge(list, up);
            if (Pressed(ev) && nb > 0 && edge) EnterBottom(nullptr, btn, nb);
            else if (!edge && (Pressed(ev) || (Held(ev) && now - g_optScrollTick >= 110))) {
                g_optScrollTick = now;
                SendUiEvent(up ? 36 : 37);
            }
            Performed(processed);
            return true;
        }
        if (rows > 0 && nb > 0 && ((up && sel == 0) || (down && sel == rows - 1))) {
            if (Pressed(ev)) EnterBottom(row, btn, nb);
            Performed(processed);
            return true;
        }
        return false;   // the list scrolls between rows itself
    }
    if (IsAction(proc, kActSelect, ev) || IsAction(proc, kActSelect2, ev)) {   // A steps a text slider
        if (Pressed(ev) && !redefine && SliderKind(row) == 16) SendUiEvent(21);
        Performed(processed);
        return true;
    }
    if (IsAction(proc, kActBack, ev)) {
        if (Pressed(ev)) cancel();
        Performed(processed);
        return true;
    }
    return false;
}

void OptionsFrame(void* inv) {
    void* list;
    bool redefine;
    if (!FindOptionsList(inv, list, redefine) || list != g_opt.list || !g_opt.bottom) return;
    BottomButton btn[3];
    const int n = BottomButtons(list, btn);
    if (n > 0) ShowBottom(btn, n, g_opt.index < n ? g_opt.index : 0);
}

// ---- hotbar / spell bar assignment ----
// In the Items, Expressions or Magic list, X on an entry picks it up; left/right then walks the
// hotbar slots (and the spell slots for a spell; up/down or a shoulder button switches bar),
// A assigns, X/Y clears the slot, B puts it back.
constexpr uint32_t kPrevSelected = 0x013B8A98;   // CList::GPreviousSelected (std::list of lists)
constexpr uint32_t kAssignThingPC = 0x00584B86, kUnassignThingPC = 0x00584F15;
constexpr uint32_t kAbilityDef = 0x005EDFD9, kAssignAbilityPC = 0x005F0DC5, kUnassignAbilityPC = 0x005F1320,
                   kResetAssignedPC = 0x005F6A6F;
constexpr int kTciAbilities = 111;
constexpr int kMaxSlots = 32;

struct Slot {
    void* c;
    uint32_t index;
};
struct HotbarAssign {
    bool active = false;
    void* inv = nullptr;
    void* abilities = nullptr;
    void* list = nullptr;
    bool spell = false;
    int32_t payload = 0;     // thing def index (item / expression) or hero ability (spell)
    bool inSpellBar = false;
    int hotbarIdx = 0, spellIdx = 0;
    void* hovered = nullptr;
    float zoom[2] = {1, 1};
    int8_t layer = 0;
    int stickX = 0, stickY = 0;
    DWORD stickTick = 0;
};
HotbarAssign g_hb;
bool g_swallowSelect = false, g_swallowBack = false;

void* FocusedList() {   // the list the player is in (front of CList::GPreviousSelected)
    const uintptr_t head = *reinterpret_cast<uintptr_t*>(kPrevSelected);
    if (!Sane(reinterpret_cast<void*>(head))) return nullptr;
    const uintptr_t first = *reinterpret_cast<uintptr_t*>(head);
    if (!Sane(reinterpret_cast<void*>(first)) || first == head) return nullptr;
    void* list = *reinterpret_cast<void**>(first + 8);
    if (!Sane(list) || !Sane(*reinterpret_cast<void**>(list))) return nullptr;
    return TypeOf(list) == 8 && Observes(list, 1) ? list : nullptr;
}
// What the entry's drag icon would drop: its on-drop action 253 (thing) or 246 (ability) parameter.
bool DragPayload(void* icon, bool& spell, int32_t& payload) {
    spell = false;
    payload = 0;
    void* actions = Sane(icon) ? At<void*>(icon, 0x1A0) : nullptr;
    if (!Sane(actions)) return false;
    const uintptr_t head = *reinterpret_cast<uintptr_t*>(actions);
    if (!Sane(reinterpret_cast<void*>(head))) return false;
    int guard = 0;
    for (uintptr_t node = *reinterpret_cast<uintptr_t*>(head); Sane(reinterpret_cast<void*>(node)) && node != head && guard < 32;
         node = *reinterpret_cast<uintptr_t*>(node), ++guard) {
        void* action = *reinterpret_cast<void**>(node + 8);
        if (!Sane(action)) continue;
        const uint32_t type = At<uint32_t>(action, 0);
        if (type != 253 && type != 246) continue;
        const uintptr_t ph = At<uintptr_t>(action, 4);
        if (!Sane(reinterpret_cast<void*>(ph))) continue;
        const uintptr_t pn = *reinterpret_cast<uintptr_t*>(ph);
        if (!Sane(reinterpret_cast<void*>(pn)) || pn == ph) continue;
        void* param = *reinterpret_cast<void**>(pn + 8);
        if (!Sane(param)) continue;
        if (const int32_t v = At<int32_t>(param, 8)) {
            spell = type == 246;
            payload = v;
            return true;
        }
    }
    return false;
}
// The open screen's slot container: walk up from the focused list.
void* SlotRoot(void* inv, void* list, bool spell) {
    const char* want = spell ? "PC_SPELL_CONTAINMENT_1" : "PC_EXPRESSION_ITEM_CONTAINMENT_1";
    int depth = 0;
    for (void* c = list; Sane(c) && depth < 16; c = ParentOf(c), ++depth)
        if (Sane(Child(c, want))) return c;
    const uintptr_t first = Sane(inv) ? At<uintptr_t>(inv, 0x0C) : 0, last = Sane(inv) ? At<uintptr_t>(inv, 0x10) : 0;
    if (!first || last <= first || last - first > 0x400) return nullptr;
    if (spell)
        for (uintptr_t p = first; p + 4 <= last; p += 4)
            if (void* m = Child(*reinterpret_cast<void**>(p), "MAGIC_LIST")) return m;
    for (uintptr_t p = first; p + 4 <= last; p += 4) {
        void* root = *reinterpret_cast<void**>(p);
        if (Sane(Child(root, "PC_EXPRESSION_ITEM_CONTAINMENT_1")) || Sane(Child(root, "PC_SPELL_CONTAINMENT_1"))) return root;
    }
    return nullptr;
}
int NamedSlots(void* root, uint32_t max, const char* prefix, Slot out[kMaxSlots]) {
    int n = 0;
    if (!Sane(root)) return 0;
    if (max > kMaxSlots) max = kMaxSlots;
    for (uint32_t i = 0; i < max; ++i) {
        char name[64];
        snprintf(name, sizeof(name), "%s%u", prefix, i + 1);
        if (void* s = Child(root, name)) out[n++] = {s, i};
    }
    return n;
}
void CollectSlots(Slot hot[kMaxSlots], int& nh, Slot spl[kMaxSlots], int& ns) {
    nh = ns = 0;
    void* root = SlotRoot(g_hb.inv, g_hb.list, g_hb.spell);
    if (!root) return;
    nh = NamedSlots(root, DwordCount(g_hb.inv, 0x148, 0x14C), "PC_EXPRESSION_ITEM_CONTAINMENT_", hot);
    if (g_hb.spell && Sane(g_hb.abilities))
        ns = NamedSlots(root, DwordCount(g_hb.abilities, 0x17C, 0x180), "PC_SPELL_CONTAINMENT_", spl);
}
void Hover(void* slot, bool on) {
    if (Sane(slot) && Sane(*reinterpret_cast<void**>(slot))) VSlot<void(TC*)(void*)>(slot, on ? 0x23C : 0x240)(slot);
}
void SetZoom(void* c, const float z[2]) { VSlot<void(TC*)(void*, const float*)>(c, 0x2C)(c, z); }
void Unfocus() {
    void* s = g_hb.hovered;
    g_hb.hovered = nullptr;
    if (!Sane(s) || !Sane(*reinterpret_cast<void**>(s))) return;
    Hover(s, false);
    SetZoom(s, g_hb.zoom);
    *(static_cast<int8_t*>(s) + 0x12F) = g_hb.layer;
}
void Focus(void* s) {   // hovered look, slightly enlarged and drawn on top
    if (!Sane(s) || !Sane(*reinterpret_cast<void**>(s)) || g_hb.hovered == s) return;
    Unfocus();
    g_hb.zoom[0] = At<float>(s, 0x5C);
    g_hb.zoom[1] = At<float>(s, 0x60);
    g_hb.layer = At<int8_t>(s, 0x12F);
    g_hb.hovered = s;
    Hover(s, true);
    const float z[2] = {g_hb.zoom[0] * 1.18f, g_hb.zoom[1] * 1.18f};
    SetZoom(s, z);
    *(static_cast<int8_t*>(s) + 0x12F) = (int8_t)(g_hb.layer - 1);
}
void ExitAssign(bool restore) {
    if (!g_hb.active) return;
    if (restore) Unfocus();
    g_hb = {};
}
bool AssignValid(void* inv) {
    if (!g_hb.active) return false;
    if (WorldBusy() || !Sane(inv) || inv != g_hb.inv) {
        ExitAssign(false);
        return false;
    }
    const uint32_t open = At<uint32_t>(inv, 0x21C);
    if (open != 1 && open != 3) {
        ExitAssign(false);
        return false;
    }
    if (!GamepadConnected() || ExclusivelyObserved() || FocusedList() != g_hb.list) {
        ExitAssign(true);
        return false;
    }
    return true;
}
void AssignTo(const Slot& s) {
    void* inv = g_hb.inv;
    void* abilities = g_hb.abilities;
    const bool spell = g_hb.spell, spellBar = g_hb.inSpellBar;
    const int32_t payload = g_hb.payload;
    ExitAssign(true);   // restore the slot's look before its icon is replaced
    if (!spellBar) {
        int32_t def = payload;
        if (spell) {   // a spell on the item hotbar goes in as its dummy object
            def = 0;
            if (payload > 0 && Sane(abilities)) {
                void* ref = nullptr;
                reinterpret_cast<void**(TC*)(void*, void**, int)>(kAbilityDef)(abilities, &ref, payload);
                if (Sane(ref)) {
                    def = At<int32_t>(ref, 0x98);
                    int* rc = reinterpret_cast<int*>(static_cast<uint8_t*>(ref) + 4);
                    if (--*rc == 0) VSlot<void(TC*)(void*)>(ref, 0x04)(ref);
                }
            }
        }
        if (def > 0 && Sane(inv))
            reinterpret_cast<void(TC*)(void*, int32_t, uint32_t, void*)>(kAssignThingPC)(inv, def, s.index, s.c);
    } else if (spell && Sane(abilities)) {
        reinterpret_cast<void(TC*)(void*, int32_t, uint32_t, void*)>(kAssignAbilityPC)(abilities, payload, s.index, s.c);
        reinterpret_cast<void(TC*)(void*)>(kResetAssignedPC)(abilities);
    }
    FVE_LOG("ingame-pad: assigned %s %d to %s slot %u", spell ? "spell" : "item", payload, spellBar ? "spell" : "hotbar", s.index + 1);
}
void ClearSlot(const Slot& s) {
    Unfocus();
    if (!g_hb.inSpellBar) {
        const uint32_t n = DwordCount(g_hb.inv, 0x148, 0x14C);
        if (s.index < n && reinterpret_cast<int32_t*>(At<uintptr_t>(g_hb.inv, 0x148))[s.index])
            reinterpret_cast<void(TC*)(void*, uint32_t, void*)>(kUnassignThingPC)(g_hb.inv, s.index, s.c);
    } else if (g_hb.spell && Sane(g_hb.abilities)) {
        const uint32_t n = DwordCount(g_hb.abilities, 0x17C, 0x180);
        if (s.index < n && reinterpret_cast<int32_t*>(At<uintptr_t>(g_hb.abilities, 0x17C))[s.index]) {
            reinterpret_cast<void(TC*)(void*, uint32_t, void*)>(kUnassignAbilityPC)(g_hb.abilities, s.index, s.c);
            reinterpret_cast<void(TC*)(void*)>(kResetAssignedPC)(g_hb.abilities);
        }
    }
    Focus(s.c);
}

bool HandleHotbar(void* proc, void* player, void* inv, const InputEvent* ev, void* processed) {
    const bool select = IsAction(proc, kActSelect, ev) || IsAction(proc, kActSelect2, ev) || PadButton(ev, kPadA);
    const bool back = IsAction(proc, kActBack, ev) || IsAction(proc, kActCancel, ev) || PadButton(ev, kPadB);
    const bool btnX = IsAction(proc, kActX, ev) || PadButton(ev, kPadX);
    const bool btnY = IsAction(proc, kActY, ev) || PadButton(ev, kPadY);

    // The rest of an A / B press that ended assignment must not reach the list.
    if (!g_hb.active) {
        for (auto [flag, hit] : {std::pair<bool*, bool>{&g_swallowSelect, select}, {&g_swallowBack, back}}) {
            if (!*flag || !hit) continue;
            if (Pressed(ev)) {
                *flag = false;
            } else {
                if (Released(ev)) *flag = false;
                Performed(processed);
                return true;
            }
        }
    }
    if (ExclusivelyObserved() || !Sane(inv)) {
        if (g_hb.active) AssignValid(inv);
        g_swallowSelect = g_swallowBack = false;
        return false;
    }
    const uint32_t open = At<uint32_t>(inv, 0x21C);
    if (open != 1 && open != 3) {   // inventory / magic screens
        if (g_hb.active) AssignValid(inv);
        g_swallowSelect = g_swallowBack = false;
        return false;
    }

    if (!g_hb.active) {   // X on an entry starts assigning it
        if (!btnX || !Pressed(ev)) return false;
        void* list = FocusedList();
        int sel, rows;
        void* row = list ? SelectedRow(list, sel, rows) : nullptr;
        if (!row) return false;
        void* icon = Child(row, "PC_EXPRESSION_ITEM_ASSIGNMENT_ICON");
        if (!icon) icon = Child(row, "PC_SPELL_ASSIGNMENT_ICON");
        bool spell;
        int32_t payload;
        if (!DragPayload(icon, spell, payload)) return false;
        void* abilities = ThingComponent(player, kTciAbilities);
        if (spell && !Sane(abilities)) return false;
        g_hb = {};
        g_hb.inv = inv;
        g_hb.abilities = abilities;
        g_hb.list = list;
        g_hb.spell = spell;
        g_hb.payload = payload;
        Slot hot[kMaxSlots], spl[kMaxSlots];
        int nh, ns;
        CollectSlots(hot, nh, spl, ns);
        if (nh <= 0 && (!spell || ns <= 0)) {
            g_hb = {};
            return false;
        }
        g_hb.active = true;
        g_hb.inSpellBar = (spell && ns > 0) || nh <= 0;
        Focus(g_hb.inSpellBar ? spl[0].c : hot[0].c);
        FVE_LOG("ingame-pad: assigning %s %d - choose a slot", spell ? "spell" : "item", payload);
        Performed(processed);
        return true;
    }

    if (!AssignValid(inv)) return false;
    Slot hot[kMaxSlots], spl[kMaxSlots];
    int nh, ns;
    CollectSlots(hot, nh, spl, ns);
    if ((g_hb.inSpellBar && (!g_hb.spell || ns <= 0)) || (!g_hb.inSpellBar && nh <= 0)) {
        ExitAssign(true);
        return false;
    }
    if (nh > 0) g_hb.hotbarIdx = std::max(0, std::min(g_hb.hotbarIdx, nh - 1));
    if (ns > 0) g_hb.spellIdx = std::max(0, std::min(g_hb.spellIdx, ns - 1));
    auto current = [&]() -> const Slot& { return g_hb.inSpellBar ? spl[g_hb.spellIdx] : hot[g_hb.hotbarIdx]; };
    auto stepSlot = [&](int d) {
        if (g_hb.spell && nh > 0 && ns > 0) {   // one row: hotbar slots then spell slots
            const int total = nh + ns;
            int i = g_hb.inSpellBar ? nh + g_hb.spellIdx : g_hb.hotbarIdx;
            i = (i + d + total) % total;
            g_hb.inSpellBar = i >= nh;
            if (g_hb.inSpellBar) g_hb.spellIdx = i - nh;
            else g_hb.hotbarIdx = i;
        } else if (g_hb.inSpellBar) {
            g_hb.spellIdx = (g_hb.spellIdx + d + ns) % ns;
        } else {
            g_hb.hotbarIdx = (g_hb.hotbarIdx + d + nh) % nh;
        }
        Focus(current().c);
    };
    auto switchBar = [&]() {
        if (!g_hb.spell || nh <= 0 || ns <= 0) return;
        g_hb.inSpellBar = !g_hb.inSpellBar;
        Focus(current().c);
    };

    if (ev->type == 17) {
        float xy[2];
        StickXY(ev, xy);
        if (std::fabs(xy[0]) < 0.35f) g_hb.stickX = 0, g_hb.stickTick = 0;
        if (std::fabs(xy[1]) < 0.35f) g_hb.stickY = 0;
        const DWORD now = GetTickCount();
        if (xy[0] < -0.6f || xy[0] > 0.6f) {
            const int d = xy[0] < 0 ? -1 : 1;
            if (g_hb.stickX != d || now - g_hb.stickTick >= 180) {
                g_hb.stickX = d;
                g_hb.stickTick = now;
                stepSlot(d);
            }
        } else if (xy[1] < -0.6f || xy[1] > 0.6f) {
            const int d = xy[1] < 0 ? 1 : -1;
            if (g_hb.stickY != d) {
                g_hb.stickY = d;
                switchBar();
            }
        }
        Performed(processed);
        return true;
    }
    if (IsAction(proc, kActLeft, ev) || IsAction(proc, kActRight, ev)) {
        if (Pressed(ev)) stepSlot(IsAction(proc, kActLeft, ev) ? -1 : 1);
        Performed(processed);
        return true;
    }
    if (IsAction(proc, kActUp, ev) || IsAction(proc, kActDown, ev) || PadButton(ev, kPadBlack) || PadButton(ev, kPadWhite)) {
        if (Pressed(ev)) switchBar();
        Performed(processed);
        return true;
    }
    if (select) {
        if (Pressed(ev)) {
            g_swallowSelect = true;
            AssignTo(current());
        }
        Performed(processed);
        return true;
    }
    if (btnX || btnY) {
        if (Pressed(ev)) ClearSlot(current());
        Performed(processed);
        return true;
    }
    if (back) {
        if (Pressed(ev)) {
            g_swallowBack = true;
            ExitAssign(true);
        }
        Performed(processed);
        return true;
    }
    return false;
}

// CTCInventory::IsSaveMenuReceivingInput (0x0058376C) asks whether a "COMPONENT_SAVE" component
// is listening for up/down. The empty save-slot entries share that name, so with one selected the
// game thought the overwrite/confirm sub-list was open and stopped the pad moving through the
// slots. Only the sub-list itself (a list, type 8) counts here.
constexpr uint32_t kIsSaveMenuReceivingInput = 0x0058376C;
TC bool SaveMenuReceivingInput(void* inv) {
    if (!Sane(inv)) return false;
    const uintptr_t first = At<uintptr_t>(inv, 0x0C), last = At<uintptr_t>(inv, 0x10);
    if (!first || last <= first || last - first > 0x400) return false;
    for (uintptr_t p = first; p + 4 <= last; p += 4) {
        void* root = *reinterpret_cast<void**>(p);
        if (Sane(root) && ForEachNamed(root, "COMPONENT_SAVE", [](void* c) {
                return TypeOf(c) == 8 && (Observes(c, 1) || Observes(c, 2));
            }))
            return true;
    }
    return false;
}
std::unique_ptr<CallSitePatch> g_saveMenuSites[2];

// ---- console hero menus (inventory) from the controller ----
// The console's Back opened its hero menus with OPEN_INVENTORY; the PC player input dropped that.
// The PC still has the console's own path: the pause menu's Back posts game event 0x1A with the
// player's number and the value 4 (CTCInGameMenu input, 0x69071F). Back during play does the same.
constexpr uint32_t kAddGameEvent = 0x0041649C;   // CMainGameComponent::AddGameEvent(event*)
constexpr uint32_t kEventAppend = 0x009F1760;    // event: append payload bytes (size, data*)
constexpr uint8_t kPadBack = 12;
// Posts game event `type` for the main player, with one int of payload when value is given.
bool PostPlayerEvent(uint32_t type, const int* value) {
    void* game = *reinterpret_cast<void**>(kMainGame);
    void* player = MainPlayer();
    void* creature = player ? reinterpret_cast<void*(TC*)(void*)>(kControlledCreature)(player) : nullptr;
    if (!Sane(game) || !Sane(creature)) return false;
    alignas(4) uint8_t ev[0x40] = {};
    *reinterpret_cast<uint32_t*>(ev) = type;
    ev[4] = At<uint8_t>(creature, 0x90);
    ev[0x25] = 0;   // payload length
    ev[0x26] = 1;
    ev[0x27] = 0;
    if (value) reinterpret_cast<void(TC*)(void*, int, const void*)>(kEventAppend)(ev, 4, value);
    reinterpret_cast<void(TC*)(void*, void*)>(kAddGameEvent)(game, ev);
    return true;
}
void OpenHeroMenus() {
    const int value = 4;
    if (PostPlayerEvent(0x1A, &value)) FVE_LOG("ingame-pad: hero menus opened with Back");
}
constexpr int kActOpenInventory = 2, kActOpenMenu = 3;
// A B press in the hero menus, checked a couple of frames later: if the menu's Back left the
// player in the same list, they were on the first page and the menus close.
struct BackCheck { void* proc; void* list; int frames; };
BackCheck g_backCheck{};
// How the inventory input closes the menus before Start opens the pause menu (0x68A4FD):
// this->vtable[0x24]() -> object, object->vtable[0x80]().
void CloseHeroMenus(void* proc) {
    void* o = VSlot<void*(TC*)(void*)>(proc, 0x24)(proc);
    if (Sane(o)) {
        VSlot<void(TC*)(void*)>(o, 0x80)(o);
        FVE_LOG("ingame-pad: hero menus closed with B");
    }
}

// ---- input hooks ----
TC void InventoryInput(void* self, const InputEvent* ev, void* processed) {
    if (g_hb.active && !GamepadConnected()) AssignValid(ThingComponent(At<void*>(self, 0x18), kTciInventory));
    if (ev && ev->device == 1 && GamepadConnected()) {
        void *dlg, *b0, *b1;
        if (FindPopup(dlg, b0, b1) && HandlePair(self, ev, processed, dlg, b0, b1, b1 ? Pair::YesNo : Pair::Ok)) return;
        void* inv = ThingComponent(At<void*>(self, 0x18), kTciInventory);
        void *box, *apply, *cancel;
        if (FindSaveLoadConfirm(inv, box, apply, cancel) &&
            HandlePair(self, ev, processed, box, apply, cancel, Pair::ButtonsWithBack))
            return;
        if (HandleOptions(self, inv, ev, processed)) return;
        if (HandleHotbar(self, At<void*>(self, 0x18), inv, ev, processed)) return;
        // A console screen that takes all input itself (an exclusive observer: the magic and item
        // slot assignment after Assign) gets the events the game's own processor would send it.
        if (ExclusivelyObserved() && !CapturingKey() && !(inv && At<uint32_t>(inv, 0x21C) == 4)) {
            const bool a = IsAction(self, kActSelect, ev) || IsAction(self, kActSelect2, ev) || PadButton(ev, kPadA);
            const bool b = IsAction(self, kActBack, ev) || PadButton(ev, kPadB);
            const bool x = IsAction(self, kActX, ev) || PadButton(ev, kPadX);
            const bool y = IsAction(self, kActY, ev) || PadButton(ev, kPadY);
            if (a || b || x || y) {
                // The slot-assignment screen (0x544D20) takes 18 = assign here, 19 = unassign,
                // 2 / 5 = leave; the d-pad already reaches it as 14..17 through the game's own
                // processor. X has no job there.
                if (Pressed(ev) && !x) {
                    const int e = a ? 18 : b ? 5 : 19;
                    SendUiEvent(e);
                }
                Performed(processed);
                return;
            }
        }
        // Pause menu root list: A selects, B goes back (as the Xbox menu); right never applies.
        if (inv && At<uint32_t>(inv, 0x21C) == 4 && !ExclusivelyObserved() && !CapturingKey()) {
            if (IsAction(self, kActRight, ev)) {
                Performed(processed);
                return;
            }
            const bool select = IsAction(self, kActSelect, ev) || IsAction(self, kActSelect2, ev);
            const bool back = IsAction(self, kActBack, ev);
            if (select || back) {
                if (Pressed(ev)) SendUiEvent(back ? 5 : 4);
                Performed(processed);
                return;
            }
        }
        // The hero menus (inventory, magic, quests ...), whose input this is outside the Options:
        // the PC handles A only as a mouse-style select and has no B (it backs out with Esc,
        // action 76, which sends the menu Back). A opens the highlighted entry as d-pad right
        // does; B goes back a page, and on the first page closes the menus as Back does.
        if (!(inv && At<uint32_t>(inv, 0x21C) == 4) && !ExclusivelyObserved() && !CapturingKey()) {
            // Start and Select only open menus from play, not from inside the hero menus.
            if (IsAction(self, kActOpenInventory, ev) || IsAction(self, kActOpenMenu, ev)) {
                Performed(processed);
                return;
            }
            if (IsAction(self, kActBack, ev) || PadButton(ev, kPadB)) {
                if (Pressed(ev)) {   // back a page; if that changed nothing, this was the first page
                    g_backCheck = {self, FocusedList(), 0};
                    SendUiEvent(5);
                }
                Performed(processed);
                return;
            }
            // Action lists (Assign / Unassign for magic, Use / Equip for items and clothing) take
            // the console accept (4) for A and its X / Y events (23 / 22); the other lists open the
            // highlighted entry with "right" (3).
            void* focused = FocusedList();
            const std::string focusName = Sane(focused) ? nui::Name(static_cast<nui::Component*>(focused)) : std::string("(none)");
            const bool actions = focusName.find("_ACTIONS") != std::string::npos;
            if (IsAction(self, kActSelect, ev) || IsAction(self, kActSelect2, ev) || PadButton(ev, kPadA)) {
                if (Pressed(ev)) {
                    SendUiEvent(actions ? 4 : 3);
                }
                Performed(processed);
                return;
            }
            if (actions && (IsAction(self, kActY, ev) || PadButton(ev, kPadY) || IsAction(self, kActX, ev) || PadButton(ev, kPadX))) {
                const bool y = IsAction(self, kActY, ev) || PadButton(ev, kPadY);
                if (Pressed(ev)) {
                    SendUiEvent(y ? 22 : 23);
                }
                Performed(processed);
                return;
            }
        }
    }
    reinterpret_cast<void(TC*)(void*, const InputEvent*, void*)>(kInventoryInput)(self, ev, processed);
}

// Console shop screens (trading, barber, tattooist, title shop) take their input through the PC
// trade screen's input (CInputProcessInventoryTradeScreen::ProcessInput 0x68B7C0, vtable slot
// 0x1237810), which has no A / B for the console lists. With the console trade screen up:
// pop-ups take A / B as everywhere; A selects (UI event 4, the console lists' accept), B goes
// back a page (5) and on the first page closes the shop.
extern "C" unsigned char fve_trade_console;
constexpr uint32_t kTradeInputSlot = 0x01237810, kTradeInput = 0x0068B7C0;
std::unique_ptr<VtableSlotPatch> g_tradePatch;
TC void TradeInput(void* self, const InputEvent* ev, void* processed) {
    if (ev && ev->device == 1 && GamepadConnected() && fve_trade_console) {
        void *dlg, *b0, *b1;
        if (FindPopup(dlg, b0, b1) && HandlePair(self, ev, processed, dlg, b0, b1, b1 ? Pair::YesNo : Pair::Ok)) return;
        if (!ExclusivelyObserved() && !CapturingKey()) {
            if (IsAction(self, kActOpenInventory, ev) || IsAction(self, kActOpenMenu, ev)) {
                Performed(processed);
                return;
            }
            if (IsAction(self, kActBack, ev) || PadButton(ev, kPadB)) {
                if (Pressed(ev)) {
                    g_backCheck = {self, FocusedList(), 0};
                    SendUiEvent(5);
                }
                Performed(processed);
                return;
            }
            if (IsAction(self, kActSelect, ev) || IsAction(self, kActSelect2, ev) || PadButton(ev, kPadA)) {
                if (Pressed(ev)) {
                    SendUiEvent(4);
                }
                Performed(processed);
                return;
            }
        }
    }
    reinterpret_cast<void(TC*)(void*, const InputEvent*, void*)>(kTradeInput)(self, ev, processed);
}

// Play (CInputProcessControlCreature::ProcessInput 0x688360): Back opens the console hero menus.
// Its Start check (action 3) needs creature flag +0x38 bit 6 before posting the pause menu; the
// hero menus need the same.
constexpr uint32_t kControlCreatureSlot = 0x012375C4, kControlCreatureInput = 0x00688360;
std::unique_ptr<VtableSlotPatch> g_playPatch;
TC void PlayInput(void* self, const InputEvent* ev, void* processed) {
    if (ev && ev->device == 1 && GamepadConnected() && IsAction(self, kActOpenInventory, ev)) {
        // Only from play: inside a menu Select does nothing.
        void* creature = reinterpret_cast<void*(TC*)(void*)>(kControlledCreature)(At<void*>(self, 0x18));
        if (Pressed(ev) && GamepadPlayerHasControl() && Sane(creature) && (At<uint8_t>(creature, 0x38) & 0x40))
            OpenHeroMenus();
        Performed(processed);
        return;
    }
    reinterpret_cast<void(TC*)(void*, const InputEvent*, void*)>(kControlCreatureInput)(self, ev, processed);
}

// The pause menu's input (CInputProcessInGameMenu) turns Select into "close and open the hero
// menus" (0x6906DF); with the controller, Select does nothing there.
std::unique_ptr<CallSitePatch> g_pauseSelect;
TC bool PauseSelectAction(void* proc, int action, const InputEvent* ev) {
    if (ev && ev->device == 1 && GamepadConnected()) return false;
    return IsAction(proc, action, ev);
}

// The pause menu's input (CInputProcessInGameMenu::ProcessInput 0x690480).
// The pause list ignores a move until its own clock (+0x30) is a set time (+0x1EC) past its last
// move (+0x160, CList message handler 0x53673B). On the first open the list's clock does not run
// after the first move, so every later move was ignored until the menu was opened again. A pad
// press is one press, so the wait is met here.
constexpr uint32_t kPauseInputSlot = 0x01237CD0, kPauseInput = 0x00690480;
std::unique_ptr<VtableSlotPatch> g_pausePatch;
TC void PauseInput(void* self, const InputEvent* ev, void* processed) {
    if (ev && ev->device == 1 && Pressed(ev)) {
        void* fl = FocusedList();
        if (Sane(fl) && nui::Name(static_cast<nui::Component*>(fl)) == "UI_LIST_PAUSE_MENU") {
            auto* L = static_cast<uint8_t*>(fl);
            float& last = *reinterpret_cast<float*>(L + 0x160);
            const float now = *reinterpret_cast<float*>(L + 0x30), wait = *reinterpret_cast<float*>(L + 0x1EC);
            if (now - last < wait) last = now - wait - 1.0f;   // the clock is a large float (0.03 s steps)
        }
    }
    reinterpret_cast<void(TC*)(void*, const InputEvent*, void*)>(kPauseInput)(self, ev, processed);
}

// The console quest start / quest completed screens (ui/quest_screens): A or B continues
// (CTCQuestCompletionUI::Deactivate, 0x5E3DF0, what the PC input does for these two screens),
// the d-pad and right stick scroll the description (UI events 6 / 7, as the PC's scroll keys).
bool ConsoleQuestScreen(void* qc) {
    return QuestScreensConsole() && Sane(qc) && At<uint8_t>(qc, 12) && !At<uint8_t>(qc, 28) && At<uint32_t>(qc, 32) <= 1;
}
constexpr uint8_t kPadDpadUp = 13, kPadDpadDown = 14;
DWORD g_questScrollTick = 0;
// The same right-stick scroll serves the console Experience Spending screen's description
// (ui/exp_screen), whose helper shows the right stick.
void QuestScrollFrame(void* player) {
    void* qc = ThingComponent(player, kTciQuestCompletion);
    if (!ConsoleQuestScreen(qc) && !ExperienceScreenConsole()) return;
    float rs[2];
    GamepadRightStick(rs);
    if (rs[1] > -0.5f && rs[1] < 0.5f) { g_questScrollTick = 0; return; }
    const DWORD now = GetTickCount();
    if (g_questScrollTick && now - g_questScrollTick < 110) return;
    g_questScrollTick = now;
    SendUiEvent(rs[1] < 0 ? 6 : 7);
}

TC void QuestInput(void* self, const InputEvent* ev, void* processed) {
    if (ev && ev->device == 1 && GamepadConnected()) {
        void* qc = ThingComponent(At<void*>(self, 0x18), kTciQuestCompletion);
        if (ConsoleQuestScreen(qc)) {
            const bool ab = PadButton(ev, kPadA) || PadButton(ev, kPadB) || IsAction(self, kActSelect, ev) ||
                            IsAction(self, kActBack, ev);
            const bool up = PadButton(ev, kPadDpadUp), down = PadButton(ev, kPadDpadDown);
            if (ab || up || down) {
                if (Pressed(ev)) {
                    if (ab) reinterpret_cast<void(TC*)(void*)>(0x005E3DF0)(qc);
                    else SendUiEvent(up ? 6 : 7);
                }
                Performed(processed);
                return;
            }
        }
        void *respawn, *quit;
        if (FindQuestFailed(qc, respawn, quit) && HandlePair(self, ev, processed, qc, respawn, quit, Pair::ButtonsNoBack))
            return;
    }
    reinterpret_cast<void(TC*)(void*, const InputEvent*, void*)>(kQuestInput)(self, ev, processed);
}

// Boasting (quest card wagers): the d-pad drives the boast list like the arrow keys.
constexpr uint32_t kBoastInputSlot = 0x01237DC0, kBoastInput = 0x00690E70;
std::unique_ptr<VtableSlotPatch> g_boastPatch;
TC void BoastInput(void* self, const InputEvent* ev, void* processed) {
    if (ev && ev->device == 1 && ev->type == 19 && GamepadConnected()) {
        const uint8_t b = ev->data[8];   // pad d-pad 13..16 -> UI up, down, left, right
        if (b >= 13 && b <= 16) {
            SendUiEvent(b - 13);
            Performed(processed);
            return;
        }
    }
    reinterpret_cast<void(TC*)(void*, const InputEvent*, void*)>(kBoastInput)(self, ev, processed);
}

}  // namespace

// ---- console trade screen ----
// Trading is player mode 12. Its start (0x635190) opens the trade component (thing component
// 23, CTCInventoryTrade) with the PC open, vtable +0x158 (0x5AE86B); its end (0x635230) closes it
// with +0x15C. The class still has the console's OpenInventory / CloseInventory at +0x78 / +0x7C
// (0x5A94BD / 0x59F304), which build the console trade screen. With a controller in use those are
// called instead; the screen is closed the way it was opened.
extern "C" { unsigned char fve_pad_in_use = 0, fve_trade_console = 0; }
extern "C" void fve_trade_open_thunk();
extern "C" void fve_trade_close_thunk();
__asm__(".globl _fve_trade_open_thunk\n_fve_trade_open_thunk:\n"
        "  movb _fve_pad_in_use, %al\n  movb %al, _fve_trade_console\n"
        "  testb %al, %al\n  je 1f\n  jmp *0x78(%edx)\n"
        "1:\n  jmp *0x158(%edx)\n"
        ".globl _fve_trade_close_thunk\n_fve_trade_close_thunk:\n"
        "  cmpb $0, _fve_trade_console\n  je 1f\n  movb $0, _fve_trade_console\n  jmp *0x7C(%edx)\n"
        "1:\n  jmp *0x15C(%edx)\n");
// The UI action that builds a component (0x41E641) registers it with the screen below the
// current one (vtable +0x1F0) while an in-game GUI is up. The console trade screen leaves no such
// screen when a sell / buy confirmation is built, and the game read a null pointer there (crash
// at 0x423467 selling a weapon). Both sites of that call now skip it when there is no screen.
extern "C" { unsigned g_fveNoScreenSkips = 0; }
// The screen is the second entry of a std::list; with only one entry the code reads the list
// head's unused data slot (garbage). Only a readable object with a Fable.exe vtable is used.
extern "C" int __cdecl fve_gui_screen_ok(void* c) {
    if (!c || IsBadReadPtr(c, 4)) return 0;
    const uint32_t vt = *static_cast<uint32_t*>(c);
    return vt >= 0x00401000 && vt < 0x0146C000 && !IsBadReadPtr(reinterpret_cast<void*>(vt + 0x1F0), 4);
}
extern "C" void fve_gui_reg1();
extern "C" void fve_gui_reg2();
__asm__(".globl _fve_gui_reg1\n_fve_gui_reg1:\n"
        "  movl -0x23C(%ebp), %ecx\n  pushl %ecx\n  call _fve_gui_screen_ok\n  popl %ecx\n"
        "  testl %eax, %eax\n  je 1f\n  movl -0x23C(%ebp), %ecx\n"
        "  pushl -0x510(%ebp)\n  movl (%ecx), %eax\n  call *0x1F0(%eax)\n  jmp 2f\n"
        "1:\n  incl _g_fveNoScreenSkips\n"
        "2:\n  pushl $0x0042346F\n  ret\n"
        ".globl _fve_gui_reg2\n_fve_gui_reg2:\n"
        "  movl -0x23C(%ebp), %ecx\n  pushl %ecx\n  call _fve_gui_screen_ok\n  popl %ecx\n"
        "  testl %eax, %eax\n  je 1f\n  movl -0x23C(%ebp), %ecx\n"
        "  pushl -0x314(%ebp)\n  movl (%ecx), %eax\n  call *0x1F0(%eax)\n  jmp 2f\n"
        "1:\n  incl _g_fveNoScreenSkips\n"
        "2:\n  pushl $0x00424DA9\n  ret\n");
// The buy / sell UI actions (in the action executor, 0x41F5DF / 0x41F641) take the PC path
// (BuyItemPC 0x5B0AAC / SellItemPC 0x5B01FE) whenever the open inventory is flagged open, which
// the console open also does; on the console trade screen they must take the console path
// (BuyItem 0x5AF64E / SellItem 0x5AECC0) - the PC ones read the PC screen's lists (crash at
// 0x59C302 selling).
extern "C" void fve_trade_buy_path();
extern "C" void fve_trade_sell_path();
__asm__(".globl _fve_trade_buy_path\n_fve_trade_buy_path:\n"
        "  cmpb $0, _fve_trade_console\n  jne 1f\n  cmpb $0, 0x58(%ecx)\n  je 1f\n"
        "  pushl $0x0041F5E5\n  ret\n"
        "1:\n  pushl $0x0041F5EF\n  ret\n"
        ".globl _fve_trade_sell_path\n_fve_trade_sell_path:\n"
        "  cmpb $0, _fve_trade_console\n  jne 1f\n  cmpb $0, 0x58(%ecx)\n  je 1f\n"
        "  pushl $0x0041F647\n  ret\n"
        "1:\n  pushl $0x0041F651\n  ret\n");
// UI action 2009 (the action executor, 0x4255C7) looks a child up by name (vtable +0x0C) in a
// component the PC trade screen bound to it. With the console trade screen up, that component
// can be one a previous PC screen already freed (crash calling 0x1D1 at the barber's). The
// lookup is skipped, ending the action, unless the component is still a live Fable.exe object.
extern "C" int __cdecl fve_component_ok(void* c) {
    if (!c || IsBadReadPtr(c, 4)) return 0;
    const uint32_t vt = *static_cast<uint32_t*>(c);
    if (vt < 0x00401000 || vt >= 0x0146C000 || IsBadReadPtr(reinterpret_cast<void*>(vt + 0x0C), 4)) return 0;
    const uint32_t fn = *reinterpret_cast<uint32_t*>(vt + 0x0C);
    return fn >= 0x00401000 && fn < 0x01200000;
}
extern "C" void fve_action2009_guard();
__asm__(".globl _fve_action2009_guard\n_fve_action2009_guard:\n"
        "  pushl %ecx\n  pushl %edx\n  pushl %esi\n  call _fve_component_ok\n  addl $4, %esp\n"
        "  popl %edx\n  popl %ecx\n  testl %eax, %eax\n  je 1f\n"
        "  movl (%esi), %edi\n  pushl $0x00425650\n  pushl $0x0059B6CE\n  ret\n"
        "1:\n  incl _g_fveNoScreenSkips\n  pushl $0x00426DFC\n  ret\n");
static bool JmpOver(uint32_t at, const char* orig, uint32_t len, void (*to)()) {
    if (!BytesEqual(at, orig, len)) return false;
    uint8_t c[32];
    memset(c, 0x90, sizeof c);
    c[0] = 0xE9;
    const int32_t rel = (int32_t)((uint32_t)to - (at + 5));
    memcpy(c + 1, &rel, 4);
    return WriteCode(at, c, len);
}

static bool PatchIndirectCall(uint32_t at, const char* orig, void (*to)()) {
    if (!BytesEqual(at, orig, 6)) return false;
    uint8_t c[6] = {0xE8, 0, 0, 0, 0, 0x90};
    const int32_t rel = (int32_t)((uint32_t)to - (at + 5));
    memcpy(c + 1, &rel, 4);
    return WriteCode(at, c, 6);
}

void InstallIngamePad() {
    {
        const bool o = PatchIndirectCall(0x006351D7, "\xFF\x92\x58\x01\x00\x00", &fve_trade_open_thunk);
        const bool c = PatchIndirectCall(0x00635274, "\xFF\x92\x5C\x01\x00\x00", &fve_trade_close_thunk);
        const bool g1 = JmpOver(0x0042345B, "\x8B\x8D\xC4\xFD\xFF\xFF\xFF\xB5\xF0\xFA\xFF\xFF\x8B\x01\xFF\x90\xF0\x01\x00\x00", 20, &fve_gui_reg1);
        const bool g2 = JmpOver(0x00424D95, "\x8B\x8D\xC4\xFD\xFF\xFF\xFF\xB5\xEC\xFC\xFF\xFF\x8B\x01\xFF\x90\xF0\x01\x00\x00", 20, &fve_gui_reg2);
        const bool b = JmpOver(0x0041F5DF, "\x80\x79\x58\x00\x74\x0A", 6, &fve_trade_buy_path);
        const bool sl = JmpOver(0x0041F641, "\x80\x79\x58\x00\x74\x0A", 6, &fve_trade_sell_path);
        const bool g3 = JmpOver(0x00425649, "\x8B\x3E\xE8\x7E\x60\x17\x00", 7, &fve_action2009_guard);
        FVE_LOG("ingame-pad: console trade screen with a controller: open %d close %d, null-screen guards %d/3, "
                "buy/sell paths %d/2", o, c, (int)g1 + g2 + g3, (int)b + sl);
    }
    g_inventoryPatch = std::make_unique<VtableSlotPatch>("IngamePad/Inventory", kInventoryInputSlot, kInventoryInput,
                                                         (void*)&InventoryInput);
    g_pausePatch = std::make_unique<VtableSlotPatch>("IngamePad/PauseInput", kPauseInputSlot, kPauseInput, (void*)&PauseInput);
    FVE_LOG("ingame-pad: pause menu moves %s", g_pausePatch->Enable() ? "on" : "FAILED");
    g_questPatch = std::make_unique<VtableSlotPatch>("IngamePad/QuestCompletion", kQuestInputSlot, kQuestInput,
                                                     (void*)&QuestInput);
    const bool a = g_inventoryPatch->Enable(), b = g_questPatch->Enable();
    const uint32_t sites[2] = {0x0068A3E2, 0x0068A4A7};
    int fixed = 0;
    for (int i = 0; i < 2; ++i) {
        g_saveMenuSites[i] = std::make_unique<CallSitePatch>("IngamePad/SaveMenuInput", sites[i], kIsSaveMenuReceivingInput,
                                                             (void*)&SaveMenuReceivingInput);
        fixed += g_saveMenuSites[i]->Enable();
    }
    FVE_LOG("ingame-pad: save slot list fix %d/2", fixed);
    g_tradePatch = std::make_unique<VtableSlotPatch>("IngamePad/Trade", kTradeInputSlot, kTradeInput, (void*)&TradeInput);
    FVE_LOG("ingame-pad: console shop A/B %s", g_tradePatch->Enable() ? "on" : "FAILED");
    g_playPatch = std::make_unique<VtableSlotPatch>("IngamePad/Play", kControlCreatureSlot, kControlCreatureInput,
                                                    (void*)&PlayInput);
    FVE_LOG("ingame-pad: Back opens the hero menus %s", g_playPatch->Enable() ? "on" : "FAILED");
    g_pauseSelect = std::make_unique<CallSitePatch>("IngamePad/PauseSelect", 0x006906DF, kIsEventGameAction,
                                                    (void*)&PauseSelectAction);
    FVE_LOG("ingame-pad: Select ignored in the pause menu %s", g_pauseSelect->Enable() ? "on" : "FAILED");
    g_boastPatch = std::make_unique<VtableSlotPatch>("IngamePad/Boast", kBoastInputSlot, kBoastInput, (void*)&BoastInput);
    FVE_LOG("ingame-pad: boasting d-pad %s", g_boastPatch->Enable() ? "on" : "FAILED");
    FVE_LOG("ingame-pad: pause menu / pop-ups %s, quest failed screen %s", a ? "on" : "FAILED", b ? "on" : "FAILED");
}

void* PlayerComponent(int type) { return ThingComponent(MainPlayer(), type); }

// Which in-game menu screen is open (CTCInventory +0x21C; 0 = none), for the camera.
int IngameMenuOpen() {
    void* inv = ThingComponent(MainPlayer(), kTciInventory);
    const int open = inv ? (int)At<uint32_t>(inv, 0x21C) : 0;
    static int last = -1;
    if (open != last) {
        FVE_LOG("ingame-pad: menu screen %d", open);
        last = open;
    }
    return open;
}

// Shows the pad's highlight on a pop-up's buttons as soon as it opens (before any input).
void IngamePadFrame() {
    {
        static unsigned seen = 0;
        if (g_fveNoScreenSkips != seen) {
            seen = g_fveNoScreenSkips;
            FVE_LOG("ingame-pad: stale or missing UI screen skipped (%u)", seen);
        }
    }
    if (g_backCheck.proc && ++g_backCheck.frames >= 3) {
        if (GamepadInMenu() && FocusedList() == g_backCheck.list) CloseHeroMenus(g_backCheck.proc);
        g_backCheck = {};
    }
    if (!Sane(*reinterpret_cast<void**>(kMainGame))) return;
    if (WorldBusy()) {
        ExitAssign(false);
        g_swallowSelect = g_swallowBack = false;
        return;
    }
    if (!GamepadConnected()) {
        if (g_hb.active) ExitAssign(true);
        return;
    }
    void *dlg, *b0, *b1;
    if (FindPopup(dlg, b0, b1)) {
        EnsureHighlight(dlg, b0, b1);
        return;
    }
    void* player = MainPlayer();
    if (!player) return;
    void *respawn, *quit;
    QuestScrollFrame(player);
    if (void* qc = ThingComponent(player, kTciQuestCompletion))
        if (FindQuestFailed(qc, respawn, quit)) EnsureHighlight(qc, respawn, quit);
    void* inv = ThingComponent(player, kTciInventory);
    if (inv) {
        void *box, *apply, *cancel;
        if (FindSaveLoadConfirm(inv, box, apply, cancel)) EnsureHighlight(box, apply, cancel);
        if (!ExclusivelyObserved() && !CapturingKey()) OptionsFrame(inv);
    }
    if (g_hb.active) AssignValid(inv);
}

}  // namespace fve

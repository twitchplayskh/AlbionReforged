// Controller button icons in game text. Fable's text expands "[GAME_ACTION_x]" tags through the
// player's bindings (GetActionNameFromEmbeddedTag, 0x49124E) into key or mouse-button names; a
// tag it cannot expand becomes "{tag}", which the text renderer draws as an icon when the name
// is one of the controller buttons the GUI definition carries sprites for (0x490C..0x49124B:
// A, B, X, Y, WHITE, BLACK, LEFT/RIGHT TRIGGER, START, BACK, D-PAD..., LEFT/RIGHT STICK...).
// With a controller connected, the tag is rewritten to the button the action is bound to in the
// shipped Xbox control scheme, so the text shows the console's button icons.
#include "input/button_prompts.h"
#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <initializer_list>

namespace fve {
namespace {

constexpr uint32_t kExpandTag = 0x0049124E;      // bool __fastcall(const CWideString* tag, CWideString* out)
constexpr uint32_t kAssignWide = 0x0099B800;     // CWideString::operator=(const wchar_t*)
constexpr uint32_t kProfileMgrPtr = 0x013B7D4C;

const wchar_t* const kActionNames[] = {
    L"NULL", L"LOCK_TARGET", L"OPEN_INVENTORY", L"OPEN_IN_GAME_MENU", L"TOGGLE_MINI_MAP", L"PAUSE", L"INTERACT",
    L"BLOCK", L"SPECIAL_ATTACK", L"ATTACK", L"FIRE_RANGED_WEAPON", L"UNARMED_ATTACK", L"ARMED_MELEE_ATTACK",
    L"UNSHEATHE_MELEE_WEAPON", L"UNSHEATHE_RANGED_WEAPON", L"SHEATHE_MELEE_WEAPON", L"SHEATHE_RANGED_WEAPON",
    L"TOGGLE_SILENT_MOVE", L"TOGGLE_CINEMATIC_AND_USER_CAMERA", L"TOGGLE_FIRST_PERSON_VIEW", L"SKIP_PAST_TEXT",
    L"SKIP_CUT_SCENE", L"ANSWER_QUESTION_YES", L"ANSWER_QUESTION_NO", L"ANSWER_QUESTION_THIRD", L"INVENTORY_SELECT",
    L"ATTRACT_EXPERIENCE_ORBS", L"ROTATE_GUI_SCREENS_LEFT", L"ROTATE_GUI_SCREENS_RIGHT", L"JUMP", L"SPRINT", L"RUN",
    L"SNEAK", L"INVENTORY_A", L"INVENTORY_B", L"INVENTORY_X", L"INVENTORY_Y", L"INVENTORY_UP", L"INVENTORY_DOWN",
    L"INVENTORY_LEFT", L"INVENTORY_RIGHT", L"INVENTORY_WHITE", L"TAVERN_GAMES_INSTRUCTIONS", L"FISHING_REEL_IN",
    L"FISHING_CANCEL", L"TOGGLE_FIRST_PERSON_TARGETING", L"FIRST_PERSON_TARGET_LOCK", L"FIRST_PERSON_ZOOM_IN",
    L"GENERAL_LEAVE_PLAYER_MODE", nullptr, nullptr, L"DEBUG_CAMERA", L"DEBUG_SHIFT", L"TAKE_PHOTO_FOR_PHOTOJOURNAL",
    L"ASSIGNABLE_SPECIAL_MOVE", L"QUICK_ACCESS_ITEM", L"CONTEXT_SENSITIVE_ITEM", L"CYCLE_THROUGH_SPELLS",
    L"COIN_GOLF_CANCEL_AIM", L"CONFIRM_RESET_TO_FRONT_END", L"MOVEMENT", L"CAMERA_ROTATE", L"CAMERA_ROTATE_LEFT",
    L"CAMERA_ROTATE_RIGHT", L"CAMERA_ZOOM_IN", L"CAMERA_ZOOM_OUT", L"ORACLE_MINIGAME_UP", L"ORACLE_MINIGAME_DOWN",
    L"ORACLE_MINIGAME_LEFT", L"ORACLE_MINIGAME_RIGHT", L"ORACLE_MINIGAME_QUIT", L"MOVE_MOUSE_ON_GUI",
    L"TOGGLE_LIVE_GUI", L"OPEN_EXPRESSION_MENU", L"TOGGLE_DEACTIVATE_LOCK_TARGET", L"FIRST_PERSON_LOOKAROUND",
    L"INVENTORY_UNSELECT", L"CAMERA_MOVE_DOUBLE_AXIS", L"CHARGE_GUILD_SEAL", L"TAVERN_GAME_MOVEMENT",
    L"TAVERN_GAME_CAMERA", L"TAVERN_GAME_ACTION_BUTTON", L"TAVERN_GAME_ALTERNATE_BUTTON", L"TAVERN_GAME_QUIT",
    L"PROJECTILE_TARGETING_ANALOGUE_ZOOM", L"TOGGLE_PASSIVE_AGGRESSIVE_MODE", L"ACTIVATE_SPELL_MODE",
    L"EXPRESSION_SHIFT", L"SCROLL_DESCRIPTION_UP", L"SCROLL_DESCRIPTION_DOWN", L"OPEN_WEAPONS_MENU",
    L"OPEN_CLOTHING_MENU", L"OPEN_ITEMS_MENU", L"OPEN_CURRENT_QUESTS_MENU", L"CYCLE_THROUGH_SPELLS_KEYBOARD",
    L"TOGGLE_KILL_EVERYTHING_MODE", L"OPEN_MAGIC_MENU", L"OPEN_EXPRESSIONS_MENU", L"OPEN_PERSONALITY_MENU",
    L"OPEN_LOGBOOK_MENU", L"OPEN_MAP_MENU", L"SCROLL_MENU", L"ZOOM_MAP_OUT", L"ZOOM_MAP_IN", L"SCROLL_MAP_LEFT",
    L"SCROLL_MAP_RIGHT", L"SCROLL_MAP_DOWN", L"SCROLL_MAP_UP", L"OPTIONS_SLIDER_LEFT", L"OPTIONS_SLIDER_RIGHT",
    L"DIGITAL_ANALOGUE_ZOOM_IN", L"DIGITAL_ANALOGUE_ZOOM_OUT", L"TOGGLE_VIEW_HERO_MODE", L"CENTRE_CAMERA",
    L"BETTING",
};
constexpr int kActionCount = sizeof(kActionNames) / sizeof(kActionNames[0]);

// EXboxControllerButton -> the button names the text renderer has icons for.
const wchar_t* const kButtons[] = {
    nullptr, L"X", L"Y", L"BLACK", L"A", L"B", L"WHITE", L"LEFT TRIGGER", L"RIGHT TRIGGER", L"LEFT STICK CLICK",
    L"RIGHT STICK CLICK", L"START", L"BACK", L"DPAD UP", L"DPAD DOWN", L"DPAD LEFT", L"DPAD RIGHT", L"LEFT STICK",
    L"RIGHT STICK",
};

// PC-only actions the Xbox scheme has no binding for, shown as the console control for the same job.
struct Alias { int pc, xbox; };
const Alias kAliases[] = {
    {72, 2},    // TOGGLE_LIVE_GUI (PC inventory) -> OPEN_INVENTORY (Back)
    {90, 2}, {91, 2}, {92, 2}, {93, 2}, {96, 2}, {98, 2}, {99, 2}, {100, 2},   // PC menu hotkeys -> Back
};

struct Binding { int32_t v[7]; };   // {EGameAction, controller type (1 = Xbox pad), key, button, mouse, dirX, dirY}

int XboxButtonFor(int action) {
    auto* mgr = *reinterpret_cast<uint8_t**>(kProfileMgrPtr);
    if (!mgr) return 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t off : {0x54u, 0x60u}) {
            auto* b = *reinterpret_cast<Binding**>(mgr + off);
            auto* e = *reinterpret_cast<Binding**>(mgr + off + 4);
            for (auto* p = b; p && p < e; ++p)
                if (p->v[0] == action && p->v[1] == 1 && p->v[3] > 0 && p->v[3] <= 18) return p->v[3];
        }
        bool aliased = false;
        for (const Alias& a : kAliases)
            if (a.pc == action) { action = a.xbox; aliased = true; break; }
        if (!aliased) break;
    }
    return 0;
}

const wchar_t* TagText(const void* tag) {
    auto* data = *reinterpret_cast<wchar_t* const* const*>(tag);
    return data && *data ? *data : L"";
}

using ExpandFn = bool(__fastcall*)(const void*, void*);

// The text renderer's button icons come from the GUI definition PeekGuiDef returns,
// PLAYER_GUI_PC (cached at 0x13B878C), fields +0x648..+0x690 (A, B, X, Y, D-pad..., WHITE).
// The PC definition leaves them empty; the console definition, PLAYER_GUI_DEFAULT (still in
// the PC game.bin), has the sprites. They are copied across once.
constexpr uint32_t kPcGuiDefPtr = 0x013B878C;
constexpr uint32_t kDefManagerPtr = 0x013B879C;
constexpr uint32_t kGetDef = 0x0043FF30;      // thiscall(mgr, const CCharString* name, void** out)
constexpr uint32_t kCharCtor = 0x0099EBF0;    // CCharString(const char*, int len)
constexpr uint32_t kCharDtor = 0x0099EAE0;
constexpr uint32_t kFirstIcon = 0x648, kLastIcon = 0x690;

void* LoadDef(const char* name) {
    void* mgr = *reinterpret_cast<void**>(kDefManagerPtr);
    if (!mgr) return nullptr;
    alignas(4) uint8_t str[16] = {};
    reinterpret_cast<void(__attribute__((thiscall))*)(void*, const char*, int)>(kCharCtor)(str, name, -1);
    static void* out[8];
    void** slot = nullptr;
    for (auto*& o : out) if (!o) { slot = &o; break; }
    if (!slot) slot = &out[7];
    reinterpret_cast<void(__attribute__((thiscall))*)(void*, void*, void**)>(kGetDef)(mgr, str, slot);
    reinterpret_cast<void(__attribute__((thiscall))*)(void*)>(kCharDtor)(str);
    return *slot;
}

void EnsureButtonSprites() {
    static bool done = false;
    if (done) return;
    auto* pc = *reinterpret_cast<uint8_t**>(kPcGuiDefPtr);
    if (!pc) return;   // not loaded yet
    done = true;
    auto* xb = static_cast<uint8_t*>(LoadDef("PLAYER_GUI_DEFAULT"));
    int copied = 0;
    for (uint32_t off = kFirstIcon; off <= kLastIcon; off += 4) {
        int& p = *reinterpret_cast<int*>(pc + off);
        const int x = xb ? *reinterpret_cast<int*>(xb + off) : 0;
        if (p <= 0 && x > 0) { p = x; ++copied; }
    }
    FVE_LOG("prompts: console GUI definition %p, %d button icons filled in", xb, copied);
}

}  // namespace
}  // namespace fve

// The original function's first 6 bytes (push ebp; mov ebp,esp; sub esp,0x38), then the rest.
extern "C" bool __fastcall fve_expand_orig(const void*, void*);
extern "C" int fve_pad_connected() { return fve::GamepadConnected() ? 1 : 0; }
extern "C" void fve_skip_esc_thunk();
__asm__(".globl _fve_skip_esc_thunk\n_fve_skip_esc_thunk:\n"
        "  pushl %eax\n  pushl %ecx\n  pushl %edx\n  call _fve_pad_connected\n  testl %eax, %eax\n"
        "  popl %edx\n  popl %ecx\n  popl %eax\n  jnz 1f\n"
        "  cmpb %bl, 0xE2(%esi)\n  jne 1f\n  pushl $0x0048FD63\n  ret\n"
        "1:\n  pushl $0x0048FDCD\n  ret\n");
__asm__(".globl @fve_expand_orig@8\n@fve_expand_orig@8:\n"
        "  pushl %ebp\n  movl %esp, %ebp\n  subl $0x38, %esp\n"
        "  pushl $0x00491254\n  ret\n");

extern "C" bool __fastcall fve_expand_tag(void* tag, void* out) {
    using namespace fve;
    if (GamepadConnected()) {
        EnsureButtonSprites();
        const wchar_t* t = TagText(tag);
        {
            static int lines = 0;
            if (lines++ < 30) FVE_LOG("prompts: tag [%ls]", t);
        }
        const wchar_t* prefix = L"GAME_ACTION_";
        const size_t pl = wcslen(prefix);
        if (_wcsnicmp(t, prefix, pl) == 0) {
            const wchar_t* name = t + pl;
            int button = 0;
            if (_wcsnicmp(name, L"MOVEMENT", 8) == 0) {
                button = 17;   // movement, including the per-direction tags: the left stick
            } else {
                for (int i = 0; i < kActionCount; ++i)
                    if (kActionNames[i] && _wcsicmp(name, kActionNames[i]) == 0) { button = XboxButtonFor(i); break; }
            }
            if (button > 0) {
                using AssignFn = void(__attribute__((thiscall))*)(void*, const wchar_t*);
                reinterpret_cast<AssignFn>(kAssignWide)(tag, kButtons[button]);
                return false;   // not expanded as text: the caller turns it into {BUTTON}, an icon
            }
        }
    }
    return fve_expand_orig(tag, out);
}

namespace fve {
void InstallButtonPrompts() {
    const uint8_t head[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x38};
    if (!BytesEqual(kExpandTag, head, sizeof(head))) { FVE_LOG("prompts: text tag expansion not recognised"); return; }
    uint8_t c[6] = {0xE9, 0, 0, 0, 0, 0x90};
    const int32_t rel = (int32_t)((uint32_t)(void*)&fve_expand_tag - (kExpandTag + 5));
    memcpy(c + 1, &rel, 4);
    FVE_LOG("prompts: controller button icons in text %s", WriteCode(kExpandTag, c, 6) ? "on" : "(patch failed)");

    // Cutscene skip prompt (CSubtitleRenderer::DrawButtonText 0x48FAB6): the PC build prefixes the
    // skip text with TEXT_GUI_CONTROL_ESC_ABBREVIATED ("Esc - ") at 0x48FD5B..0x48FDCD. The Xbox
    // build draws the text alone beside the button sprite (+0x5D8). With a pad connected, skip it.
    const uint8_t esc[] = {0x38, 0x9E, 0xE2, 0x00, 0x00, 0x00, 0x75, 0x6A};   // cmp [esi+0xE2],bl; jne +6A
    if (BytesEqual(0x0048FD5B, esc, sizeof(esc))) {
        uint8_t j[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
        const int32_t rel = (int32_t)((uint32_t)(void*)&fve_skip_esc_thunk - (0x0048FD5B + 5));
        memcpy(j + 1, &rel, 4);
        FVE_LOG("prompts: cutscene skip prompt without Esc %s", WriteCode(0x0048FD5B, j, 8) ? "on" : "failed");
    } else {
        FVE_LOG("prompts: cutscene skip prompt not recognised");
    }
}
}  // namespace fve

// ---- Diagnostics ---------------------------------------------------------------------------
// Which code asks for an action's binding (GetAssignedInputForAction 0x408C90, action + caller),
// and which right-stick camera handlers run (0x68D790 look-around, 0x68D890 rotate/zoom).
extern "C" void fve_log_assigned(int action, uint32_t caller) {
    static uint32_t seen[64];
    static int n = 0;
    const uint32_t key = ((uint32_t)action << 24) ^ caller;
    for (int i = 0; i < n; ++i) if (seen[i] == key) return;
    if (n < 64) seen[n++] = key;
    FVE_LOG("prompts: binding asked for action %d from %08X", action, caller);
}
extern "C" unsigned fve_cam_look = 0, fve_cam_rotate = 0;
extern "C" void fve_assigned_thunk();
extern "C" void fve_cam_look_thunk();
extern "C" void fve_cam_rotate_thunk();
extern "C" void fve_padname_thunk();
extern "C" int fve_pad_binding(int action, void* out) {
    using namespace fve;
    if (!GamepadConnected()) return 0;
    auto* mgr = *reinterpret_cast<uint8_t**>(kProfileMgrPtr);
    if (!mgr) return 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t off : {0x54u, 0x60u}) {
            auto* b = *reinterpret_cast<Binding**>(mgr + off);
            auto* e = *reinterpret_cast<Binding**>(mgr + off + 4);
            for (auto* p = b; p && p < e; ++p)
                if (p->v[0] == action && p->v[1] == 1 && p->v[3] > 0 && p->v[3] <= 18) {
                    memcpy(out, p, sizeof(Binding));
                    return 1;
                }
        }
        bool aliased = false;
        for (const Alias& a : kAliases)
            if (a.pc == action) { action = a.xbox; aliased = true; break; }
        if (!aliased) break;
    }
    return 0;
}
extern "C" int fve_pad_name(void* out, const int32_t* binding) {
    using namespace fve;
    static const wchar_t* const kShort[] = {
        L"?", L"X", L"Y", L"RB", L"A", L"B", L"LB", L"LT", L"RT", L"L3", L"R3", L"Start", L"Back",
        L"D-pad Up", L"D-pad Down", L"D-pad Left", L"D-pad Right", L"Left Stick", L"Right Stick",
    };
    const int b = binding[3];
    using AssignFn = void(__attribute__((thiscall))*)(void*, const wchar_t*);
    reinterpret_cast<AssignFn>(kAssignWide)(out, kShort[(b > 0 && b <= 18) ? b : 0]);
    return 1;
}
// GetAssignedInputForAction(action, primary, out): with a controller connected, the Xbox binding
// is handed out first, so on-screen hints name the controller button.
__asm__(".globl _fve_assigned_thunk\n_fve_assigned_thunk:\n"
        "  pushal\n  pushl 32(%esp)\n  pushl 40(%esp)\n  call _fve_log_assigned\n  addl $8, %esp\n  popal\n"
        "  pushl %ecx\n  pushl 16(%esp)\n  pushl 12(%esp)\n  call _fve_pad_binding\n  addl $8, %esp\n  popl %ecx\n"
        "  testl %eax, %eax\n  jz 1f\n  movb $1, %al\n  ret $0xc\n"
        "1:\n  movb 8(%esp), %al\n  testb %al, %al\n  pushl $0x00408C96\n  ret\n"
        // GetActionName, Xbox pad binding (0x4469E6 printed "Assigned to Xbox pad - bugger"):
        // the controller button's name instead. esi = binding, edi = out string.
        ".globl _fve_padname_thunk\n_fve_padname_thunk:\n"
        "  pushl %esi\n  pushl %edi\n  call _fve_pad_name\n  addl $8, %esp\n"
        "  popl %edi\n  popl %esi\n  addl $0x14, %esp\n  ret $4\n"
        ".globl _fve_cam_look_thunk\n_fve_cam_look_thunk:\n"
        "  incl _fve_cam_look\n  subl $8, %esp\n  pushl %esi\n  pushl %edi\n  pushl $0x0068D795\n  ret\n"
        ".globl _fve_cam_rotate_thunk\n_fve_cam_rotate_thunk:\n"
        "  incl _fve_cam_rotate\n  subl $0x20, %esp\n  pushl %ebx\n  pushl %esi\n  pushl $0x0068D895\n  ret\n");

namespace fve {
void InstallInputDiagnostics() {
    struct { uint32_t at; const char* orig; uint32_t len; void (*t)(); } p[] = {
        {0x00408C90, "\x8A\x44\x24\x08\x84\xC0", 6, &fve_assigned_thunk},
        {0x0068D790, "\x83\xEC\x08\x56\x57", 5, &fve_cam_look_thunk},
        {0x0068D890, "\x83\xEC\x20\x53\x56", 5, &fve_cam_rotate_thunk},
    };
    int ok = 0;
    for (auto& e : p) {
        if (!BytesEqual(e.at, e.orig, e.len)) continue;
        uint8_t c[8];
        memset(c, 0x90, sizeof(c));
        c[0] = 0xE9;
        const int32_t rel = (int32_t)((uint32_t)e.t - (e.at + 5));
        memcpy(c + 1, &rel, 4);
        if (WriteCode(e.at, c, e.len)) ++ok;
    }
    FVE_LOG("prompts: input diagnostics %d/3", ok);
    const uint8_t pn[] = {0x68, 0xE8, 0x18, 0x23, 0x01};   // push "Assigned to Xbox pad - bugger"
    if (BytesEqual(0x004469E6, pn, 5)) {
        uint8_t c[5] = {0xE9};
        const int32_t rel = (int32_t)((uint32_t)&fve_padname_thunk - (0x004469E6 + 5));
        memcpy(c + 1, &rel, 4);
        FVE_LOG("prompts: controller button names for on-screen hints %s", WriteCode(0x004469E6, c, 5) ? "on" : "failed");
    }
}
// The subtitle's answer buttons (Yes / No) draw the PC definition's sprites +0x5F4 / +0x5F8,
// the left and right mouse buttons. With a controller connected they show the console's A and B
// (PLAYER_GUI_DEFAULT +0x5D8 / +0x5DC, the same sprites the text icons use: +0x648 / +0x64C).
void AnswerIcons() {
    // The answer / button icons of subtitles: PLAYER_GUI_PC +0x5D8..+0x5E4 hold the mouse
    // sprites; the console definition has A, B, X, Y there (the same sprites as +0x648..+0x654).
    // Enforced every frame (the definition can be reloaded).
    auto* pc = *reinterpret_cast<uint8_t**>(kPcGuiDefPtr);
    if (!pc) return;
    static uint8_t* def = nullptr;
    static int mouse[4] = {};
    int* f = reinterpret_cast<int*>(pc + 0x5D8);
    const int* pad4 = reinterpret_cast<int*>(pc + 0x648);
    if (pc != def) {
        def = pc;
        for (int i = 0; i < 4; ++i) if (f[i] != pad4[i]) mouse[i] = f[i];
    }
    const bool pad = GamepadConnected();
    bool changed = false;
    for (int i = 0; i < 4; ++i) {
        const int want = pad ? pad4[i] : mouse[i];
        if (want > 0 && f[i] != want) { f[i] = want; changed = true; }
    }
    if (changed) {
        static int n = 0;
        if (n++ < 10) FVE_LOG("prompts: subtitle buttons show the %s", pad ? "controller's A/B/X/Y" : "mouse buttons");
    }
}

void InputDiagnosticsFrame() {
    AnswerIcons();
    fve_cam_look = fve_cam_rotate = 0;
}
}  // namespace fve

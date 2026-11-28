// The console (Xbox) in-game HUD while a controller is connected (see xbox_hud.h).
#include "menu/xbox_hud.h"

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))

// ---- game addresses (Fable TLC Steam) ----
constexpr uint32_t kMainGame = 0x013B86A0;
constexpr uint32_t kGetMainPlayer = 0x00449970;
constexpr uint32_t kGameNew = 0x00BFEA1A;              // operator new (cdecl)
constexpr uint32_t kGuiUpdateSite = 0x004A5E4D, kGuiUpdate = 0x0043A080;   // CPlayerGui::Update(bool paused)
constexpr uint32_t kGuiDefPtr = 0x013B878C;            // PGuiDef, loaded lazily by name
constexpr uint32_t kGuiDefName = 0x0123173C;           // "PLAYER_GUI_PC"
constexpr uint32_t kXboxAbilityCtor = 0x00651A7E;      // CDrawAbilityButtons(gui, illustrators)
constexpr uint32_t kXboxQuickCtor = 0x00652F0A;        // CDrawQuickAccessIcons(gui, illustrators)
constexpr uint32_t kAbilitySize = 0x54, kQuickSize = 0xA0;   // as the PC objects are allocated
constexpr uint32_t kOffAbility = 0x200, kOffQuick = 0x1D8, kOffIllustrators = 0x2C0, kOffShowSpecial = 0x250;
// Particle emitters of the draw objects that are cleared when the objects are swapped.
struct Emitters { uint32_t offset, clear; };
constexpr Emitters kEmitters[] = {{0x140, 0x00644644}, {0x148, 0x0064464C}, {0x200, 0x0064528A},
                                  {0x1D8, 0x00645605}, {0x220, 0x00645821}};
// Control scheme.
constexpr uint32_t kSetControlScheme = 0x00446EF0;
constexpr uint32_t kAssignedInputsSite = 0x0044705B, kAssignedInputs = 0x004088E0;   // in SetControlScheme
constexpr int kActAbility = 54, kActQuickAccess = 55, kActContext = 56;
// Quick access vs context actions on the d-pad.
constexpr uint32_t kIsQuickAccess = 0x004460C0, kIsContextSensitive = 0x004461D0;
const uint32_t kIsQuickAccessSites[] = {0x005EEA52, 0x00653568, 0x00687CC9, 0x00846C60, 0x008475C9};
const uint32_t kIsContextSites[] = {0x00846CBD, 0x00847626};
constexpr uint32_t kIsEventQuickJmp = 0x00687C83, kIsEventQuick = 0x00446000;
constexpr uint32_t kIsEventContextJmp = 0x00687CE3, kIsEventContext = 0x00446110;
constexpr uint32_t kDrawIcon = 0x00645292;
const uint32_t kDrawIconSites[] = {0x00653760, 0x00653D42};
// Betting (pub games): the console reads the wager from the stick (event 0x11), the PC from keys (2).
const uint32_t kBettingChecks[] = {0x007E52EE, 0x005EC3C6};
// Save compatibility: the number of ability buttons / quick-access slots depends on the scheme.
constexpr uint32_t kAbilityCountSite = 0x005F71FF, kAbilityCount = 0x00445940;   // loading "AbilityButton"
constexpr uint32_t kQuickCountSite = 0x00590E4F, kQuickCount = 0x00445950;       // CTCInventory ctor

struct Counted { void* ptr; int* rb; };   // CCountedPointer: rb = {count, deleter, object}

// ---- state ----
bool g_xbox = false;            // the Xbox HUD is installed
void* g_gui = nullptr;          // the CPlayerGui our objects belong to
Counted g_pcAbility{}, g_pcQuick{}, g_xbAbility{}, g_xbQuick{};
char g_guiName[32] = "PLAYER_GUI_PC";
}  // namespace
}  // namespace fve

// ---- calls into the Xbox draw objects run with the console layout as PGuiDef ----
// Every slot of the objects' (copied) vtables points at a 10-byte stub "push original; jmp
// fve_xboxdef_call". The common code swaps PGuiDef for the call and restores it on return, by
// parking the caller's return address on a small stack (calls can nest).
extern "C" {
void* fve_xbox_def = nullptr;
uint32_t fve_xbox_depth = 0;
uint32_t fve_xbox_rets[64];
uint32_t fve_xbox_defs[64];
void fve_xboxdef_call();
}
__asm__(".globl _fve_xboxdef_call\n_fve_xboxdef_call:\n"
        "  popl %eax\n"                                   // original target
        "  pushl %ecx\n"
        "  movl _fve_xbox_depth, %ecx\n"
        "  cmpl $63, %ecx\n  jae 9f\n"
        "  movl 4(%esp), %edx\n  movl %edx, _fve_xbox_rets(,%ecx,4)\n"
        "  movl 0x013B878C, %edx\n  movl %edx, _fve_xbox_defs(,%ecx,4)\n"
        "  incl _fve_xbox_depth\n"
        "  movl _fve_xbox_def, %edx\n  movl %edx, 0x013B878C\n"
        "  popl %ecx\n"
        "  movl $_fve_xboxdef_ret, (%esp)\n"
        "  jmp *%eax\n"
        "9:\n  popl %ecx\n  jmp *%eax\n"                // too deep: call through unchanged
        ".globl _fve_xboxdef_ret\n_fve_xboxdef_ret:\n"
        "  pushl %eax\n  pushl %edx\n"
        "  movl _fve_xbox_depth, %eax\n  decl %eax\n  movl %eax, _fve_xbox_depth\n"
        "  movl _fve_xbox_defs(,%eax,4), %edx\n  movl %edx, 0x013B878C\n"
        "  movl _fve_xbox_rets(,%eax,4), %eax\n"
        "  xchgl %eax, 4(%esp)\n"
        "  popl %edx\n"
        "  ret\n");

namespace fve {
namespace {
void*& g_xboxDef = fve_xbox_def;

bool IsCode(uint32_t a) {
    if (a > 0x00401000 && a < 0x00C30000) return true;
    return false;
}
bool WrapWithXboxDef(void* obj) {
    auto* vt = *reinterpret_cast<uint32_t**>(obj);
    int n = 0;
    while (n < 128 && IsCode(vt[n])) ++n;
    if (n < 2) return false;
    auto* stubs = static_cast<uint8_t*>(VirtualAlloc(nullptr, n * 10, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    auto* block = new uint32_t[n + 1];
    if (!stubs) return false;
    block[0] = vt[-1];   // RTTI locator
    for (int i = 0; i < n; ++i) {
        uint8_t* st = stubs + i * 10;
        st[0] = 0x68;
        memcpy(st + 1, &vt[i], 4);
        st[5] = 0xE9;
        const int32_t rel = (int32_t)(reinterpret_cast<uint32_t>(&fve_xboxdef_call) - reinterpret_cast<uint32_t>(st + 10));
        memcpy(st + 6, &rel, 4);
        block[1 + i] = reinterpret_cast<uint32_t>(st);
    }
    FlushInstructionCache(GetCurrentProcess(), stubs, n * 10);
    *reinterpret_cast<uint32_t**>(obj) = block + 1;
    return true;
}
float g_fade = 0;               // 0 = context actions on the d-pad, 1 = quick-access items
struct VecHeader { int32_t* first; int32_t* last; int32_t* end; };

std::unique_ptr<CallSitePatch> g_updatePatch, g_inputsPatch, g_abilityCountPatch, g_quickCountPatch;
std::vector<std::unique_ptr<CallSitePatch>> g_sitePatches;

bool Sane(const void* p) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return a >= 0x10000 && a < 0x7FFF0000;
}
template <class T> T& At(void* p, uint32_t off) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + off); }

bool Wanted() { return GamepadConnected(); }

void* PlayerInterface() {   // CGamePlayerInterface of the main player (holds the control scheme)
    void* game = *reinterpret_cast<void**>(kMainGame);
    if (!Sane(game)) return nullptr;
    void* players = At<void*>(game, 0x1C);
    if (!Sane(players) || At<uintptr_t>(players, 0x10) <= At<uintptr_t>(players, 0x0C)) return nullptr;
    void* player = reinterpret_cast<void*(TC*)(void*)>(kGetMainPlayer)(players);
    return Sane(player) ? At<void*>(player, 0x0C) : nullptr;
}
void RefreshControlScheme() {
    void* pi = PlayerInterface();
    if (!pi) return;
    const int scheme = At<int>(pi, 0x7A4);
    if (scheme <= 0) return;
    reinterpret_cast<void(TC*)(void*, int)>(kSetControlScheme)(pi, scheme);
    FVE_LOG("xbox-hud: control scheme rebuilt (%s buttons)", g_xbox ? "pad" : "keyboard");
}

// ---- the layout def name: every "PLAYER_GUI_PC" lookup reads our buffer ----
int PatchGuiDefName() {
    uint8_t push[5] = {0x68};
    memcpy(push + 1, &kGuiDefName, 4);
    uint8_t repl[5] = {0x68};
    const uint32_t ours = reinterpret_cast<uint32_t>(g_guiName);
    memcpy(repl + 1, &ours, 4);
    int n = 0;
    for (uint32_t a = 0x00401000; a < 0x00C20000; ++a) {
        if (*reinterpret_cast<const uint8_t*>(a) != 0x68 || memcmp(reinterpret_cast<const void*>(a), push, 5)) continue;
        if (WriteCode(a, repl, 5)) ++n;
    }
    return n;
}
// ---- the draw objects ----
// Only the slot's object pointer is swapped. The counted reference (and so what the GUI deletes
// when it is destroyed) stays with the PC object; the Xbox objects are never deleted (a few
// hundred bytes per GUI), so no reference counts are touched.
void Install(void* gui, uint32_t off, const Counted& c) {
    if (c.ptr) At<Counted>(gui, off).ptr = c.ptr;
}
void ClearEmitters(void* gui) {
    for (const auto& e : kEmitters) {
        void* sub = At<void*>(gui, e.offset);
        if (Sane(sub)) reinterpret_cast<int(TC*)(void*)>(e.clear)(sub);
    }
}
// The console layout def, loaded by name next to the PC one (our name buffer makes the game's
// own getter load it). The global PGuiDef stays the PC layout: the PC-only HUD parts (cursor,
// betting, ...) read fields the console layout lacks. Only the Xbox draw objects see it, through
// their wrapped vtables below.
constexpr uint32_t kPeekGuiDef = 0x00438570;
void* LoadXboxDef() {
    void* saved = *reinterpret_cast<void**>(kGuiDefPtr);
    strcpy(g_guiName, "PLAYER_GUI_DEFAULT");
    *reinterpret_cast<void**>(kGuiDefPtr) = nullptr;
    void* def = reinterpret_cast<void*(__cdecl*)()>(kPeekGuiDef)();   // takes a reference we keep
    strcpy(g_guiName, "PLAYER_GUI_PC");
    *reinterpret_cast<void**>(kGuiDefPtr) = saved;
    return def;
}

bool BuildXboxObjects(void* gui) {
    using NewFn = void*(__cdecl*)(uint32_t);
    using CtorFn = void*(TC*)(void*, void*, void*);
    void* illustrators = static_cast<uint8_t*>(gui) + kOffIllustrators;
    g_xboxDef = LoadXboxDef();
    if (!Sane(g_xboxDef)) {
        g_xboxDef = nullptr;
        return false;
    }
    void* savedDef = *reinterpret_cast<void**>(kGuiDefPtr);
    *reinterpret_cast<void**>(kGuiDefPtr) = g_xboxDef;   // construct against the console layout
    void* a = reinterpret_cast<NewFn>(kGameNew)(kAbilitySize);
    void* q = reinterpret_cast<NewFn>(kGameNew)(kQuickSize);
    if (a) {
        memset(a, 0, kAbilitySize);
        reinterpret_cast<CtorFn>(kXboxAbilityCtor)(a, gui, illustrators);
    }
    if (q) {
        memset(q, 0, kQuickSize);
        reinterpret_cast<CtorFn>(kXboxQuickCtor)(q, gui, illustrators);
    }
    *reinterpret_cast<void**>(kGuiDefPtr) = savedDef;
    if (!a || !q) return false;
    if (!WrapWithXboxDef(a) || !WrapWithXboxDef(q)) {
        FVE_LOG("xbox-hud: could not wrap the controller HUD objects");
        return false;
    }
    g_xbAbility = {a, nullptr};
    g_xbQuick = {q, nullptr};
    g_pcAbility = {At<Counted>(gui, kOffAbility).ptr, nullptr};
    g_pcQuick = {At<Counted>(gui, kOffQuick).ptr, nullptr};
    FVE_LOG("xbox-hud: controller HUD objects built (layout %p)", g_xboxDef);
    {   // diagnostics: the console layout's ability-button entries (0x5C each at +0x7FC) and
        // the scheme's ability buttons
        auto* d = static_cast<uint8_t*>(g_xboxDef);
        const uint32_t first = At<uint32_t>(d, 0x7FC), last = At<uint32_t>(d, 0x800);
        for (uint32_t e = first; e && e + 0x5C <= last && e - first < 0x5C * 8; e += 0x5C) {
            auto* w = reinterpret_cast<const int32_t*>(e);
            FVE_LOG("xbox-hud:   layout ability %u: +40 %d +44 %d +48 %d | %d %d %d %d %d %d", (e - first) / 0x5C, w[0x10],
                    w[0x11], w[0x12], w[0], w[1], w[2], w[3], w[4], w[5]);
        }
    }
    return true;
}
void SetBetting(bool pad) {
    for (uint32_t a : kBettingChecks) {
        const uint8_t now = *reinterpret_cast<const uint8_t*>(a);
        const uint8_t want = pad ? 0x11 : 0x02;
        if ((now == 0x02 || now == 0x11) && now != want) WriteCode(a, &want, 1);
    }
}
void SwitchHud(void* gui, bool xbox) {
    ClearEmitters(gui);
    Install(gui, kOffAbility, xbox ? g_xbAbility : g_pcAbility);
    Install(gui, kOffQuick, xbox ? g_xbQuick : g_pcQuick);
    SetBetting(xbox);
    g_xbox = xbox;
    g_fade = xbox && At<bool>(gui, kOffShowSpecial) ? 1.0f : 0.0f;
    RefreshControlScheme();
    FVE_LOG("xbox-hud: %s HUD", xbox ? "controller" : "keyboard and mouse");
}

double Now() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

TC void GuiUpdate(void* gui, bool paused) {
    // A different player GUI (new game / load): our objects belong to the old one; let them go.
    if (gui != g_gui) {
        const bool ours = g_gui && At<Counted>(gui, kOffAbility).ptr &&
                          (At<Counted>(gui, kOffAbility).ptr == g_xbAbility.ptr ||
                           At<Counted>(gui, kOffAbility).ptr == g_pcAbility.ptr);
        if (!ours) {
            if (g_gui) FVE_LOG("xbox-hud: new player GUI");
            g_gui = gui;
            g_pcAbility = g_pcQuick = g_xbAbility = g_xbQuick = {};
            g_xbox = false;
        }
    }
    const bool want = Wanted();
    if (want != g_xbox) {
        if (want && !g_xbAbility.ptr && !BuildXboxObjects(gui)) {
            static bool logged = false;
            if (!logged) FVE_LOG("xbox-hud: could not build the controller HUD");
            logged = true;
        } else if (g_xbAbility.ptr) {
            SwitchHud(gui, want);
        }
    }
    // Quick access (special buttons shown) <-> context actions on the d-pad.
    static double last = 0;
    const double now = Now();
    float dt = (float)(now - last);
    last = now;
    if (dt < 0 || dt > 0.1f) dt = 0.016f;
    if (g_xbox) {
        const float target = At<bool>(gui, kOffShowSpecial) ? 1.0f : 0.0f;
        const float step = dt * 9.0f;
        g_fade += target > g_fade ? std::min(step, target - g_fade) : -std::min(step, g_fade - target);
    }
    reinterpret_cast<void(TC*)(void*, bool)>(kGuiUpdate)(gui, paused);
}

// CPlayerGui destructor (its only call, from the deleting destructor): put the PC objects and
// layout back first so the GUI tears down exactly what it built, and the next GUI is built
// against the PC layout.
constexpr uint32_t kGuiDtorSite = 0x00444F23, kGuiDtor = 0x0043A570;
std::unique_ptr<CallSitePatch> g_dtorPatch;
TC void GuiDtor(void* gui) {
    if (gui == g_gui) {
        if (g_xbox) {
            Install(gui, kOffAbility, g_pcAbility);
            Install(gui, kOffQuick, g_pcQuick);
            SetBetting(false);
        }
        g_gui = nullptr;
        g_xbox = false;
        g_pcAbility = g_pcQuick = g_xbAbility = g_xbQuick = {};
        FVE_LOG("xbox-hud: player GUI closed");
    }
    reinterpret_cast<void(TC*)(void*)>(kGuiDtor)(gui);
}

// ---- the PC HUD's context-item slots ----
// The PC HUD (0x657580) finds the last context-sensitive item slot with a picture and indexes
// the PC layout's slot tables (PLAYER_GUI_PC +0x708, 4 bytes each, and +0x728, 0x50 each) with
// it. An inventory saved with the controller HUD has the console's larger set of context slots;
// loaded with the keyboard HUD, the slot number runs past those tables (crash reading a bogus
// sprite). Slots the PC layout has no place for report no picture there.
constexpr uint32_t kCtxGraphicSite = 0x00657615, kCtxGraphic = 0x00581FA4;
std::unique_ptr<CallSitePatch> g_ctxPatch;
TC int ContextGraphic(void* inv, int slot) {
    const int g = reinterpret_cast<int(TC*)(void*, int)>(kCtxGraphic)(inv, slot);
    void* def = *reinterpret_cast<void**>(kGuiDefPtr);
    if (g <= 0 || !Sane(def)) return g;
    const uint32_t b708 = At<uint32_t>(def, 0x708), e708 = At<uint32_t>(def, 0x70C);
    const uint32_t b728 = At<uint32_t>(def, 0x728), e728 = At<uint32_t>(def, 0x72C);
    const int n708 = e708 > b708 ? (int)((e708 - b708) / 4) : 0;
    const int n728 = e728 > b728 ? (int)((e728 - b728) / 0x50) : 0;
    // The draw uses n = last slot + 1: 728 entry n-1 (both paths) and, for n >= 2, 708 entry n-2.
    const int n = slot + 1;
    const bool fits = n <= n728 && (n < 2 || n - 2 < n708);
    if (!fits) {
        static int logged = 0;
        if (logged++ < 3) FVE_LOG("xbox-hud: context slot %d has no place in the keyboard HUD - not drawn", slot);
        return 0;
    }
    return g;
}

bool ShowSpecial() { return g_xbox && Sane(g_gui) && At<bool>(g_gui, kOffShowSpecial); }

// ---- control scheme: ability / quick access / context buttons from the pad only ----
// While the controller HUD is up the player's control scheme is built from the game's own
// FABLE_XBOX_CONTROL_SCHEME bindings (as FableControllerSupport does), so the ability,
// quick-access and context buttons are exactly the console's and match its HUD.
constexpr uint32_t kDefManager = 0x013B879C;
constexpr uint32_t kDefIndexFromName = 0x009AD410, kGetDef = 0x004481D0;
constexpr uint32_t kCharStrCtor = 0x0099EBF0, kCharStrDtor = 0x0099EAE0;
void* XboxSchemeDef() {
    static void* def = nullptr;
    static void* forManager = nullptr;
    void* mgr = *reinterpret_cast<void**>(kDefManager);
    if (!Sane(mgr)) return nullptr;
    if (def && forManager == mgr) return def;
    alignas(4) uint8_t name[16] = {};
    reinterpret_cast<void(TC*)(void*, const char*, int)>(kCharStrCtor)(name, "FABLE_XBOX_CONTROL_SCHEME", -1);
    const int idx = reinterpret_cast<int(TC*)(void*, void*)>(kDefIndexFromName)(mgr, name);
    reinterpret_cast<void(TC*)(void*)>(kCharStrDtor)(name);
    void* out = nullptr;
    if (idx > 0) reinterpret_cast<void*(TC*)(void*, int, void**)>(kGetDef)(mgr, idx, &out);   // reference kept
    if (!Sane(out)) return nullptr;
    def = out;
    forManager = mgr;
    FVE_LOG("xbox-hud: console control scheme def %d at %p", idx, def);
    auto* xv = reinterpret_cast<VecHeader*>(static_cast<uint8_t*>(def) + 0x3C);
    AddPcPadBindings(xv);
    char line[160] = {};
    int n = 0;
    for (int32_t* b = xv->first; b && b + 7 <= xv->last && n < 150; b += 7)
        if (b[0] == kActAbility || b[0] == kActQuickAccess || b[0] == kActContext)
            n += snprintf(line + n, sizeof(line) - n, "%d:%d ", b[0], b[3]);
    FVE_LOG("xbox-hud:   console buttons %s", line);
    return def;
}
TC void* AssignedInputs(void* profile) {
    void* v = reinterpret_cast<void*(TC*)(void*)>(kAssignedInputs)(profile);
    if (!g_xbox) return v;
    void* def = XboxSchemeDef();
    if (!def) return v;
    auto* xv = reinterpret_cast<VecHeader*>(static_cast<uint8_t*>(def) + 0x3C);
    return xv->first && xv->last > xv->first ? xv : v;
}

// ---- d-pad: quick access while the special buttons are shown, context actions otherwise ----
TC bool IsQuickAccess(void* self, float index, int eventType, int device) {
    if (g_xbox && !ShowSpecial() && (int)index >= 0 && (int)index <= 3) return false;
    return reinterpret_cast<bool(TC*)(void*, float, int, int)>(kIsQuickAccess)(self, index, eventType, device);
}
TC bool IsContextSensitive(void* self, float index, int eventType, int device) {
    if (ShowSpecial() && (int)index >= 0 && (int)index <= 3) return false;
    return reinterpret_cast<bool(TC*)(void*, float, int, int)>(kIsContextSensitive)(self, index, eventType, device);
}
TC bool IsEventQuick(void* self, const void* ev, int* index) {
    if (g_xbox && !ShowSpecial()) return false;
    return reinterpret_cast<bool(TC*)(void*, const void*, int*)>(kIsEventQuick)(self, ev, index);
}
TC bool IsEventContext(void* self, const void* ev, int* index) {
    if (ShowSpecial()) return false;
    return reinterpret_cast<bool(TC*)(void*, const void*, int*)>(kIsEventContext)(self, ev, index);
}
TC void DrawIcon(void* self, void* info, void* pos, float alpha, int prim, int back, int icon, bool special) {
    if (g_xbox) alpha *= special ? g_fade : 1.0f - g_fade;
    reinterpret_cast<void(TC*)(void*, void*, void*, float, int, int, int, bool)>(kDrawIcon)(self, info, pos, alpha, prim, back,
                                                                                            icon, special);
}

bool PatchJump(uint32_t site, uint32_t expected, void* target) {   // E9 rel32 tail jump
    const uint8_t* p = reinterpret_cast<const uint8_t*>(site);
    if (p[0] != 0xE9 || site + 5 + *reinterpret_cast<const int32_t*>(p + 1) != expected) return false;
    uint8_t j[5] = {0xE9};
    const int32_t rel = (int32_t)(reinterpret_cast<uint32_t>(target) - (site + 5));
    memcpy(j + 1, &rel, 4);
    return WriteCode(site, j, 5);
}

}  // namespace
}  // namespace fve

// ---- save compatibility (asm: the loops read the caller's locals) ----
// Loading "AbilityButton": the loop runs to the scheme's button count over the vector just read
// from the save; a save made with the other HUD can hold fewer. Clamp to the vector's size
// (locals [ebp-0x24] first, [ebp-0x20] last).
extern "C" void fve_ability_count_thunk();
__asm__(".globl _fve_ability_count_thunk\n_fve_ability_count_thunk:\n"
        "  movl $0x00445940, %eax\n  call *%eax\n"
        "  movl -0x20(%ebp), %edx\n  subl -0x24(%ebp), %edx\n  sarl $2, %edx\n"
        "  cmpl %edx, %eax\n  jle 1f\n  movl %edx, %eax\n1:\n  ret\n");
// CTCInventory's quick-access slots: never fewer than the PC's nine, so saves and the PC
// hotbar keep every slot whichever HUD created the inventory.
extern "C" void fve_quick_count_thunk();
__asm__(".globl _fve_quick_count_thunk\n_fve_quick_count_thunk:\n"
        "  movl $0x00445950, %eax\n  call *%eax\n"
        "  cmpl $9, %eax\n  jge 1f\n  movl $9, %eax\n1:\n  ret\n");

namespace fve {

void InstallXboxHud() {
    g_ctxPatch = std::make_unique<CallSitePatch>("XboxHud/PcContextSlots", kCtxGraphicSite, kCtxGraphic, (void*)&ContextGraphic);
    FVE_LOG("xbox-hud: keyboard HUD context-slot guard %s", g_ctxPatch->Enable() ? "on" : "FAILED");
    const int names = PatchGuiDefName();
    g_updatePatch = std::make_unique<CallSitePatch>("XboxHud/GuiUpdate", kGuiUpdateSite, kGuiUpdate, (void*)&GuiUpdate);
    g_inputsPatch = std::make_unique<CallSitePatch>("XboxHud/SchemeInputs", kAssignedInputsSite, kAssignedInputs,
                                                    (void*)&AssignedInputs);
    g_abilityCountPatch = std::make_unique<CallSitePatch>("XboxHud/AbilityCount", kAbilityCountSite, kAbilityCount,
                                                          (void*)&fve_ability_count_thunk);
    g_quickCountPatch = std::make_unique<CallSitePatch>("XboxHud/QuickCount", kQuickCountSite, kQuickCount,
                                                        (void*)&fve_quick_count_thunk);
    int sites = 0, total = 0;
    auto add = [&](const char* name, uint32_t site, uint32_t target, void* fn) {
        g_sitePatches.push_back(std::make_unique<CallSitePatch>(name, site, target, fn));
        ++total;
        sites += g_sitePatches.back()->Enable();
    };
    for (uint32_t s : kIsQuickAccessSites) add("XboxHud/IsQuickAccess", s, kIsQuickAccess, (void*)&IsQuickAccess);
    for (uint32_t s : kIsContextSites) add("XboxHud/IsContextSensitive", s, kIsContextSensitive, (void*)&IsContextSensitive);
    for (uint32_t s : kDrawIconSites) add("XboxHud/DrawIcon", s, kDrawIcon, (void*)&DrawIcon);
    const bool jq = PatchJump(kIsEventQuickJmp, kIsEventQuick, (void*)&IsEventQuick);
    const bool jc = PatchJump(kIsEventContextJmp, kIsEventContext, (void*)&IsEventContext);
    g_dtorPatch = std::make_unique<CallSitePatch>("XboxHud/GuiDtor", kGuiDtorSite, kGuiDtor, (void*)&GuiDtor);
    const bool core = names > 0 && g_dtorPatch->Enable() && g_updatePatch->Enable() && g_inputsPatch->Enable();
    const bool saves = g_abilityCountPatch->Enable() && g_quickCountPatch->Enable();
    FVE_LOG("xbox-hud: %s (layout name sites %d, d-pad sites %d/%d, events %d%d, save guards %s)",
            core ? "installed" : "NOT installed", names, sites, total, jq, jc, saves ? "on" : "FAILED");
    if (!core || !saves) {   // never run the HUD swap without the save guards
        g_updatePatch->Disable();
        g_inputsPatch->Disable();
        g_dtorPatch->Disable();
    }
}

}  // namespace fve

#include "input/gamepad.h"
#include "input/dinput_hook.h"
#include "input/ps_pad.h"
#include "camera/stabilizer.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "menu/xbox_ui.h"
#include "settings/settings.h"

#include <windows.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace fve {
namespace {

#define TC __attribute__((thiscall))

// --- game addresses (Fable TLC Steam) ------------------------------------------------------
constexpr uint32_t kJoystickDXVtbl = 0x0129EA7C;
constexpr uint32_t kUpdateSlot = kJoystickDXVtbl + 0x28;
constexpr uint32_t kOrigUpdate = 0x00AB78D0;
constexpr uint32_t kEventCtor = 0x00A04410;         // CInputEvent()
constexpr uint32_t kSetButtonDown = 0x00A04090;     // (char button, int device, const C2DVector*, double time)
constexpr uint32_t kSetButtonUp = 0x00A04110;
constexpr uint32_t kSetLeftStick = 0x00A04030;      // (const C2DVector*, double time)
constexpr uint32_t kSetRightStick = 0x00A04060;
constexpr uint32_t kClear = 0x009E41D0;
constexpr uint32_t kAddEvent = 0x009E41E0;
constexpr uint32_t kProcessMaintained = 0x009E4470;
constexpr uint32_t kUpdateMaintainedPositions = 0x009E42E0;
constexpr uint32_t kAddMaintained = 0x009E4360;
constexpr uint32_t kGetEngine = 0x009A4EC0;
constexpr uint32_t kIsAppActive = 0x009A57B0;
constexpr uint32_t kHasFocusFlag = 0x009A4FB0;
constexpr uint32_t kProfileMgrPtr = 0x013B7D4C;
constexpr uint32_t kGameMalloc = 0x00BFEA0E;
constexpr uint32_t kGameFree = 0x00BFEA14;

// FABLE_XBOX_CONTROL_SCHEME (game.bin) records: {EGameAction, EControllerType=1 (Xbox pad), key,
// EXboxControllerButton, mouse, dirX, dirY}.
struct Binding { int32_t v[7]; };
const Binding kXboxScheme[] = {
{61,1,0,18,0,0,0},
{60,1,0,17,0,0,0},
{86,1,0,8,0,0,0},
{87,1,0,8,0,0,0},
{1,1,0,7,0,0,0},
{2,1,0,12,0,0,0},
{3,1,0,11,0,0,0},
{4,1,0,10,0,0,0},
{5,1,0,11,0,0,0},
{49,1,0,9,0,0,0},
{50,1,0,10,0,0,0},
{52,1,0,8,0,0,0},
{6,1,0,4,0,0,0},
{7,1,0,2,0,0,0},
{17,1,0,9,0,0,0},
{18,1,0,10,0,0,0},
{19,1,0,10,0,0,0},
{20,1,0,4,0,0,0},
{21,1,0,2,0,0,0},
{22,1,0,4,0,0,0},
{23,1,0,5,0,0,0},
{24,1,0,1,0,0,0},
{25,1,0,4,0,0,0},
{26,1,0,8,0,0,0},
{33,1,0,4,0,0,0},
{34,1,0,5,0,0,0},
{35,1,0,1,0,0,0},
{36,1,0,2,0,0,0},
{37,1,0,13,0,0,0},
{38,1,0,14,0,0,0},
{39,1,0,15,0,0,0},
{40,1,0,16,0,0,0},
{41,1,0,6,0,0,0},
{29,1,0,5,0,0,0},
{42,1,0,1,0,0,0},
{43,1,0,4,0,0,0},
{44,1,0,2,0,0,0},
{30,1,0,8,0,0,0},
{31,1,0,5,0,0,0},
{32,1,0,9,0,0,0},
{58,1,0,5,0,0,0},
{59,1,0,4,0,0,0},
{66,1,0,13,0,0,0},
{67,1,0,14,0,0,0},
{68,1,0,15,0,0,0},
{69,1,0,16,0,0,0},
{70,1,0,2,0,0,0},
{114,1,0,17,0,0,0},
{45,1,0,9,0,0,0},
{75,1,0,17,0,0,0},
{46,1,0,7,0,0,0},
{47,1,0,0,0,0,0},
{48,1,0,5,0,0,0},
{27,1,0,7,0,0,0},
{28,1,0,8,0,0,0},
{57,1,0,2,0,0,0},
{54,1,0,1,0,0,0},
{54,1,0,5,0,0,0},
{54,1,0,4,0,0,0},
{55,1,0,13,0,0,0},
{55,1,0,14,0,0,0},
{55,1,0,15,0,0,0},
{55,1,0,16,0,0,0},
{56,1,0,13,0,0,0},
{56,1,0,14,0,0,0},
{56,1,0,15,0,0,0},
{56,1,0,16,0,0,0},
{51,1,0,6,0,0,0},
{79,1,0,17,0,0,0},
{80,1,0,18,0,0,0},
{8,1,0,5,0,0,0},
{9,1,0,1,0,0,0},
{10,1,0,1,0,0,0},
{14,1,0,3,0,0,0},
{13,1,0,6,0,0,0},
{16,1,0,3,0,0,0},
{15,1,0,6,0,0,0}
};

// XInput
struct XGamepad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
struct XState { DWORD packet; XGamepad pad; };
using XGetStateFn = DWORD(WINAPI*)(DWORD, XState*);
XGetStateFn g_xget = nullptr;

// XInput button bit -> EXboxControllerButton (original Xbox: White/Black are the bumpers).
struct Map { WORD bit; int id; };
const Map kMap[] = {
    {0x1000, 4},  {0x2000, 5},  {0x4000, 1},  {0x8000, 2},    // A B X Y
    {0x0100, 6},  {0x0200, 3},                                // LB = White, RB = Black
    {0x0040, 9},  {0x0080, 10},                               // stick clicks
    {0x0010, 11}, {0x0020, 12},                               // Start, Back
    {0x0001, 13}, {0x0002, 14}, {0x0004, 15}, {0x0008, 16},   // D-pad up/down/left/right
};
constexpr int kLeftTrigger = 7, kRightTrigger = 8;

struct Transition { int id; bool down; DWORD time; };
std::vector<Transition> g_queue;
bool g_down[17] = {};
float g_left[2] = {}, g_right[2] = {};
int g_pad = -1;
bool g_on = true;
std::unique_ptr<VtableSlotPatch> g_slot;
unsigned g_events = 0;

// Round (radial) dead zone with smooth rescaling: the stick direction is kept exactly, so
// diagonals do not snap to the axes, and the usable range starts at zero just outside the dead
// zone. Values near the gate edge saturate, because pads rarely reach full scale diagonally.
void Stick(SHORT sx, SHORT sy, float dead, float out[2]) {
    const float x = sx / 32767.0f, y = sy / 32767.0f;
    const float m = std::sqrt(x * x + y * y);
    if (m <= dead) { out[0] = out[1] = 0; return; }
    float k = (m - dead) / (0.95f - dead);
    if (k > 1) k = 1;
    out[0] = x / m * k;
    out[1] = -y / m * k;   // DirectInput convention the game expects: Y down positive
}

void Set(int id, bool down, DWORD t) {
    if (g_down[id] == down) return;
    g_down[id] = down;
    if (g_queue.size() < 256) g_queue.push_back({id, down, t});
}

struct Injected { int id; DWORD until; };
std::vector<Injected> g_injected;

// XInputGetState on an empty slot is expensive (it enumerates devices through cfgmgr32 each
// time: ~3-4% of the main thread at 400 fps). The connected slot is read every frame; empty
// slots are only searched at most twice a second.
// Slot 4 is a PlayStation controller read over HID (ps_pad). XInput pads come first, so a
// PlayStation pad that Steam Input already presents as an Xbox pad is not read twice.
constexpr int kPsSlot = 4;
bool ReadPs(XState* st) {
    PsPadState p;
    if (!PsPadRead(&p)) return false;
    st->packet = 0;
    st->pad = {p.buttons, p.lt, p.rt, p.lx, p.ly, p.rx, p.ry};
    return true;
}
int FindPad(XState* st) {
    static int last = -1;
    static DWORD lastScan = 0;
    if (last >= 0 && last < kPsSlot && g_xget((DWORD)last, st) == ERROR_SUCCESS) return last;
    const DWORD now = GetTickCount();
    if (last == kPsSlot) {
        // Look for an XInput pad now and then only; meanwhile the PlayStation pad drives.
        if (now - lastScan < 500 && ReadPs(st)) return last;
    } else if (last < 0 && lastScan && now - lastScan < 500) {
        return ReadPs(st) ? (last = kPsSlot) : -1;
    }
    lastScan = now;
    last = -1;
    for (DWORD i = 0; i < 4; ++i)
        if (g_xget(i, st) == ERROR_SUCCESS) {
            last = (int)i;
            break;
        }
    if (last < 0 && ReadPs(st)) last = kPsSlot;
    return last;
}

void Poll() {
    if (!g_xget) return;
    XState st{};
    const int pad = FindPad(&st);
    if (pad != g_pad) {
        if (pad == kPsSlot) FVE_LOG("gamepad: controller connected (%s)", PsPadName());
        else FVE_LOG("gamepad: %s", pad >= 0 ? "controller connected (XInput)" : "no controller");
        if (pad < 0) ResetWorldSeen();   // mouse returns when the controller goes away
        g_pad = pad;
    }
    // Controller mode: once a save is loaded with a controller connected, the game ignores the
    // mouse (its hover would steal the selection in the console screens).
    MouseQueue::Get().SetBlocked(g_on && pad >= 0 && WorldSeen());
    const DWORD t = GetTickCount();
    if (pad < 0 && g_injected.empty()) {
        for (int id = 1; id <= 16; ++id) Set(id, false, t);
        g_left[0] = g_left[1] = g_right[0] = g_right[1] = 0;
        return;
    }
    bool forced[17] = {};
    for (auto it = g_injected.begin(); it != g_injected.end();) {
        if (t < it->until) { forced[it->id] = true; ++it; } else it = g_injected.erase(it);
    }
    for (const Map& m : kMap) Set(m.id, (st.pad.buttons & m.bit) != 0 || forced[m.id], t);
    // Triggers are digital buttons on the Xbox scheme; hysteresis avoids chatter.
    Set(kLeftTrigger, forced[kLeftTrigger] || (g_down[kLeftTrigger] ? st.pad.lt > 60 : st.pad.lt > 90), t);
    Set(kRightTrigger, forced[kRightTrigger] || (g_down[kRightTrigger] ? st.pad.rt > 60 : st.pad.rt > 90), t);
    Stick(st.pad.lx, st.pad.ly, 0.24f, g_left);    // XInput's recommended dead zones
    Stick(st.pad.rx, st.pad.ry, 0.27f, g_right);
}

// ---- Modern right-stick camera ---------------------------------------------------------
// The console camera turns the view through the game's own right-stick handling, which eases
// in and out and feels sluggish and floaty today. While the hero is under player control (no
// menu, GUI or console screen up), the right stick instead drives the same free-look the PC
// mouse uses: a direct, frame-rate independent turn rate with a response curve, so small
// deflections aim finely and full deflection turns quickly. The game's right stick is centred
// meanwhile so the two never fight. In menus the stick goes to the game as before.
constexpr uint32_t kGuiManagerPtr = 0x013B8790;   // +0x2BE: in-game GUI open; [+0x32C]+0x34: menu/front end
constexpr float kYawRate = 1500.0f;               // mouse counts per second at full deflection
constexpr float kPitchRate = 900.0f;
constexpr float kCurve = 1.7f;
bool g_camActive = false;   // stays false while CameraFrame is unused

bool PlayerHasControl() {
    auto* gui = *reinterpret_cast<uint8_t**>(kGuiManagerPtr);
    auto* sub = gui ? *reinterpret_cast<uint8_t**>(gui + 0x32C) : nullptr;
    const bool world = WorldSeen(), xb = XboxUiOnScreen(), live = gui && gui[0x2BE], menu = sub && sub[0x34];
    return world && !xb && gui && !live && !menu;
}

[[maybe_unused]] void CameraFrame() {
    static LARGE_INTEGER freq{}, last{};
    static float accX = 0, accY = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    float dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.0f;
    last = now;
    if (dt > 0.1f) dt = 0.1f;
    g_camActive = g_on && g_pad >= 0 && PlayerHasControl();
    if (!g_camActive) { accX = accY = 0; return; }
    const float x = g_right[0], y = g_right[1];
    const float m = std::sqrt(x * x + y * y);
    if (m <= 0.0f) { accX = accY = 0; return; }
    const float k = std::pow(m > 1.0f ? 1.0f : m, kCurve) / m;   // curve on the magnitude, direction kept
    accX += x * k * kYawRate * dt;
    accY += y * k * kPitchRate * dt;
    const long dx = (long)accX, dy = (long)accY;
    accX -= dx;
    accY -= dy;
    if (dx || dy) MouseQueue::Get().InjectMotion(dx, dy);
}

// Adds the Xbox bindings to the profile's binding vectors once (they persist with the profile).
bool HasPadBindings(uint8_t* vec) {
    auto* b = *reinterpret_cast<Binding**>(vec);
    auto* e = *reinterpret_cast<Binding**>(vec + 4);
    for (auto* p = b; p && p < e; ++p)
        if (p->v[1] == 1) return true;
    return false;
}
void AppendPadBindings(uint8_t* vec) {
    using MallocFn = void*(__cdecl*)(size_t);
    using FreeFn = void(__cdecl*)(void*);
    auto*& first = *reinterpret_cast<Binding**>(vec);
    auto*& last = *reinterpret_cast<Binding**>(vec + 4);
    auto*& end = *reinterpret_cast<Binding**>(vec + 8);
    const size_t n = first ? (size_t)(last - first) : 0, m = sizeof(kXboxScheme) / sizeof(Binding);
    auto* mem = static_cast<Binding*>(reinterpret_cast<MallocFn>(kGameMalloc)((n + m) * sizeof(Binding)));
    if (!mem) return;
    if (n) memcpy(mem, first, n * sizeof(Binding));
    memcpy(mem + n, kXboxScheme, m * sizeof(Binding));
    if (first) reinterpret_cast<FreeFn>(kGameFree)(first);
    first = mem;
    last = mem + n + m;
    end = last;
}
// Bindings the PC needs on top of the console scheme. The console's Back opens its hero menus
// with OPEN_INVENTORY (2), which the PC player input never handles: the PC opens its inventory
// screen with TOGGLE_LIVE_GUI (72, the keyboard's inventory key). Back does that too.
const Binding kPcExtras[] = {
    {0, 0, 0, 0, 0, 0, 0},     // none at present (Back opens the console hero menus: ingame_pad.cpp)
};
bool HasBinding(uint8_t* vec, const Binding& want) {
    auto* b = *reinterpret_cast<Binding**>(vec);
    auto* e = *reinterpret_cast<Binding**>(vec + 4);
    for (auto* p = b; p && p < e; ++p)
        if (p->v[0] == want.v[0] && p->v[1] == want.v[1] && p->v[3] == want.v[3]) return true;
    return false;
}
void AppendBindings(uint8_t* vec, const Binding* add, size_t m) {
    using MallocFn = void*(__cdecl*)(size_t);
    using FreeFn = void(__cdecl*)(void*);
    auto*& first = *reinterpret_cast<Binding**>(vec);
    auto*& last = *reinterpret_cast<Binding**>(vec + 4);
    auto*& end = *reinterpret_cast<Binding**>(vec + 8);
    const size_t n = first ? (size_t)(last - first) : 0;
    auto* mem = static_cast<Binding*>(reinterpret_cast<MallocFn>(kGameMalloc)((n + m) * sizeof(Binding)));
    if (!mem) return;
    if (n) memcpy(mem, first, n * sizeof(Binding));
    memcpy(mem + n, add, m * sizeof(Binding));
    if (first) reinterpret_cast<FreeFn>(kGameFree)(first);
    first = mem;
    last = mem + n + m;
    end = last;
}
}  // namespace
// The console scheme definition (FABLE_XBOX_CONTROL_SCHEME, read by the controller HUD instead of
// the profile's bindings) gets the same PC extras.
void AddPcPadBindings(void* bindingVector) {
    auto* vec = static_cast<uint8_t*>(bindingVector);
    if (!vec || !*reinterpret_cast<void**>(vec)) return;
    for (const Binding& x : kPcExtras)
        if (x.v[0] && !HasBinding(vec, x)) {
            AppendBindings(vec, &x, 1);
            FVE_LOG("gamepad: action %d added on pad button %d (console scheme)", x.v[0], x.v[3]);
        }
}
namespace {
void EnsurePadBindings() {
    auto* mgr = *reinterpret_cast<uint8_t**>(kProfileMgrPtr);
    if (!mgr) return;
    for (uint32_t off : {0x54u, 0x60u}) {
        uint8_t* vec = mgr + off;
        if (!*reinterpret_cast<void**>(vec)) continue;   // not loaded yet; the game fills it lazily
        if (!HasPadBindings(vec)) {
            AppendPadBindings(vec);
            FVE_LOG("gamepad: added the Xbox control scheme to the profile (bindings +%02X)", off);
        }
        for (const Binding& x : kPcExtras)
            if (x.v[0] && !HasBinding(vec, x)) {
                AppendBindings(vec, &x, 1);
                FVE_LOG("gamepad: action %d added on pad button %d (bindings +%02X)", x.v[0], x.v[3], off);
            }
    }
}

using UpdateFn = bool(TC*)(void*);

// Replacement for CJoystickDX::Update (vtable slot +0x28): the same sequence as the original
// (0xAB6E40), with XInput as the source instead of DirectInput buffered data.
TC bool Update(uint8_t* joy) {
    if (!g_on || !g_xget) return reinterpret_cast<UpdateFn>(kOrigUpdate)(joy);
    Poll();
    EnsurePadBindings();
    alignas(16) uint8_t ev[0x80] = {};
    reinterpret_cast<void(TC*)(void*)>(kEventCtor)(ev);
    reinterpret_cast<void(TC*)(void*)>(kClear)(joy);
    void* engine = reinterpret_cast<void*(*)()>(kGetEngine)();
    const bool focus = reinterpret_cast<bool(TC*)(void*)>(kIsAppActive)(engine) &&
                       reinterpret_cast<bool(TC*)(void*)>(kHasFocusFlag)(engine);
    reinterpret_cast<void(TC*)(void*, int)>((*reinterpret_cast<uint32_t**>(joy))[0x40 / 4])(joy, focus ? 1 : 0);

    float* stick = reinterpret_cast<float*>(joy + 0xD18);   // left x,y, right x,y
    stick[0] = g_left[0];
    stick[1] = g_left[1];
    stick[2] = g_camActive ? 0.0f : g_right[0];   // the stick turns the camera through free-look instead
    stick[3] = g_camActive ? 0.0f : g_right[1];
    const float left[2] = {stick[0], stick[1]};
    for (const Transition& t : g_queue) {
        using ButtonFn = void(TC*)(void*, int, int, const float*, double);
        reinterpret_cast<ButtonFn>(t.down ? kSetButtonDown : kSetButtonUp)(ev, t.id, 0, left, (double)t.time);
        reinterpret_cast<void(TC*)(void*, void*)>(kAddEvent)(joy, ev);
        reinterpret_cast<void(TC*)(void*, void*)>(kProcessMaintained)(joy, ev);
        ++g_events;
    }
    g_queue.clear();
    // Stick events only while a controller is connected (plus one centred pair when it goes
    // away): a joystick reporting a centred right stick every frame took the camera from the
    // mouse, so mouse look stopped working with no controller plugged in.
    static bool stickLive = false;
    if (g_pad >= 0 || stickLive) {
        stickLive = g_pad >= 0;
        using StickFn = void(TC*)(void*, const float*, double);
        reinterpret_cast<StickFn>(kSetLeftStick)(ev, &stick[0], 0.0);
        reinterpret_cast<void(TC*)(void*, void*)>(kAddEvent)(joy, ev);
        reinterpret_cast<StickFn>(kSetRightStick)(ev, &stick[2], 0.0);
        reinterpret_cast<void(TC*)(void*, void*)>(kAddEvent)(joy, ev);
    }
    reinterpret_cast<void(TC*)(void*)>(kUpdateMaintainedPositions)(joy);
    reinterpret_cast<void(TC*)(void*)>(kAddMaintained)(joy);
    static DWORD lastLog = 0;
    if (g_events && GetTickCount() - lastLog > 10000) {
        lastLog = GetTickCount();
        FVE_LOG("gamepad: %u button events delivered to the game", g_events);
    }
    return true;
}

}  // namespace

bool GamepadPresentNow() {
    if (!g_xget) return false;
    XState st{};
    return FindPad(&st) >= 0;
}

void InstallGamepad() {
    auto& s = Settings::Get();
    const wchar_t* dlls[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
    for (auto* d : dlls)
        if (HMODULE m = LoadLibraryW(d))
            if ((g_xget = reinterpret_cast<XGetStateFn>(GetProcAddress(m, "XInputGetState")))) break;
    if (!g_xget || !ActiveProfile()) {
        FVE_LOG("gamepad: XInput not available - controller support off");
        s.SetAvailability(SettingId::Controller, 1, false, L"XInput is not available on this system");
        return;
    }
    g_slot = std::make_unique<VtableSlotPatch>("Gamepad/CJoystickDX::Update", kUpdateSlot, kOrigUpdate, (void*)&Update);
    if (!g_slot->Verify() || !g_slot->Enable()) {
        FVE_LOG("gamepad: joystick code not recognised - controller support unavailable");
        s.SetAvailability(SettingId::Controller, 1, false, L"Unsupported Fable.exe");
        return;
    }
    g_on = s.ActiveOn(SettingId::Controller);
    InstallPsPad();
    s.OnChange(SettingId::Controller, [](SettingId, int on) {
        g_on = on != 0;
        g_queue.clear();
        memset(g_down, 0, sizeof(g_down));
    });
    FVE_LOG("gamepad: installed (%s)", g_on ? "on" : "off");
}

void GamepadInject(int id, int ms) {
    if (id > 0 && id <= 16) g_injected.push_back({id, GetTickCount() + (DWORD)ms});
}

bool GamepadConnected() { return g_on && g_pad >= 0; }
bool GamepadPlayerHasControl() { return PlayerHasControl(); }
bool GamepadInMenu() {   // the in-game menu / GUI manager reports a menu open
    auto* gui = *reinterpret_cast<uint8_t**>(kGuiManagerPtr);
    auto* sub = gui ? *reinterpret_cast<uint8_t**>(gui + 0x32C) : nullptr;
    return sub && sub[0x34];
}
void GamepadRightStick(float out[2]) { out[0] = g_right[0]; out[1] = g_right[1]; }
void GamepadHideRightStick(bool hide) { g_camActive = hide; }

}  // namespace fve
extern "C" unsigned char fve_pad_in_use;
namespace fve {
void GamepadFrame() {
    fve_pad_in_use = GamepadConnected() ? 1 : 0;   // the console trade screen is used with a controller
    if (g_on && g_slot && g_slot->Enabled()) {
        Poll();
        // CameraFrame();   // mouse free-look camera: the game ignores it in controller mode (off)
    }
}

}  // namespace fve

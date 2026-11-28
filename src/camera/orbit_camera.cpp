// Modern controller camera.
//
// The console camera does not turn: the right stick steps between preset distances (up/down,
// PushUp/PushDownManualCameraList) or briefly looks around (left/right, PushLookAround), and the
// follow camera keeps swinging itself behind the hero. With "Controller Camera: Modern", while the
// player controls the hero with a controller, the camera the game renders is re-aimed around the
// hero instead:
//  - heading (yaw) is ours: the right stick turns it, nothing else moves it, so the camera stays
//    where it is left;
//  - elevation is the game's own plus an offset the right stick adds (clamped);
//  - the pivot is the point on the game camera's view ray level with the hero, and the distance
//    is the game's, so framing, zoom and collision distance stay the game's own.
// The hero moves relative to this view (CGameCameraManager::GetControlAngleXY returns our
// heading), and the game's own view-frustum tests pass while it is active, so nothing is culled
// at the edges of the turned view. The right stick is hidden from the game meanwhile.
#include "camera/orbit_camera.h"
#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"
#include "input/ingame_pad.h"
#include "settings/settings.h"

#include <windows.h>
#include <cmath>
#include <cstdint>
#include <cstring>

extern "C" void fve_orbit_on_set(int on);

namespace fve {
namespace {

#define TC __attribute__((thiscall))

constexpr float kPi = 3.14159265f;
constexpr float kYawRate = 200.0f * kPi / 180.0f;     // full deflection, radians / second
constexpr float kPitchRate = 110.0f * kPi / 180.0f;
constexpr float kMinPitch = -15.0f * kPi / 180.0f;   // camera elevation above the pivot
constexpr float kMaxPitch = 70.0f * kPi / 180.0f;

struct V3 { float x, y, z; };
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator*(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Norm(V3 a) {
    const float l = std::sqrt(Dot(a, a));
    return l > 1e-6f ? a * (1.0f / l) : V3{0, 0, 1};
}

// CCamera: +0x00 position, +0x0C up, +0x18 forward (z up; heading = atan2(fwd.x, fwd.y)).
V3& Pos(uint8_t* c) { return *reinterpret_cast<V3*>(c); }
V3& Up(uint8_t* c) { return *reinterpret_cast<V3*>(c + 0x0C); }
V3& Fwd(uint8_t* c) { return *reinterpret_cast<V3*>(c + 0x18); }

constexpr uint32_t kWorldPtr = 0x013B86A0;
constexpr uint32_t kPlayerOf = 0x00449960;       // thiscall(world+0x1C obj) -> player
constexpr uint32_t kCreatureOf = 0x00487B70;     // thiscall(player) -> creature (GetPItem(+0x34))
constexpr uint32_t kIsScriptedCamera = 0x00697AE0;  // CGameCameraManager

bool g_active = false;
float g_yaw = 0;
DWORD g_lastActive = 0;
// Why the camera last let go: a menu / pause (keep the player's view when play resumes on the
// same spot) or anything else (cutscene, scripted camera, setting off: start from the game's view).
bool g_pausedByMenu = false;
float g_lastPitch = 0;          // absolute pitch last shown
float g_pitch = 0;              // the player's pitch (absolute)
bool g_settling = false;
DWORD g_settleSince = 0, g_settleStart = 0;
float g_prevRawD = 0, g_biasD = 0, g_biasH = 0;
DWORD g_resumedAt = 0;          // after a menu: ease back to the game's distance/height slowly
float g_dist = 0, g_lookH = 0;   // smoothed orbit distance and look height (kept across a menu)
float g_lastPos[3], g_lastFwd[3], g_lastUp[3];
bool g_haveLast = false;
float g_pausedX = 0, g_pausedY = 0, g_pausedZ = 0;
int g_logged = 0;

uint8_t* g_heroObj = nullptr;

bool HeroPos(V3* out) {
    auto* world = *reinterpret_cast<uint8_t**>(kWorldPtr);
    if (!world) return false;
    void* obj = *reinterpret_cast<void**>(world + 0x1C);
    if (!obj) return false;
    void* player = reinterpret_cast<void*(TC*)(void*)>(kPlayerOf)(obj);
    if (!player) return false;
    void* hero = reinterpret_cast<void*(TC*)(void*)>(kCreatureOf)(player);
    if (!hero) return false;
    g_heroObj = static_cast<uint8_t*>(hero);
    // Retail CThing +0x60 = PhysicsTC (decomp lists +0x70; retail is 0x10 smaller); CTCPhysicsBase +0x0C = Position.
    if (IsBadReadPtr(hero, 0x74)) return false;
    auto* phys = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(hero) + 0x60);
    if (!phys || IsBadReadPtr(phys + 0x0C, 12)) return false;
    *out = *reinterpret_cast<const V3*>(phys + 0x0C);
    return std::fabs(out->x) < 1e6f && std::fabs(out->y) < 1e6f && std::fabs(out->z) < 1e5f &&
           (out->x != 0.0f || out->y != 0.0f);
}

float Dt() {
    static LARGE_INTEGER f{}, last{};
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    float dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)f.QuadPart : 0.0f;
    last = now;
    return dt > 0.1f ? 0.1f : dt;
}

// Response curve on the stick magnitude (direction kept).
void Curve(float& x, float& y) {
    const float m = std::sqrt(x * x + y * y);
    if (m < 1e-4f) { x = y = 0; return; }
    const float k = std::pow(m > 1.0f ? 1.0f : m, 1.6f) / m;
    x *= k;
    y *= k;
}

}  // namespace

bool OrbitCameraActive() { return g_active; }

void OrbitCameraApply(void* cameraOut, void* manager, float t) {
    const float dt = Dt();
    auto* c = static_cast<uint8_t*>(cameraOut);
    const bool setting = Settings::Get().ActiveNumber(SettingId::ControllerCamera) == 1;
    const bool pad = GamepadConnected();
    const bool control = GamepadPlayerHasControl();
    bool want = setting && pad && control;
    bool scripted = false;
    if (want && manager) scripted = reinterpret_cast<bool(TC*)(void*)>(kIsScriptedCamera)(manager);
    want = want && !scripted;
    V3 hero{};
    bool heroOk = false;
    if (want) want = heroOk = HeroPos(&hero);
    if (heroOk) {
        // The hero's physics position steps once per world frame while the render camera is
        // interpolated between world frames (old + (current - old) * t, as 0x6978D0 does).
        // Interpolate the hero the same way, or the orbit pivot judders while walking.
        // Time-based: whenever the stored position changes, glide from the previous value to the
        // new one over one measured update interval (independent of the game's own t).
        static V3 last{}, prev{};
        static bool have = false;
        static LARGE_INTEGER freq{}, changedAt{};
        static double period = 1.0 / 30.0;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
        if (!have || Dot(hero - last, hero - last) > 25.0f * 25.0f) {
            prev = last = hero;
            have = true;
            changedAt = now;
        } else if (hero.x != last.x || hero.y != last.y || hero.z != last.z) {
            const double gap = (double)(now.QuadPart - changedAt.QuadPart) / (double)freq.QuadPart;
            if (gap > 0.005 && gap < 0.2) period += (gap - period) * 0.2;
            // start the glide from where the camera currently is, not from the old sample
            const double since = gap;
            const float k0 = (float)(since / period > 1.0 ? 1.0 : since / period);
            prev = prev + (last - prev) * k0;
            last = hero;
            changedAt = now;
        }
        const double since = (double)(now.QuadPart - changedAt.QuadPart) / (double)freq.QuadPart;
        const float k = (float)(since / period > 1.0 ? 1.0 : since / period);
        hero = prev + (last - prev) * k;
    }
    const V3 p = Pos(c), f = Norm(Fwd(c));
    float dist = 0;
    V3 pivot{};
    if (heroOk) {
        dist = Dot(hero - p, f);   // along the view ray, level with the hero
        // Smooth the distance so the game camera's own follow motion can't pump it. The orbit
        // follows the game camera's distance and look height plus an offset; after a menu the
        // game camera re-settles behind the hero, so ours holds still until the game's has
        // settled, then keeps following it from where the player's view was.
        float& smooth = g_dist;
        float& lookH = g_lookH;
        const float rawD = dist;
        const float h = (p + f * rawD).z - hero.z;
        // Near doors and corners the game camera can swing in front of the hero or very close
        // to it for a few frames (rawD out of range). Those frames are ignored: the orbit keeps
        // its last distance and height. (Letting go instead showed the game camera for a frame
        // and re-engaged - the jerks seen walking through doors and round corners.)
        const bool valid = rawD > 1.0f && rawD < 40.0f;
        const bool resuming = !g_active && g_pausedByMenu && smooth > 1.0f;
        const DWORD nowMs = GetTickCount();
        if (resuming) {
            g_settling = true;
            g_settleSince = g_settleStart = nowMs;
            g_prevRawD = rawD;
        } else if (!g_active) {
            smooth = rawD;
            lookH = h;
            g_biasD = g_biasH = 0;
            g_settling = false;
        } else if (g_settling) {
            if (valid) {
                if (std::fabs(rawD - g_prevRawD) > 0.02f) g_settleSince = nowMs;
                g_prevRawD = rawD;
            }
            if (valid && (nowMs - g_settleSince > 400 || nowMs - g_settleStart > 4000)) {
                g_biasD = smooth - rawD;
                g_biasH = lookH - h;
                g_settling = false;
            }
        } else if (valid) {
            smooth += (rawD + g_biasD - smooth) * (1.0f - std::exp(-dt / 0.15f));
            lookH += (h + g_biasH - lookH) * (1.0f - std::exp(-dt / 0.3f));
        } else {
            static int n = 0;
            if (n++ < 20) FVE_LOG("camera: game camera distance %.2f ignored (kept %.2f)", rawD, smooth);
        }
        if (valid || g_active || resuming || g_settling) dist = smooth;
        want = dist > 1.0f && dist < 40.0f;
        pivot = {hero.x, hero.y, hero.z + lookH};
    }
    // An in-game menu (pause, inventory, ...) is open: keep showing the view the player had,
    // so neither opening nor closing it moves the camera.
    // The menu's closing fade still runs without player control after the menu flags clear;
    // keep holding the view through it (up to 1.5 s) instead of showing the game camera.
    static DWORD menuSeenAt = 0;
    const bool menuNow = !want && setting && pad && !control && (GamepadInMenu() || IngameMenuOpen() != 0);
    if (menuNow) menuSeenAt = GetTickCount();
    const bool closing = g_pausedByMenu && GetTickCount() - menuSeenAt < 1500;
    if (!want && setting && pad && !control && g_haveLast && (g_active || g_pausedByMenu) && (menuNow || closing)) {
        if (g_active) {
            V3 at{};
            g_pausedByMenu = HeroPos(&at);
            static int n = 0;
            if (n++ < 10) FVE_LOG("camera: menu opened - holding the view (%d)", g_pausedByMenu);
            if (g_pausedByMenu) g_pausedX = at.x, g_pausedY = at.y, g_pausedZ = at.z;
            GamepadHideRightStick(false);
            g_active = false;
            fve_orbit_on_set(0);
        }
        if (g_pausedByMenu) {
            Pos(c) = {g_lastPos[0], g_lastPos[1], g_lastPos[2]};
            Fwd(c) = {g_lastFwd[0], g_lastFwd[1], g_lastFwd[2]};
            Up(c) = {g_lastUp[0], g_lastUp[1], g_lastUp[2]};
        }
        return;
    }
    if (!want) {
        if (g_active) {
            static int n = 0;
            if (n++ < 30)
                FVE_LOG("camera: let go (setting %d pad %d control %d scripted %d hero %d dist %.2f)", setting, pad,
                        control, scripted, heroOk, dist);
            const bool menu = setting && pad && !control && !scripted;
            V3 at{};
            g_pausedByMenu = menu && HeroPos(&at);
            if (g_pausedByMenu) g_pausedX = at.x, g_pausedY = at.y, g_pausedZ = at.z;
        } else if (scripted || !setting || !pad) {
            g_pausedByMenu = false;   // a cutscene / scripted camera ran while we were off
        }
        if (g_active) GamepadHideRightStick(false);
        g_active = false;
        fve_orbit_on_set(0);
        return;
    }
    const float gameYaw = std::atan2(f.x, f.y);
    const float gamePitch = std::asin(-f.z < -1 ? -1 : (-f.z > 1 ? 1 : -f.z));   // elevation of the camera
    if (!g_active) {
        const float dx = hero.x - g_pausedX, dy = hero.y - g_pausedY, dz = hero.z - g_pausedZ;
        const bool resume = g_pausedByMenu && dx * dx + dy * dy + dz * dz < 4.0f * 4.0f;
        g_pausedByMenu = false;
        if (resume) {   // carry on with the exact view the player had before the menu
            g_pitch = g_lastPitch;
            g_resumedAt = GetTickCount();
            static int n = 0;
            if (n++ < 10) FVE_LOG("camera: menu closed - kept the view (yaw %.2f pitch %.2f distance %.1f)", g_yaw, g_lastPitch, g_dist);
        }
        if (!resume && GetTickCount() - g_lastActive > 600) {   // a fresh start: begin from the game's view
            g_yaw = gameYaw;
            g_pitch = gamePitch;
        }
        GamepadHideRightStick(true);
        if (g_logged++ < 20) FVE_LOG("camera: modern controller camera engaged (distance %.1f)", dist);
    }
    g_active = true;
    g_lastActive = GetTickCount();
    fve_orbit_on_set(1);

    float s[2];
    GamepadRightStick(s);
    Curve(s[0], s[1]);
    g_yaw += s[0] * kYawRate * dt;
    if (g_yaw > kPi) g_yaw -= 2 * kPi;
    if (g_yaw < -kPi) g_yaw += 2 * kPi;
    g_pitch += s[1] * kPitchRate * dt;   // stick up (negative) lowers the camera: look up
    if (g_pitch < kMinPitch) g_pitch = kMinPitch;
    if (g_pitch > kMaxPitch) g_pitch = kMaxPitch;
    const float pitch = g_pitch;

    g_lastPitch = pitch;
    const float cp = std::cos(pitch);
    const V3 nf{cp * std::sin(g_yaw), cp * std::cos(g_yaw), -std::sin(pitch)};
    const V3 z{0, 0, 1};
    Pos(c) = pivot - nf * dist;
    Fwd(c) = nf;
    Up(c) = Norm(z - nf * Dot(nf, z));
    const V3 lp = Pos(c), lf = Fwd(c), lu = Up(c);
    g_lastPos[0] = lp.x, g_lastPos[1] = lp.y, g_lastPos[2] = lp.z;
    g_lastFwd[0] = lf.x, g_lastFwd[1] = lf.y, g_lastFwd[2] = lf.z;
    g_lastUp[0] = lu.x, g_lastUp[1] = lu.y, g_lastUp[2] = lu.z;
    g_haveLast = true;
}

}  // namespace fve

// CGameCameraManager::GetControlAngleXY (0x697700: fld [ecx+0xB8]; ret) - turns, [0, 1).
extern "C" float fve_orbit_control_angle(float game) {
    if (!fve::g_active) return game;
    float t = fve::g_yaw / (2 * fve::kPi);
    t -= std::floor(t);
    return t;
}
extern "C" int fve_orbit_active() { return fve::g_active ? 1 : 0; }
extern "C" void fve_orbit_ctrl_thunk();
extern "C" void fve_orbit_frustum1();
extern "C" void fve_orbit_frustum2();
extern "C" void fve_orbit_frustum3();
__asm__(".globl _fve_orbit_ctrl_thunk\n_fve_orbit_ctrl_thunk:\n"
        "  pushl 0xB8(%ecx)\n  call _fve_orbit_control_angle\n  addl $4, %esp\n  ret\n"
        // IsPosInViewingFrustrum (ret 4), Is2DAreaInViewingFrustrum / IsVolumeInViewingFrustrum
        // (ret 8): always visible while the modern camera is turned.
        ".globl _fve_orbit_frustum1\n_fve_orbit_frustum1:\n"
        "  cmpb $0, _fve_orbit_on\n  je 1f\n  movb $1, %al\n  ret $4\n"
        "1:\n  pushl %esi\n  movl %ecx, %esi\n  pushl %edi\n  movl 0x98(%esi), %edi\n  pushl $0x00697F5A\n  ret\n"
        ".globl _fve_orbit_frustum2\n_fve_orbit_frustum2:\n"
        "  cmpb $0, _fve_orbit_on\n  je 1f\n  movb $1, %al\n  ret $8\n"
        "1:\n  subl $0x80, %esp\n  pushl $0x00697F86\n  ret\n"
        ".globl _fve_orbit_frustum3\n_fve_orbit_frustum3:\n"
        "  cmpb $0, _fve_orbit_on\n  je 1f\n  movb $1, %al\n  ret $8\n"
        "1:\n  subl $0x58, %esp\n  pushl %edi\n  movl %ecx, %edi\n  pushl $0x00698176\n  ret\n");
extern "C" { unsigned char fve_orbit_on = 0; }

extern "C" void fve_orbit_on_set(int on) { fve_orbit_on = on ? 1 : 0; }

namespace fve {

void InstallOrbitCamera() {
    struct { uint32_t at; const char* orig; uint32_t len; void (*t)(); } p[] = {
        {0x00697700, "\xD9\x81\xB8\x00\x00\x00\xC3", 7, &fve_orbit_ctrl_thunk},
        {0x00697F50, "\x56\x8B\xF1\x57\x8B\xBE\x98\x00\x00\x00", 10, &fve_orbit_frustum1},
        {0x00697F80, "\x81\xEC\x80\x00\x00\x00", 6, &fve_orbit_frustum2},
        {0x00698170, "\x83\xEC\x58\x57\x8B\xF9", 6, &fve_orbit_frustum3},
    };
    int ok = 0;
    for (auto& e : p) {
        if (!BytesEqual(e.at, e.orig, e.len)) continue;
        uint8_t c[16];
        memset(c, 0x90, sizeof(c));
        c[0] = 0xE9;
        const int32_t rel = (int32_t)((uint32_t)e.t - (e.at + 5));
        memcpy(c + 1, &rel, 4);
        if (WriteCode(e.at, c, e.len)) ++ok;
    }
    FVE_LOG("camera: modern controller camera hooks %d/4", ok);
}
}  // namespace fve

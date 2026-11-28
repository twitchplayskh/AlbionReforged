#include "input/smooth_cursor.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "hooks/patch.h"
#include "input/dinput_hook.h"
#include "settings/settings.h"
#include "timing/frame_timing.h"

#include <cmath>
#include <cstdint>
#include <memory>

namespace fve {
namespace {

struct Vec2 { float x, y; };

using ProcessEventFn = void(__attribute__((thiscall))*)(void* observer, int ev);
using ChangePositionFn = void(__attribute__((thiscall))*)(void* comp, const Vec2* pos, float duration, int flags);

const GameProfile* P = nullptr;
ProcessEventFn OrigProcessEvent = nullptr;
std::unique_ptr<VtableSlotPatch> g_slot;

// State
void* g_cursor = nullptr;      // primary CMouseCursor* we are tracking
Vec2 g_auth{};                 // authoritative (game) position
Vec2 g_written{};              // position we last displayed
bool g_offsetApplied = false;
bool g_inSynthetic = false;
double g_lastEventTime = -100, g_lastUpdate = 0;
float g_gainX = 0, g_gainY = 0;     // event units per mouse count, 0 = not calibrated yet
unsigned g_calibrations = 0;
unsigned long long g_predictedFrames = 0, g_ticks = 0;
double g_lastLog = 0;

uint8_t* Manager() {
    return *reinterpret_cast<uint8_t**>(P->FrontEndManager_instancePtr);
}
void* CursorOf(uint8_t* mgr) { return mgr ? *reinterpret_cast<void**>(mgr + P->frontEndMgr_cursorOffset) : nullptr; }
Vec2& PosOf(void* cursor) { return *reinterpret_cast<Vec2*>(reinterpret_cast<uint8_t*>(cursor) + P->MouseCursor_positionOffset); }
Vec2& MgrDelta(uint8_t* mgr) { return *reinterpret_cast<Vec2*>(mgr + P->frontEndMgr_mouseDeltaOffset); }
void* ObserverOf(void* cursor) { return reinterpret_cast<uint8_t*>(cursor) + 4; }

void SetPosition(void* cursor, const Vec2& p) {
    auto vtbl = *reinterpret_cast<uint32_t**>(cursor);
    auto fn = reinterpret_cast<ChangePositionFn>(vtbl[P->Component_ChangePosition_slot / 4]);
    fn(cursor, &p, 0.0f, 0);
}

bool Active() {
    auto& s = Settings::Get();
    return s.ActiveOn(SettingId::SmoothMenuCursor) && s.IsAvailable(SettingId::SmoothMenuCursor, 1);
}

void Calibrate(float eventDelta, long counts, float& gain) {
    if (std::labs(counts) < 3 || std::fabs(eventDelta) < 1e-3f) return;
    const float g = eventDelta / (float)counts;
    if (!(g > 0.0f && g < 100.0f)) return;              // sign must agree; reject nonsense
    gain = gain == 0 ? g : gain + (g - gain) * 0.25f;
    ++g_calibrations;
}

// Hooked CMouseCursor::ProcessEvent (observer sub-object, slot 1).
__attribute__((thiscall)) void Hook_ProcessEvent(void* observer, int ev) {
    if (ev != (int)P->eventMouseMove || g_inSynthetic) {
        OrigProcessEvent(observer, ev);
        return;
    }
    void* cursor = reinterpret_cast<uint8_t*>(observer) - 4;
    uint8_t* mgr = Manager();
    const bool track = Active() && mgr && CursorOf(mgr) == cursor;
    if (track) {
        // Undo our visual offset so the game moves the cursor from where it logically was.
        if (g_cursor == cursor && g_offsetApplied) SetPosition(cursor, g_auth);
        const Vec2 d = MgrDelta(mgr);
        const MouseMotion used = MouseQueue::Get().TakeConsumed();
        Calibrate(d.x, used.x, g_gainX);
        Calibrate(d.y, used.y, g_gainY);
        g_lastEventTime = QpcSeconds();
        ++g_ticks;
    }
    OrigProcessEvent(observer, ev);
    if (track) {
        g_cursor = cursor;
        g_auth = g_written = PosOf(cursor);
        g_offsetApplied = false;
    }
}

}  // namespace

void InstallSmoothCursor() {
    P = ActiveProfile();
    auto& s = Settings::Get();
    if (!P) return;
    g_slot = std::make_unique<VtableSlotPatch>("SmoothMenuCursor/CMouseCursor::ProcessEvent",
                                               P->MouseCursor_observerVtbl + 4, P->MouseCursor_ProcessEvent,
                                               (void*)&Hook_ProcessEvent);
    OrigProcessEvent = reinterpret_cast<ProcessEventFn>(P->MouseCursor_ProcessEvent);
    if (!g_slot->Verify() || *reinterpret_cast<uint32_t*>(P->MouseCursor_vtbl + P->Component_ChangePosition_slot) !=
                                 0x0052E9C0u) {
        s.SetAvailability(SettingId::SmoothMenuCursor, 1, false, L"Unsupported Fable.exe: cursor code not recognised");
        FVE_LOG("cursor: CMouseCursor vtable not recognised - Smooth Menu Cursor unavailable");
        return;
    }
    // The hook only observes and restores state, so it stays installed; the setting decides
    // whether frames are predicted. Turning the feature off is therefore immediate and exact.
    g_slot->Enable();
    MouseQueue::Get().SetQueueing(Active());
    s.OnChange(SettingId::SmoothMenuCursor, [](SettingId, int on) {
        MouseQueue::Get().SetQueueing(on != 0);
        if (!on && g_cursor && g_offsetApplied) {
            uint8_t* mgr = Manager();
            if (mgr && CursorOf(mgr) == g_cursor) SetPosition(g_cursor, g_auth);
            g_offsetApplied = false;
        }
    });
}

void SmoothCursorFrame() {
    if (!P || !g_slot || !g_slot->Enabled() || !Active()) return;
    const double now = QpcSeconds();
    const int hz = Settings::Get().ActiveNumber(SettingId::UiRefreshRate);
    if (hz > 0 && now - g_lastUpdate < 1.0 / hz - 0.0002) return;
    g_lastUpdate = now;

    MouseQueue::Get().PollDevice();
    uint8_t* mgr = Manager();
    void* cursor = CursorOf(mgr);
    // Only while a menu is actually feeding the cursor mouse events (in-world mouse look
    // does not), and only once the gain is known.
    if (!cursor || cursor != g_cursor || now - g_lastEventTime > 1.0 || g_gainX == 0 || g_gainY == 0) return;

    Vec2& pos = PosOf(cursor);
    if (pos.x != g_written.x || pos.y != g_written.y) {   // moved by someone else: resync
        g_auth = pos;
        g_offsetApplied = false;
    }
    const MouseMotion pend = MouseQueue::Get().Pending();
    const Vec2 offset{pend.x * g_gainX, pend.y * g_gainY};

    // Put the cursor at the authoritative point, then let the game's own move/clamp code
    // apply our offset (identical maths to a real event), then restore the shared delta.
    if (g_offsetApplied) SetPosition(cursor, g_auth);
    if (offset.x != 0 || offset.y != 0) {
        const Vec2 savedDelta = MgrDelta(mgr);
        MgrDelta(mgr) = offset;
        g_inSynthetic = true;
        OrigProcessEvent(ObserverOf(cursor), (int)P->eventMouseMove);
        g_inSynthetic = false;
        MgrDelta(mgr) = savedDelta;
        g_offsetApplied = true;
        ++g_predictedFrames;
    } else {
        g_offsetApplied = false;
    }
    g_written = PosOf(cursor);

    if (now - g_lastLog > 10.0) {
        g_lastLog = now;
        FVE_LOG("cursor: smooth frames=%llu worldTicks=%llu gain=(%.4f,%.4f) calibrations=%u rate<=%dHz",
                g_predictedFrames, g_ticks, g_gainX, g_gainY, g_calibrations, hz);
    }
}

}  // namespace fve

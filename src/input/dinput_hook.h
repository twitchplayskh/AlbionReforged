// DirectInput mouse interception.
//
// Fable's in-game GUI reads the mouse only inside the 15 Hz world update
// (CMainGameComponent::Update -> GetInputs -> CMouseDX::Update -> GetDeviceData). To move the
// menu cursor every rendered frame without changing that logic, the system mouse device is
// wrapped: while Smooth Menu Cursor is on, buffered records are drained from the real
// device every frame into a queue, and the game's own GetDeviceData calls are served from
// that queue unchanged (same records, same order). The queue lets the cursor module see
// motion the game has not consumed yet. With the feature off the wrapper is a pass-through.
#pragma once
#include <cstdint>

namespace fve {

void InstallDirectInputHook();   // DllMain: IAT patch of DINPUT8!DirectInput8Create
void EnsureDirectInputHook();    // later re-check (if the loader re-snapped the IAT)

struct MouseMotion {
    long x = 0, y = 0;
};

class MouseQueue {
public:
    static MouseQueue& Get();
    bool HaveMouse() const;
    void PollDevice();                    // drain device into the queue (render thread)
    MouseMotion Pending() const;          // motion queued but not yet read by the game
    MouseMotion TakeConsumed();           // motion handed to the game since the last call
    void SetQueueing(bool on);            // off = pure pass-through
    bool Queueing() const;
    long TakeWheel();
    void SetBlocked(bool on);             // controller mode: the game sees no mouse input
    bool Blocked() const;
    // Controller camera: synthetic mouse motion handed to the game (also while blocked).
    void InjectMotion(long dx, long dy);                     // wheel motion handed to the game since the last call (120 per notch)
};

}  // namespace fve

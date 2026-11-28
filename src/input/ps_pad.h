// PlayStation controllers (DualSense, DualSense Edge, DualShock 4) read directly over HID,
// USB or Bluetooth, without Steam Input or DS4Windows. A background thread reads the pad's
// input reports; the game thread takes the latest state in XInput's layout, so the rest of the
// controller support treats it like an Xbox pad (Cross = A, Circle = B, Square = X,
// Triangle = Y, L1/R1 = bumpers, Options = Start, Create/Share or a touchpad click = Back).
#pragma once
#include <windows.h>

namespace fve {

struct PsPadState {
    WORD buttons;   // XInput button bits
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;   // XInput convention: y up positive
};

void InstallPsPad();
// Latest state; false when no PlayStation controller is connected.
bool PsPadRead(PsPadState* out);
const char* PsPadName();   // e.g. "DualSense (Bluetooth)"

}  // namespace fve

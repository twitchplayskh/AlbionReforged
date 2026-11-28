#pragma once
namespace fve {
void InstallFrontendPad();
// Front-end mouse pointer position in menu coordinates; false if it is not being drawn.
bool FrontEndCursor(float* x, float* y);
// Once a frame: the title screen's prompt follows whether a controller is connected.
void FrontEndPadFrame();
}

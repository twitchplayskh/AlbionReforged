// Original Xbox interface support: the console screens (UI_* definitions, laid out for 640x480)
// are built in-game when the controller is used, but their top components carry no
// "relative" flags, so they draw at raw 640x480 pixel size in the corner of the screen.
// This module makes the game treat those anchors as relative and converts their coordinates
// with one uniform scale, centred (4:3 pillarbox) the way the console showed them.
#pragma once
namespace fve {
void InstallXboxUi();
void XboxUiEnable(bool on);
bool XboxUiEnabled();
void XboxUiStats();
void XboxUiRelax(bool on);
// While a console screen is on show: the 4:3 frame it is laid out in, as fractions of the
// screen width. The console screens extend past 640 wide (cut off by a 4:3 TV), so everything
// drawn to the screen is clipped to this frame, as on a 4:3 display.
bool XboxUiClip(float* left, float* right);
bool XboxUiOnScreen();   // a console screen was laid out in the last 200 ms
}

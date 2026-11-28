// Xbox controller support. Fable's PC build still contains the Xbox pad input path
// (CJoystickDX, Xbox pad event types, FABLE_XBOX_CONTROL_SCHEME) but reads controllers through
// an old DirectInput mapping that scrambles a modern pad, and PC profiles never load the Xbox
// bindings. This module replaces CJoystickDX::Update so the game's own pad events are built
// from XInput, and adds the shipped Xbox bindings to the profile.
#pragma once
namespace fve {
void InstallGamepad();
void GamepadFrame();
bool GamepadConnected();
bool GamepadPresentNow();   // asks XInput directly (usable before the first poll)
bool GamepadPlayerHasControl();
bool GamepadInMenu();             // an in-game menu (pause, inventory, ...) is open   // in the world, no menu / GUI / console screen up
void GamepadRightStick(float out[2]);   // x right +, y down +
void GamepadHideRightStick(bool hide);   // the game sees a centred right stick   // an XInput controller is present
void AddPcPadBindings(void* bindingVector);   // PC-only pad bindings (Back opens the inventory)
void GamepadInject(int buttonId, int holdMs);   // developer probe: synthetic press   // per presented frame: sample the pad so short presses are never lost
}

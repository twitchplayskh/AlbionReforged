// The console (Xbox) in-game HUD while a controller is connected.
//
// Fable's PC build still ships the Xbox HUD: the Xbox ability-button and quick-access draw
// classes (the PC ones derive from them) and the PLAYER_GUI_DEFAULT layout def. With a pad
// connected the player GUI gets Xbox draw objects and that layout, the player's control scheme
// takes its ability / quick-access / context buttons from the pad bindings only, and the d-pad
// shows (and uses) either the quick-access items or the context actions, cross-fading between
// them as the console game did. Disconnecting the pad switches everything back.
//
// Approach and game facts learned from AlbionSecrets' FableControllerSupport
// (https://github.com/AlbionSecrets/FableControllerSupport); this is an independent
// implementation using call-site and code patches with verified original bytes.
#pragma once
namespace fve {
void InstallXboxHud();
}

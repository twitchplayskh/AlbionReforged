// Controller navigation for the in-game PC screens that only respond to the mouse:
// OK and Yes/No pop-ups, the save/load confirmation (Apply/Cancel), the quest-failed /
// hero-died screen (Respawn/Quit), the pause menu's root list, the Options sub-menus
// (rows plus Apply / Cancel / Restore Defaults), hotbar and spell-bar assignment, and boasting.
//
// Approach and game facts learned from AlbionSecrets' FableControllerSupport
// (https://github.com/AlbionSecrets/FableControllerSupport); this is an independent
// implementation using this mod's patch framework (vtable slots, no inline hooks).
#pragma once
namespace fve {
void InstallIngamePad();
void IngamePadFrame();
int IngameMenuOpen();
void* PlayerComponent(int type);   // a thing component of the main player's creature, or null      // in-game menu screen open (0 = none)   // per presented frame: keeps the pad's highlight on the pop-up buttons
}

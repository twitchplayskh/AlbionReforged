// The controller pause menu without the console's Xbox Live entry.
//
// CTCInGameMenu::OpenInGameMenuPC (0x4830A1) builds the console pause menu from game.bin's
// UI_LIST_PAUSE_MENU (Return / Save / Load / Options / Audio Options / Xbox Live / Help / Quit) and
// initialises it (list vtable +0xAC at 0x484ED2). Just before that initialisation the Xbox Live
// entry, whose actions do nothing on the PC, is taken out of the list's selectable entries and
// hidden, so the menu reads Return ... Audio Options, Help, Quit.
#include "ui/pause_menu.h"

#include <cstdint>
#include <cstring>

#include "common/log.h"
#include "hooks/patch.h"
#include "ui/nui.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))
constexpr uint32_t kInitialiseSite = 0x00484ED2;   // call dword ptr [eax+0xAC] (6 bytes)

TC void PauseListInitialise(nui::Component* list) {
    if (nui::Available() && nui::Name(list) == "UI_LIST_PAUSE_MENU") {
        nui::Component* live = nui::FindChild(list, "UI_MENU_ENTRY_XLIVE");
        static int logged = 0;
        const bool removed = live && nui::TakeOutOfEntries(list, live);
        if (logged++ < 1) FVE_LOG("pause-menu: Xbox Live entry %s", removed ? "removed" : "not found");
    }
    nui::Initialise(list);
}

}  // namespace

void InstallPauseMenu() {
    const uint8_t site[] = {0xFF, 0x90, 0xAC, 0x00, 0x00, 0x00};
    bool ok = false;
    if (BytesEqual(kInitialiseSite, site, sizeof(site))) {
        uint8_t c[6] = {0xE8, 0, 0, 0, 0, 0x90};
        const int32_t rel = (int32_t)((uint32_t)&PauseListInitialise - (kInitialiseSite + 5));
        memcpy(c + 1, &rel, 4);
        ok = WriteCode(kInitialiseSite, c, sizeof(c));
    }
    FVE_LOG("pause-menu: %s", ok ? "installed" : "NOT installed (code not recognised)");
}

}  // namespace fve

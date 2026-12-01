// The Hero Guild's quest board ("Available Quests" over the world map) in its console version
// while a controller is in use.
//
// The quest-card screen (thing component 0x17, vtable 0x12585B4) keeps both builders in the PC
// executable: the console OpenInventory / CloseInventory (slots 0x78 / 0x7C, 0x622A00 / 0x621C80:
// UI_QUESTS_SELECTION_MENU, ConstructQuestList) and the PC ones written for the mouse (slots
// 0x158 / 0x15C, 0x6224C0 / 0x621720: PC_QUESTS_SELECTION_MENU, ConstructQuestListPC). The player
// mode that shows the board (ResetModes 0x6351D7 / 0x635274) calls the PC pair. The console list
// builder is the one the console hero menus already use on the PC.
//
// The PC slots are replaced by a choice made when the board opens; its close follows the choice.
//
// The map / Cullis Gate teleport screen (World Cullis Gates) opens through one call in its
// OpenInventory (0x6116E0, at 0x611817) to the PC builder 0x60EEB0 (this, 0, 0), which returns the
// menu. The console builder 0x60C900 (this, 0, 0, 0: UI_LIST_TELEPORT, UI_WORLD_MAP, the console
// mini map) returns the same menu and is called that way by the Xbox OpenInventory; the PC still
// uses it for StartTeleporting. That call is chosen per opening; the mouse pointer the PC adds
// first stays, so the screen's component list keeps its PC order.
#include "ui/quest_board.h"

#include <cstdint>
#include <memory>

#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"
#include "settings/settings.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))

constexpr uint32_t kSlotOpenPC = 0x0125870C, kOpenPC = 0x006224C0, kOpenConsole = 0x00622A00;
constexpr uint32_t kSlotClosePC = 0x01258710, kClosePC = 0x00621720, kCloseConsole = 0x00621C80;

std::unique_ptr<VtableSlotPatch> g_open, g_close;
bool g_console = false;

constexpr uint32_t kMapBuildSite = 0x00611817, kMapBuildPC = 0x0060EEB0, kMapBuildConsole = 0x0060C900;
std::unique_ptr<CallSitePatch> g_mapBuild;

bool UseConsole() { return GamepadConnected() && Settings::Get().On(SettingId::Controller); }

TC void* MapBuild(void* self, int a, int b) {
    const bool console = UseConsole();
    FVE_LOG("map-screen: opening the %s teleport / map screen", console ? "console" : "PC");
    if (console) return reinterpret_cast<void*(TC*)(void*, int, int, int)>(kMapBuildConsole)(self, 0, 0, 0);
    return reinterpret_cast<void*(TC*)(void*, int, int)>(kMapBuildPC)(self, a, b);
}

TC void Open(void* self) {
    g_console = UseConsole();
    FVE_LOG("quest-board: opening the %s quest board", g_console ? "console" : "PC");
    reinterpret_cast<void(TC*)(void*)>(g_console ? kOpenConsole : kOpenPC)(self);
}

TC void Close(void* self) {
    reinterpret_cast<void(TC*)(void*)>(g_console ? kCloseConsole : kClosePC)(self);
}

}  // namespace

void InstallQuestBoard() {
    g_open = std::make_unique<VtableSlotPatch>("QuestBoard/Open", kSlotOpenPC, kOpenPC, (void*)&Open);
    g_close = std::make_unique<VtableSlotPatch>("QuestBoard/Close", kSlotClosePC, kClosePC, (void*)&Close);
    const bool ok = g_open->Enable() && g_close->Enable();
    if (!ok) {
        g_open->Disable();
        g_close->Disable();
    }
    FVE_LOG("quest-board: console quest board %s", ok ? "on" : "FAILED");
    g_mapBuild = std::make_unique<CallSitePatch>("MapScreen/Build", kMapBuildSite, kMapBuildPC, (void*)&MapBuild);
    FVE_LOG("map-screen: console teleport / map screen %s", g_mapBuild->Enable() ? "on" : "FAILED");
}

}  // namespace fve

// Quest start / completion / failure / death screens in their console versions while a controller
// is in use.
//
// The PC executable keeps one builder for these screens (CTCQuestCompletionUI, 0x5E4000-0x5E7200),
// written for the PC definitions (PC_QUEST_COMPLETION_MENU_*, PC_*_HELPERS, PC_*_ICON_AND_NAME ...).
// The console build of the same function (Xbox default.xbe 0x3541D0) is the same code with the
// console definitions, which game.bin still ships. Every name the PC builder pushes is redirected
// to a buffer that holds the PC name or the console name; the buffers follow the controller, so the
// screen opened next is built from the console layout while a pad is in use and from the PC layout
// otherwise. The PC frame's place is taken by the console backdrop; the PC scroll arrows are looked
// up by name and simply not found in the console screens, which the builder allows for.
#include "ui/quest_screens.h"

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <memory>

#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"
#include "settings/settings.h"

namespace fve {
namespace {

struct Name { const char* pc; uint32_t pcAddr; const char* console; };
const Name kNames[] = {
    // The PC frame holds the description viewport and other parts (vtable +0x1F0), not always
    // checked for null (0x5E7070); the console screens' backdrop takes its place.
    {"PC_UI_QUEST_START_FRAME", 0x01255E60u, "UI_BACKDROP_QUEST_START"},
    {"PC_UI_QUEST_FINISHED_FRAME", 0x01255EECu, "UI_BACKDROP_QUEST_COMPLETE"},
    {"PC_UI_QUEST_FAILED_FRAME", 0x01255EB0u, "UI_BACKDROP_QUEST_FAIL"},
    {"PC_UI_QUEST_DEATH_FRAME", 0x01255E78u, "UI_BACKDROP_QUEST_DEATH"},
    {"PC_SCREEN_FILTER", 0x0125590Cu, "UI_SCREEN_FILTER"},
    {"PC_GOLD_ICON_AND_NAME", 0x01255A58u, "UI_GOLD_ICON_AND_NAME"},
    {"PC_QUEST_NAME", 0x01255A48u, "UI_QUEST_NAME"},
    {"PC_RENOWN_ICON_AND_NAME", 0x01255A04u, "UI_RENOWN_ICON_AND_NAME"},
    {"PC_CORE_ICON_AND_NAME", 0x012559D0u, "UI_CORE_ICON_AND_NAME"},
    {"PC_EXPERIENCE_ICON_AND_NAME", 0x0125596Cu, "UI_EXPERIENCE_ICON_AND_NAME"},
    {"PC_QUEST_COMPLETION_MENU_START", 0x01255F2Cu, "UI_QUEST_COMPLETION_MENU_START"},
    {"PC_QUEST_COMPLETION_MENU_COMPLETE", 0x01255F08u, "UI_QUEST_COMPLETION_MENU_COMPLETE"},
    {"PC_QUEST_COMPLETION_MENU_FAIL", 0x01255ECCu, "UI_QUEST_COMPLETION_MENU_FAIL"},
    {"PC_QUEST_COMPLETION_MENU_DEATH", 0x01255E90u, "UI_QUEST_COMPLETION_MENU_DEATH"},
    {"PC_QUEST_COMPLETION_MENU_SCREEN", 0x01255DECu, "UI_QUEST_COMPLETION_MENU_SCREEN"},
    {"PC_QUEST_COMPLETION_MENU_SCREEN_START_SUCCESS", 0x01255DBCu, "UI_QUEST_COMPLETION_MENU_SCREEN_START_SUCCESS"},
    {"PC_START_SUCCESS_HELPERS", 0x01255DA0u, "UI_START_SUCCESS_HELPERS"},
    {"PC_CONTINUE_HELPER", 0x01255D8Cu, "UI_CONTINUE_HELPER"},
    {"PC_FAILURE_HELPERS_NO_TELEPORT", 0x01255D6Cu, "UI_FAILURE_HELPERS_NO_TELEPORT"},
    {"PC_RESPAWN_HELPER", 0x01255D58u, "UI_RESPAWN_HELPER"},
    {"PC_DEATH_HELPERS", 0x01255D44u, "UI_DEATH_HELPERS"},
    {"PC_QUIT_HELPER", 0x01255D34u, "UI_QUIT_HELPER"},
    {"PC_TITLE_QUEST_COMPLETION", 0x01255D18u, "UI_TITLE_QUEST_COMPLETION"},
    {"PC_QUEST_COMPLETION_BAR_RENOWN", 0x01255C9Cu, "UI_QUEST_COMPLETION_BAR_RENOWN"},
    {"PC_QUEST_COMPLETION_BAR_GOLD", 0x01255C5Cu, "UI_QUEST_COMPLETION_BAR_GOLD"},
    {"PC_QUEST_COMPLETION_BAR_EXPERIENCE", 0x01255C38u, "UI_QUEST_COMPLETION_BAR_EXPERIENCE"},
    {"PC_QUEST_COMPLETION_SUBTITLE", 0x01255C18u, "UI_QUEST_COMPLETION_SUBTITLE"},
    {"PC_QUEST_ICON", 0x01255BE8u, "UI_QUEST_ICON"},
    {"PC_DESCRIPTION_VIEWPORT_QUEST_FAILED", 0x01255BC0u, "UI_SCROLLING_VIEWPORT_TEXT_AREA"},
    {"PC_DESCRIPTION_VIEWPORT_QUEST_COMPLETION", 0x01255B94u, "UI_SCROLLING_VIEWPORT_TEXT_AREA_QUEST_COMPLETION"},
    {"PC_TEXT_CONTAINER_DESCRIPTION_TEMPLATE_FOR_LIST", 0x01255B64u, "UI_TEXT_CONTAINER_DESCRIPTION_TEMPLATE_FOR_LIST"},
    {"PC_COMPONENT_CONTAINER_DESCRIPTION_TEMPLATE_FOR_QUEST_COMPLETION", 0x01255B20u, "UI_COMPONENT_CONTAINER_DESCRIPTION_TEMPLATE_FOR_QUEST_COMPLETION"},
    {"PC_QUEST_CARD_MODEL", 0x01255B0Cu, "UI_QUEST_CARD_MODEL"},
};
constexpr int kNameCount = sizeof(kNames) / sizeof(kNames[0]);

// `push imm32` sites in the builder and the name each pushes.
struct Site { uint32_t at; int name; };
const Site kSites[] = {
    {0x005E6344u, 0},   // PC_UI_QUEST_START_FRAME
    {0x005E6290u, 1},   // PC_UI_QUEST_FINISHED_FRAME
    {0x005E62CEu, 2},   // PC_UI_QUEST_FAILED_FRAME
    {0x005E6309u, 3},   // PC_UI_QUEST_DEATH_FRAME
    {0x005E4690u, 4},   // PC_SCREEN_FILTER
    {0x005E4DEAu, 5},   // PC_GOLD_ICON_AND_NAME
    {0x005E4E26u, 6},   // PC_QUEST_NAME
    {0x005E4F5Cu, 7},   // PC_RENOWN_ICON_AND_NAME
    {0x005E4F98u, 6},   // PC_QUEST_NAME
    {0x005E5132u, 8},   // PC_CORE_ICON_AND_NAME
    {0x005E516Eu, 6},   // PC_QUEST_NAME
    {0x005E527Du, 5},   // PC_GOLD_ICON_AND_NAME
    {0x005E52B9u, 6},   // PC_QUEST_NAME
    {0x005E5422u, 5},   // PC_GOLD_ICON_AND_NAME
    {0x005E545Eu, 6},   // PC_QUEST_NAME
    {0x005E55CAu, 7},   // PC_RENOWN_ICON_AND_NAME
    {0x005E5606u, 6},   // PC_QUEST_NAME
    {0x005E5710u, 7},   // PC_RENOWN_ICON_AND_NAME
    {0x005E574Cu, 6},   // PC_QUEST_NAME
    {0x005E5859u, 9},   // PC_EXPERIENCE_ICON_AND_NAME
    {0x005E5895u, 6},   // PC_QUEST_NAME
    {0x005E6235u, 10},   // PC_QUEST_COMPLETION_MENU_START
    {0x005E625Eu, 11},   // PC_QUEST_COMPLETION_MENU_COMPLETE
    {0x005E629Cu, 12},   // PC_QUEST_COMPLETION_MENU_FAIL
    {0x005E62D7u, 13},   // PC_QUEST_COMPLETION_MENU_DEATH
    {0x005E6312u, 10},   // PC_QUEST_COMPLETION_MENU_START
    {0x005E6473u, 14},   // PC_QUEST_COMPLETION_MENU_SCREEN
    {0x005E647Fu, 15},   // PC_QUEST_COMPLETION_MENU_SCREEN_START_SUCCESS
    {0x005E64BDu, 16},   // PC_START_SUCCESS_HELPERS
    {0x005E651Fu, 17},   // PC_CONTINUE_HELPER
    {0x005E6538u, 18},   // PC_FAILURE_HELPERS_NO_TELEPORT
    {0x005E659Au, 19},   // PC_RESPAWN_HELPER
    {0x005E65B3u, 20},   // PC_DEATH_HELPERS
    {0x005E6615u, 19},   // PC_RESPAWN_HELPER
    {0x005E6646u, 21},   // PC_QUIT_HELPER
    {0x005E6699u, 22},   // PC_TITLE_QUEST_COMPLETION
    {0x005E6770u, 23},   // PC_QUEST_COMPLETION_BAR_RENOWN
    {0x005E69BFu, 24},   // PC_QUEST_COMPLETION_BAR_GOLD
    {0x005E6C3Cu, 25},   // PC_QUEST_COMPLETION_BAR_EXPERIENCE
    {0x005E6E64u, 26},   // PC_QUEST_COMPLETION_SUBTITLE
    {0x005E6F19u, 27},   // PC_QUEST_ICON
    {0x005E7043u, 28},   // PC_DESCRIPTION_VIEWPORT_QUEST_FAILED
    {0x005E704Fu, 29},   // PC_DESCRIPTION_VIEWPORT_QUEST_COMPLETION
    {0x005E7093u, 30},   // PC_TEXT_CONTAINER_DESCRIPTION_TEMPLATE_FOR_LIST
    {0x005E70ACu, 31},   // PC_COMPONENT_CONTAINER_DESCRIPTION_TEMPLATE_FOR_QUEST_COMPLETION
    {0x005E7141u, 32},   // PC_QUEST_CARD_MODEL
};

char g_buf[kNameCount][80];
std::unique_ptr<CallSitePatch> g_activate;
constexpr uint32_t kActivateReal = 0x005E5F30;   // CTCQuestCompletionUI::ActivateReal (the builder)
int g_console = -1;   // what the buffers hold: -1 not set, 0 PC, 1 console
int g_patched = 0;

void Fill(bool console) {
    for (int i = 0; i < kNameCount; ++i) {
        const char* s = console ? kNames[i].console : kNames[i].pc;
        strncpy(g_buf[i], s, sizeof(g_buf[i]) - 1);
        g_buf[i][sizeof(g_buf[i]) - 1] = 0;
    }
    g_console = console ? 1 : 0;
}

// The builder runs: console names for the quest start and quest completed screens (kinds 0 and 1,
// +0x20) while a controller is in use. Quest failed and death (2, 3) keep the PC screens, whose
// Respawn / Quit buttons the controller already drives.
__attribute__((thiscall)) void ActivateReal(void* qc) {
    const uint32_t kind = *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(qc) + 0x20);
    const bool console = GamepadConnected() && Settings::Get().On(SettingId::Controller) && kind <= 1;
    if ((console ? 1 : 0) != g_console) Fill(console);
    reinterpret_cast<void(__attribute__((thiscall))*)(void*)>(kActivateReal)(qc);
}

}  // namespace

void InstallQuestScreens() {
    Fill(false);
    for (const Site& s : kSites) {
        uint8_t orig[5] = {0x68};
        memcpy(orig + 1, &kNames[s.name].pcAddr, 4);
        if (!BytesEqual(s.at, orig, 5)) continue;
        const uint32_t addr = reinterpret_cast<uint32_t>(g_buf[s.name]);
        if (WriteCode(s.at + 1, &addr, 4)) ++g_patched;
    }
    g_activate = std::make_unique<CallSitePatch>("QuestScreens/ActivateReal", 0x005E7E25, kActivateReal, (void*)&ActivateReal);
    const bool hooked = g_activate->Enable();
    if (!hooked) {   // without the per-screen choice, keep the PC names
        for (const Site& s : kSites) {
            const uint32_t addr = kNames[s.name].pcAddr;
            WriteCode(s.at + 1, &addr, 4);
        }
        g_patched = 0;
    }
    FVE_LOG("quest-screens: %d/%d name sites redirected, builder hook %s", g_patched,
            (int)(sizeof(kSites) / sizeof(kSites[0])), hooked ? "on" : "FAILED");
}

bool QuestScreensConsole() { return g_console == 1; }

}  // namespace fve

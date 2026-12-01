// The Hero Guild's Experience Spending screen in its console version while a controller is in use.
//
// The PC executable still carries both builders of CTCInventoryExperience (vtable 0x124F11C):
// the console one (slot 0x158, 0x577216: UI_EXPERIENCE_SPENDING_MENU, ConstructCategoryStrength,
// AddStatToList, UI_DIALOG_YESNO_GAME) and the PC one written for the mouse (slot 0x15C, 0x577AC0:
// PC_EXPERIENCE_SPENDING_MENU, the frame, the clickable arrows and undo buttons, the mouse
// pointer). The game only calls the PC one. Both are driven by the same input processor
// (CInputProcessInventoryExperienceScreen 0x68B2E0), which already speaks the console's language:
// A pressed / held / released, the right stick for the description, d-pad and B.
//
// Slot 0x15C is replaced by a choice between the two, made when the screen opens (argument 1)
// and kept when the game rebuilds it in place (close 0 + open 0 after a purchase). The matching
// in-place close (slot 0x168, the PC one keeps its mouse pointer alive) follows the same choice;
// the final close (slot 0x164) is the console one in both builds already.
#include "ui/exp_screen.h"

#include <cstdint>
#include <memory>

#include "common/log.h"
#include "hooks/patch.h"
#include "input/gamepad.h"
#include "settings/settings.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))

constexpr uint32_t kSlotOpenPC = 0x0124F278, kOpenPC = 0x00577AC0, kOpenConsole = 0x00577216;
constexpr uint32_t kSlotClose = 0x0124F280;
constexpr uint32_t kSlotRebuildClosePC = 0x0124F284, kRebuildClosePC = 0x005778CA, kCloseConsole = 0x0057770A;

// The rebuild after a purchase (GlobalUpdate 0x56FC5D) and the experience counter (0x5726A0)
// reach the menu as the second component the screen owns (+0x0C list): the PC screen's first is
// its mouse pointer. The console screen has no pointer, so its menu is the first.
constexpr uint32_t kMenuIndexSites[] = {0x0056FD7E, 0x0056FDA6, 0x0057288E};   // mov reg, [eax+4]

// Components: +0x12C bit 0x40 = Independant (drawn on its own layer, not its parent's).
// The console screen's movie viewport and movies are independent; on the PC that draws the
// movies upside down. The PC screen's are not, so the console ones are made the same.
void MakeDependent(void* c) {
    if (!c) return;
    auto* flags = static_cast<uint8_t*>(c) + 0x12C;
    *flags &= ~0x40;
}

void FixMovies(void* self) {
    void* viewport = *reinterpret_cast<void**>(static_cast<uint8_t*>(self) + 0x1D8);
    if (!viewport) return;
    MakeDependent(viewport);
    auto** begin = *reinterpret_cast<void***>(static_cast<uint8_t*>(viewport) + 0x164);
    auto** end = *reinterpret_cast<void***>(static_cast<uint8_t*>(viewport) + 0x168);
    int n = 0;
    for (auto** it = begin; it && it < end && n < 256; ++it, ++n) MakeDependent(*it);
    static bool logged = false;
    if (!logged) {
        logged = true;
        FVE_LOG("exp-screen: %d movies in the console viewport made dependent", n);
    }
}

void SetMenuIndex(bool console) {
    const uint8_t disp = console ? 0 : 4;
    for (uint32_t at : kMenuIndexSites) {
        const uint8_t* code = reinterpret_cast<const uint8_t*>(at);
        if (code[0] == 0x8B && (code[2] == 0 || code[2] == 4) && code[2] != disp)
            WriteCode(at + 2, &disp, 1);
    }
}

std::unique_ptr<VtableSlotPatch> g_open, g_close, g_final;
bool g_console = false, g_shown = false;

TC void Open(void* self, uint32_t fresh) {
    if (fresh & 0xFF) {
        g_console = GamepadConnected() && Settings::Get().On(SettingId::Controller);
        FVE_LOG("exp-screen: opening the %s Experience Spending screen", g_console ? "console" : "PC");
        SetMenuIndex(g_console);
    }
    reinterpret_cast<void(TC*)(void*, uint32_t)>(g_console ? kOpenConsole : kOpenPC)(self, fresh);
    if (g_console) FixMovies(self);
    g_shown = true;
}

TC void Close(void* self, uint32_t full) {   // leaving the screen (CloseInventory, YesCloseInventory)
    g_shown = false;
    reinterpret_cast<void(TC*)(void*, uint32_t)>(kCloseConsole)(self, full);
}

TC void RebuildClose(void* self, uint32_t full) {
    reinterpret_cast<void(TC*)(void*, uint32_t)>(g_console ? kCloseConsole : kRebuildClosePC)(self, full);
}

}  // namespace

void InstallExperienceScreen() {
    g_open = std::make_unique<VtableSlotPatch>("ExpScreen/Open", kSlotOpenPC, kOpenPC, (void*)&Open);
    g_close = std::make_unique<VtableSlotPatch>("ExpScreen/RebuildClose", kSlotRebuildClosePC, kRebuildClosePC,
                                                (void*)&RebuildClose);
    g_final = std::make_unique<VtableSlotPatch>("ExpScreen/Close", kSlotClose, kCloseConsole, (void*)&Close);
    const bool ok = g_open->Enable() && g_close->Enable() && g_final->Enable();
    if (!ok) {   // all or nothing
        g_open->Disable();
        g_close->Disable();
        g_final->Disable();
    }
    FVE_LOG("exp-screen: console Experience Spending screen %s", ok ? "on" : "FAILED");
}

bool ExperienceScreenConsole() { return g_shown && g_console; }

}  // namespace fve

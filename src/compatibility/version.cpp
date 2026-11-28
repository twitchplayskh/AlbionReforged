#include "compatibility/version.h"
#include "common/log.h"

#include <windows.h>

namespace fve {
namespace {

// Steam "Fable: The Lost Chapters" (app 204030), Fable.exe 16,666,624 bytes.
const GameProfile kSteamTLC = {
    "Fable TLC Steam (2005-07-15)",
    0x42D7DBDF, 0x0106C000, 0x00001067,
    "41dc91090ae853715ac06d2e9fc96e5d545381d197ed55d624c642f34509ac10",

    /*GFGetTime*/ 0x009E1BC0,
    /*GetGameTimeOfNextPresentCompletion*/ 0x004166E2,
    /*callPredict_IsTimeForServerUpdate*/ 0x00416774,
    /*callPredict_RenderA*/ 0x004170C2,
    /*callPredict_RenderB*/ 0x00417196,
    /*frontendUpdateInterpolation_callGFGetTime*/ 0x0042DC0F,
    /*mainGameStartTimeOffset*/ 0x60,
    /*worldFramesPerSecond*/ 0x01375550,

    /*FrontEndManager_instancePtr*/ 0x013B8710,
    /*frontEndMgr_cursorOffset*/ 0xB8,
    /*frontEndMgr_mouseDeltaOffset*/ 0xB0,
    /*MouseCursor_vtbl*/ 0x0124C22C,
    /*MouseCursor_observerVtbl*/ 0x0124C208,
    /*MouseCursor_ProcessEvent*/ 0x0055C6F0,
    /*MouseCursor_positionOffset*/ 0x34,
    /*Component_ChangePosition_slot*/ 0x7C,
    /*eventMouseMove*/ 0x19,

    /*UserProfileManager_instancePtr*/ 0x013B7D4C,
    /*profile_screenAspectOffset*/ 0x74,

    /*OpenPCOptionsMenu*/ 0x0058AF10,
    /*callOpenPCOptionsMenu*/ 0,
    /*Manager_CreateComponentByName*/ 0x0041DB1D,
};

const GameProfile* g_active = nullptr;
bool g_detected = false;

}  // namespace

const GameProfile* DetectGame() {
    if (g_detected) return g_active;
    g_detected = true;
    auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const uint32_t ts = nt->FileHeader.TimeDateStamp, soi = nt->OptionalHeader.SizeOfImage,
                   ep = nt->OptionalHeader.AddressOfEntryPoint;
    if ((uintptr_t)base == 0x400000 && ts == kSteamTLC.timeDateStamp && soi == kSteamTLC.sizeOfImage &&
        ep == kSteamTLC.entryRva) {
        g_active = &kSteamTLC;
        FVE_LOG("compat: recognised %s (timestamp %08X, image %08X)", kSteamTLC.name, ts, soi);
    } else {
        FVE_LOG("compat: UNKNOWN executable (base %p, timestamp %08X, image %08X, entry %08X) - engine "
                "patches disabled; renderer features only", base, ts, soi, ep);
    }
    return g_active;
}

const GameProfile* ActiveProfile() { return DetectGame(); }

}  // namespace fve

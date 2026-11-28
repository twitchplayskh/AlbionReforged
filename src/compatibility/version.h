// Executable identification and per-version address profiles.
//
// Only executables with a known profile are patched. Identification uses the PE header of
// the in-memory image (timestamp + image size + entry point), and every individual patch
// additionally verifies the original bytes at its site before writing (hooks/patch.h).
// Unknown executables still get the renderer features (DXVK, limiter, pacing, fullscreen),
// which do not touch game code.
#pragma once
#include <cstdint>

namespace fve {

struct GameProfile {
    const char* name;
    uint32_t timeDateStamp, sizeOfImage, entryRva;
    const char* sha256;   // documentation / offline verification (tools/verify_exe.py)

    // --- engine addresses (VA, ImageBase 0x400000) -------------------------------------------
    // Clock and main loop (FableDecomp docs/modern/FRAME_TIMING.md, verified by disassembly).
    uint32_t GFGetTime;                       // double __cdecl GFGetTime()
    uint32_t GetGameTimeOfNextPresentCompletion;  // double __thiscall (CMainGameComponent*)
    uint32_t callPredict_IsTimeForServerUpdate;   // E8 call sites to the function above
    uint32_t callPredict_RenderA;
    uint32_t callPredict_RenderB;
    uint32_t frontendUpdateInterpolation_callGFGetTime;  // E8 call GFGetTime inside 0x42DBFA
    uint32_t mainGameStartTimeOffset;         // CMainGameComponent+0x60 (double GameStartTime)
    uint32_t worldFramesPerSecond;            // int global = 15

    // NUISystem in-game menus.
    uint32_t FrontEndManager_instancePtr;     // CFrontEndManager* singleton (read, never created by us)
    uint32_t frontEndMgr_cursorOffset;        // +0xB8 CMouseCursor*
    uint32_t frontEndMgr_mouseDeltaOffset;    // +0xB0 C2DVector pending delta
    uint32_t MouseCursor_vtbl;                // primary vtable
    uint32_t MouseCursor_observerVtbl;        // CEventObserver sub-object vtable
    uint32_t MouseCursor_ProcessEvent;        // observer slot 1 (original target)
    uint32_t MouseCursor_positionOffset;      // +0x34 C2DVector (primary)
    uint32_t Component_ChangePosition_slot;   // byte offset into vtable (+0x7C)
    uint32_t eventMouseMove;                  // NUISystem::EEvent 0x19

    // User profile (CUserProfileManager singleton, Get() 0x40D2A0).
    uint32_t UserProfileManager_instancePtr;  // CUserProfileManager*
    uint32_t profile_screenAspectOffset;      // +0x74: 0 Auto, 1 = 4:3, 2 = 16:9 (applied value)

    // Options menu (CTCInventory::OpenPCOptionsMenu).
    uint32_t OpenPCOptionsMenu;
    uint32_t callOpenPCOptionsMenu;           // E8 call site in CTCInventory action dispatch
    uint32_t Manager_CreateComponentByName;   // CComponent* __thiscall CFrontEndManager::CreateComponent(CCharString*, bool)
};

// Returns the profile for the running executable, or nullptr if unknown.
const GameProfile* DetectGame();
const GameProfile* ActiveProfile();

}  // namespace fve

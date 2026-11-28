#include "bootstrap/bootstrap.h"
#include "common/crash.h"
#include "common/log.h"
#include "common/paths.h"
#include "compatibility/version.h"
#include "compatibility/fast_inflate.h"
#include "d3d9_proxy/census.h"
#include "engine/engine.h"
#include "input/dinput_hook.h"
#include "renderer/backend.h"
#include "renderer/fullscreen.h"
#include "settings/settings.h"

#include <windows.h>

#ifndef FVE_VERSION
#define FVE_VERSION "dev"
#endif

namespace fve {

// Windows 11 may apply power throttling (EcoQoS) to threads it decides are not performance
// critical, and may coarsen timer resolution for the process. Opting out keeps the game's
// threads, DXVK's workers and the frame limiter's timer at full speed. [Performance]
// NoPowerThrottling=0 leaves Windows' default.
static void DisablePowerThrottling() {
    if (!GetPrivateProfileIntW(L"Performance", L"NoPowerThrottling", 1, ConfigPath().c_str())) return;
    using Fn = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    auto set = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation"));
    if (!set) return;
    PROCESS_POWER_THROTTLING_STATE st{};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    st.StateMask = 0;   // controlled, and off: never throttle, always honour timer resolution
    const BOOL ok = set(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof(st));
    FVE_LOG("performance: Windows power throttling %s", ok ? "disabled for Fable" : "could not be changed");
}

void Bootstrap::OnProcessAttach() {
    LogInit();
    FVE_LOG("Albion Reforged %s (Fable: The Lost Chapters)", FVE_VERSION);
    FVE_LOG("settings file: %ls", ConfigPath().c_str());
    Settings::Get().Load();
    Settings::Get().Save();   // writes defaults on first run; player never edits it
    if (DetectGame()) {
        InstallDirectInputHook();
        InstallFastInflate();
        DisablePowerThrottling();
        InitCensus();
    }
}

void Bootstrap::OnFirstDirect3DCall() {
    static bool done = false;
    if (done) return;
    done = true;
    InstallCrashLogger();
    EnableDpiAwareness();
    const auto& b = EnsureBackend();
    FVE_LOG("bootstrap: backend=%s%s", b.backend == Backend::Dxvk ? "DXVK" : b.backend == Backend::System ? "D3D9" : "none",
            b.fellBack ? " (fallback)" : "");
    if (DetectGame()) {
        EnsureDirectInputHook();
        Engine::Get().Install();
    }
    LogFlush();
}

void Bootstrap::OnProcessDetach() {
    FVE_LOG("shutdown");
    LogFlush();
}

}  // namespace fve

extern "C" BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        fve::Bootstrap::OnProcessAttach();
    } else if (reason == DLL_PROCESS_DETACH && !reserved) {
        fve::Bootstrap::OnProcessDetach();
    }
    return TRUE;
}

#pragma once

namespace fve {
struct Bootstrap {
    // DllMain(PROCESS_ATTACH): log + settings + version detection + import hooks. Only
    // kernel32 work and memory writes; no library loading, no threads.
    static void OnProcessAttach();
    // First Direct3DCreate9 call (game's InitGraphics): load backend, install engine patches.
    static void OnFirstDirect3DCall();
    static void OnProcessDetach();
};
}  // namespace fve

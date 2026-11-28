// d3d9.dll proxy exports.
//
// Direct3DCreate9 is implemented here (wraps the backend's IDirect3D9). Every other export of
// the system d3d9.dll is forwarded to the selected backend through a naked jump thunk, so
// argument lists we do not model (PSGPError, ...) pass through untouched.
#include "bootstrap/bootstrap.h"
#include "common/log.h"
#include "d3d9_proxy/wrappers.h"
#include "renderer/backend.h"

#include <windows.h>

using namespace fve;

#define FVE_FORWARDS(X)                     \
    X(0, D3DPERF_BeginEvent)                \
    X(1, D3DPERF_EndEvent)                  \
    X(2, D3DPERF_GetStatus)                 \
    X(3, D3DPERF_QueryRepeatFrame)          \
    X(4, D3DPERF_SetMarker)                 \
    X(5, D3DPERF_SetOptions)                \
    X(6, D3DPERF_SetRegion)                 \
    X(7, DebugSetLevel)                     \
    X(8, DebugSetMute)                      \
    X(9, Direct3D9EnableMaximizedWindowedModeShim) \
    X(10, Direct3DShaderValidatorCreate9)   \
    X(11, PSGPError)                        \
    X(12, PSGPSampleTexture)                \
    X(13, Direct3DCreate9Ex)                \
    X(14, Direct3DCreate9On12)              \
    X(15, Direct3DCreate9On12Ex)

extern "C" {
void* fve_fwd[16];
int __stdcall fve_missing_export();
static const char* const fve_fwd_names[16] = {
#define NAME(i, n) #n,
    FVE_FORWARDS(NAME)
#undef NAME
};

void __cdecl fve_resolve_forwards() {
    for (int i = 0; i < 16; ++i) {
        if (fve_fwd[i]) continue;
        FARPROC p = BackendProc(fve_fwd_names[i]);
        fve_fwd[i] = p ? reinterpret_cast<void*>(p) : reinterpret_cast<void*>(&fve_missing_export);
    }
}

// Returned for exports the backend lacks (e.g. Direct3DCreate9On12 on DXVK builds without it).
// All of them are __stdcall with >=0 args; returning 0/NULL is the documented failure value.
int __stdcall fve_missing_export() { return 0; }
}

// Naked thunk: load the target, resolve on first use (preserving all argument registers and
// the stack), then tail-jump. eax/ecx/edx are caller-saved under stdcall, but pusha keeps
// every register intact anyway.
#define THUNK(i, n)                                                         \
    extern "C" __attribute__((naked, used)) void fve_thunk_##n() {          \
        __asm__ volatile(                                                    \
            "movl _fve_fwd+4*" #i ", %eax\n\t"                               \
            "testl %eax, %eax\n\t"                                           \
            "jnz 1f\n\t"                                                     \
            "pushal\n\t"                                                     \
            "call _fve_resolve_forwards\n\t"                                 \
            "popal\n\t"                                                      \
            "movl _fve_fwd+4*" #i ", %eax\n"                                 \
            "1:\n\t"                                                         \
            "jmp *%eax\n\t");                                                \
    }
FVE_FORWARDS(THUNK)
#undef THUNK

extern "C" IDirect3D9* WINAPI fve_Direct3DCreate9(UINT sdk) {
    Bootstrap::OnFirstDirect3DCall();
    IDirect3D9* d3d = CreateBackendD3D9(sdk);
    if (!d3d) {
        FVE_LOG("d3d9: the renderer could not be created");
        return nullptr;
    }
    FVE_LOG("d3d9: Direct3DCreate9(%u) -> %p", sdk, (void*)d3d);
    return d3d ? new FveDirect3D9(d3d) : nullptr;
}

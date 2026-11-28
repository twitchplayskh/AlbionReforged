// Logs the faulting address/module of an unhandled exception so failures in the field are
// diagnosable from FableVulkanEnhanced.log alone.
#include "common/crash.h"
#include "common/log.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdint>

namespace fve {
namespace {
LPTOP_LEVEL_EXCEPTION_FILTER g_prev = nullptr;

void Describe(void* addr, char* out, size_t n) {
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(addr), &mod) && mod) {
        char name[MAX_PATH] = {};
        GetModuleFileNameA(mod, name, MAX_PATH);
        const char* base = strrchr(name, '\\');
        snprintf(out, n, "%s+0x%lX", base ? base + 1 : name, (unsigned long)((char*)addr - (char*)mod));
    } else {
        snprintf(out, n, "%p", addr);
    }
}

void LogException(EXCEPTION_POINTERS* ep) {
    char where[MAX_PATH + 32];
    Describe(ep->ExceptionRecord->ExceptionAddress, where, sizeof(where));
    FVE_LOG("CRASH: exception %08lX at %s (eip=%08lX esp=%08lX)", ep->ExceptionRecord->ExceptionCode, where,
            ep->ContextRecord->Eip, ep->ContextRecord->Esp);
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        FVE_LOG("CRASH: %s address %08lX", ep->ExceptionRecord->ExceptionInformation[0] ? "write to" : "read from",
                (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
    // Return addresses on the stack that belong to known modules (a cheap backtrace).
    auto* sp = reinterpret_cast<uintptr_t*>(ep->ContextRecord->Esp);
    int shown = 0;
    for (int i = 0; i < 256 && shown < 12; ++i) {
        if (IsBadReadPtr(sp + i, 4)) break;
        uintptr_t v = sp[i];
        HMODULE m = nullptr;
        if (v > 0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                              reinterpret_cast<LPCSTR>(v), &m)) {
            Describe(reinterpret_cast<void*>(v), where, sizeof(where));
            FVE_LOG("CRASH:   [esp+%03X] %s", i * 4, where);
            ++shown;
        }
    }
    LogFlush();
}

LONG WINAPI Filter(EXCEPTION_POINTERS* ep) {
    FVE_LOG("unhandled exception:");
    LogException(ep);
    return g_prev ? g_prev(ep) : EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace

// First-chance access violations / illegal instructions are logged too (the game installs
// its own unhandled-exception filter later, which would hide ours). Logging is capped.
LONG WINAPI Vectored(EXCEPTION_POINTERS* ep) {
    static int count = 0;
    const DWORD c = ep->ExceptionRecord->ExceptionCode;
    if ((c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_ILLEGAL_INSTRUCTION || c == EXCEPTION_STACK_OVERFLOW ||
         c == EXCEPTION_INT_DIVIDE_BY_ZERO || c == 0xC0000409) && count < 4) {
        ++count;
        FVE_LOG("first-chance exception (may be handled by the game):");
        LogException(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void InstallCrashLogger() {
    g_prev = SetUnhandledExceptionFilter(&Filter);
    AddVectoredExceptionHandler(1, &Vectored);
}
}  // namespace fve

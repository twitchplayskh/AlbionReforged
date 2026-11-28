#include "common/log.h"
#include "common/paths.h"

#include <windows.h>
#include <cstdio>

namespace fve {
namespace {
HANDLE g_file = INVALID_HANDLE_VALUE;
CRITICAL_SECTION g_lock;
bool g_init = false;
}

void LogInit() {
    if (g_init) return;
    InitializeCriticalSection(&g_lock);
    g_init = true;
    std::wstring path = GameDir() + L"\\FableVulkanEnhanced.log";
    // The previous run's log is kept (a crash report survives restarting the game).
    MoveFileExW(path.c_str(), (GameDir() + L"\\FableVulkanEnhanced.previous.log").c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
}

void LogV(const char* fmt, va_list ap) {
    if (!g_init) return;
    char buf[1024];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int n = std::snprintf(buf, sizeof(buf), "[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond,
                          st.wMilliseconds);
    n += std::vsnprintf(buf + n, sizeof(buf) - n - 2, fmt, ap);
    if (n > (int)sizeof(buf) - 3) n = sizeof(buf) - 3;
    buf[n++] = '\r';
    buf[n++] = '\n';
    EnterCriticalSection(&g_lock);
    if (g_file != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(g_file, buf, (DWORD)n, &w, nullptr);
    }
    LeaveCriticalSection(&g_lock);
    buf[n - 2] = '\n';
    buf[n - 1] = 0;
    OutputDebugStringA(buf);
}

void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(fmt, ap);
    va_end(ap);
}

void LogFlush() {
    if (g_init && g_file != INVALID_HANDLE_VALUE) FlushFileBuffers(g_file);
}

}  // namespace fve

#include "common/paths.h"
#include <windows.h>

namespace fve {

const std::wstring& GameDir() {
    static std::wstring dir = [] {
        wchar_t buf[MAX_PATH * 2] = {};
        DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
        std::wstring p(buf, n);
        size_t s = p.find_last_of(L"\\/");
        return s == std::wstring::npos ? std::wstring(L".") : p.substr(0, s);
    }();
    return dir;
}

std::wstring PayloadDir() { return GameDir() + L"\\FableVulkanEnhanced"; }

const std::wstring& ConfigPath() {
    static std::wstring path = [] {
        wchar_t buf[MAX_PATH * 2] = {};
        const DWORD n = GetEnvironmentVariableW(L"FVE_CONFIG", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
        if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return GameDir() + L"\\FableVulkanEnhanced.ini";
        std::wstring p(buf, n);
        const bool absolute = (p.size() > 1 && p[1] == L':') || (p.size() > 1 && p[0] == L'\\' && p[1] == L'\\');
        return absolute ? p : GameDir() + L"\\" + p;
    }();
    return path;
}

}  // namespace fve

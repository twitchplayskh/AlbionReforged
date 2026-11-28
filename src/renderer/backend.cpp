#include "renderer/backend.h"
#include "common/log.h"
#include "common/paths.h"
#include "settings/settings.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <d3d9.h>

namespace fve {
namespace {

BackendInfo g_info;
bool g_loaded = false;

// DXVK's interop interface (src/d3d9/d3d9_interfaces.h, DXVK 2.7.1). Only the first method
// is used; the layout up to it is fixed by COM.
const GUID IID_ID3D9VkInteropDevice = {0x2eaa4b89, 0x0107, 0x4bdb, {0x87, 0xf7, 0x0f, 0x54, 0x1c, 0x49, 0x3c, 0xe0}};
// Called through the raw vtable: a pure-virtual struct with internal linkage lets GCC
// conclude no implementation exists and emit an unreachable call.
using PFN_GetVulkanHandles = void(STDMETHODCALLTYPE*)(void* self, void** inst, void** phys, void** dev);

bool VulkanLoaderPresent(std::wstring* why) {
    HMODULE vk = LoadLibraryW(L"vulkan-1.dll");
    if (!vk) {
        *why = L"vulkan-1.dll not found (no Vulkan driver installed)";
        return false;
    }
    FreeLibrary(vk);
    return true;
}

void SetDxvkEnvironment() {
    // Point DXVK at our managed config and log folder unless the user overrides them.
    const std::wstring dir = PayloadDir();
    if (!GetEnvironmentVariableW(L"DXVK_CONFIG_FILE", nullptr, 0))
        SetEnvironmentVariableW(L"DXVK_CONFIG_FILE", (dir + L"\\dxvk.conf").c_str());
    if (!GetEnvironmentVariableW(L"DXVK_LOG_PATH", nullptr, 0))
        SetEnvironmentVariableW(L"DXVK_LOG_PATH", dir.c_str());
    // Frame pacing is done by us (timing/frame_timing.cpp) so it can change at runtime; DXVK's
    // own latency is set to 1 when pacing is on at startup to avoid deep swapchain queues.
    // Fixed at startup (DXVK reads it once). Latency 1 only with a frame cap: uncapped, a deeper
    // queue lets the CPU and GPU overlap for the highest frame rate.
    if (!GetEnvironmentVariableW(L"DXVK_CONFIG", nullptr, 0)) {
        auto& s = Settings::Get();
        std::wstring cfg;
        if (s.On(SettingId::FramePacing) && s.ActiveNumber(SettingId::FrameRateLimit) != 0)
            cfg += L"d3d9.maxFrameLatency = 1; ";
        // Tuning switches, ini only ([Performance] in the settings file), for A/B testing.
        const wchar_t* ini = ConfigPath().c_str();
        if (GetPrivateProfileIntW(L"Performance", L"DeviceLocalConstants", 1, ini))
            cfg += L"d3d9.deviceLocalConstantBuffers = True; ";
        if (GetPrivateProfileIntW(L"Performance", L"CachedDynamicBuffers", 0, ini))
            cfg += L"d3d9.cachedDynamicBuffers = True; ";
        if (!cfg.empty()) SetEnvironmentVariableW(L"DXVK_CONFIG", cfg.c_str());
        FVE_LOG("renderer: DXVK options: %ls", cfg.empty() ? L"(none)" : cfg.c_str());
    }
}

HMODULE LoadSystemD3D9() {
    wchar_t sys[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);   // SysWOW64 for this 32-bit process
    std::wstring p(sys, n);
    p += L"\\d3d9.dll";
    return LoadLibraryW(p.c_str());
}

}  // namespace

BackendInfo& MutableBackendInfo() { return g_info; }

const BackendInfo& EnsureBackend() {
    if (g_loaded) return g_info;
    g_loaded = true;
    auto& s = Settings::Get();
    std::wstring why;

    std::wstring dxvkPath = PayloadDir() + L"\\dxvk_d3d9.dll";
    // [Performance] CustomDxvk=1: use the project's own DXVK 3.2 build (link-time optimised,
    // streaming copies into GPU-visible memory) when it is present, for A/B tests against stock.
    if (GetPrivateProfileIntW(L"Performance", L"CustomDxvk", 0, ConfigPath().c_str())) {
        const std::wstring custom = PayloadDir() + L"\\dxvk_d3d9_fve.dll";
        if (GetFileAttributesW(custom.c_str()) != INVALID_FILE_ATTRIBUTES) dxvkPath = custom;
        else FVE_LOG("renderer: CustomDxvk=1 but FableVulkanEnhanced\\dxvk_d3d9_fve.dll is missing - using stock DXVK");
    }
    const bool dxvkFilePresent = GetFileAttributesW(dxvkPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool vkPresent = VulkanLoaderPresent(&why);
    if (!dxvkFilePresent) why = L"FableVulkanEnhanced\\dxvk_d3d9.dll is missing";
    if (!dxvkFilePresent || !vkPresent) s.SetAvailability(SettingId::VulkanRenderer, 1, false, why.c_str());

    const int choice = s.ActiveNumber(SettingId::VulkanRenderer);   // 0 D3D9, 1 Vulkan
    if (choice == 1 && dxvkFilePresent && vkPresent) {
        SetDxvkEnvironment();
        g_info.module = LoadLibraryW(dxvkPath.c_str());
        if (g_info.module) {
            g_info.backend = Backend::Dxvk;
            FVE_LOG("renderer: loaded DXVK backend %ls", dxvkPath.c_str());
        } else {
            why = L"DXVK failed to load (error " + std::to_wstring(GetLastError()) + L")";
        }
    }
    if (!g_info.module) {
        if (choice == 1) {
            g_info.fellBack = true;
            wcsncpy(g_info.reason, why.c_str(), 255);
            FVE_LOG("renderer: Vulkan requested but unavailable: %ls - using Direct3D 9", why.c_str());
        }
        g_info.module = LoadSystemD3D9();
        g_info.backend = g_info.module ? Backend::System : Backend::None;
        FVE_LOG("renderer: %s", g_info.module ? "loaded system Direct3D 9 runtime" : "FAILED to load system d3d9.dll");
    }
    return g_info;
}

IDirect3D9* CreateBackendD3D9(UINT sdk) {
    const auto& b = EnsureBackend();
    if (!b.module) return nullptr;
    using Fn = IDirect3D9*(WINAPI*)(UINT);
    auto real = reinterpret_cast<Fn>(GetProcAddress(b.module, "Direct3DCreate9"));
    return real ? real(sdk) : nullptr;
}

FARPROC BackendProc(const char* name) {
    const auto& b = EnsureBackend();
    return b.module ? GetProcAddress(b.module, name) : nullptr;
}

void VerifyVulkanDevice(IUnknown* dev) {
    if (g_info.backend != Backend::Dxvk || g_info.vulkanVerified) return;
    FVE_LOG("renderer: verifying Vulkan device");
    IUnknown* interop = nullptr;
    if (FAILED(dev->QueryInterface(IID_ID3D9VkInteropDevice, reinterpret_cast<void**>(&interop))) || !interop) {
        FVE_LOG("renderer: WARNING device does not expose ID3D9VkInteropDevice - Vulkan path NOT confirmed");
        return;
    }
    void *inst = nullptr, *phys = nullptr, *vkdev = nullptr;
    FVE_LOG("renderer: interop interface %p", (void*)interop);
    auto getHandles = reinterpret_cast<PFN_GetVulkanHandles>((*reinterpret_cast<void***>(interop))[3]);
    getHandles(interop, &inst, &phys, &vkdev);
    interop->Release();
    g_info.vulkanVerified = inst && phys && vkdev;
    FVE_LOG("renderer: Vulkan handles instance=%p physical=%p device=%p", inst, phys, vkdev);

    // Ask the Vulkan driver for the physical device name, proving rendering goes through it.
    if (HMODULE vk = GetModuleHandleW(L"vulkan-1.dll")) {
        using PFN = void(__stdcall*)(void*, void*);
        if (auto props = reinterpret_cast<PFN>(GetProcAddress(vk, "vkGetPhysicalDeviceProperties"))) {
            alignas(8) unsigned char buf[4096] = {};
            props(phys, buf);
            const uint32_t api = *reinterpret_cast<uint32_t*>(buf);
            std::snprintf(g_info.gpuName, sizeof(g_info.gpuName), "%s (Vulkan %u.%u.%u)",
                          reinterpret_cast<char*>(buf + 20), api >> 22, (api >> 12) & 0x3FF, api & 0xFFF);
        }
    }
    FVE_LOG("renderer: VULKAN ACTIVE - DXVK device confirmed (VkInstance=%p VkPhysicalDevice=%p VkDevice=%p) GPU: %s",
            inst, phys, vkdev, g_info.gpuName[0] ? g_info.gpuName : "?");
}

}  // namespace fve

// Renderer backend selection: DXVK (Vulkan) or the
// system Direct3D 9 runtime.
//
// Fable imports d3d9.dll statically, so our proxy is loaded before any game code or menu
// exists. The choice is therefore read from the saved settings at the first Direct3D call
// and stays fixed for the process ("restart required" in the menu). Exactly one backend
// module is ever loaded, so the two implementations never share device paths.
#pragma once
#include <windows.h>
#include <unknwn.h>

namespace fve {

enum class Backend { None, Dxvk, System };

struct BackendInfo {
    Backend backend = Backend::None;
    HMODULE module = nullptr;
    bool fellBack = false;           // the chosen renderer could not be used
    wchar_t reason[256] = {};
    bool vulkanVerified = false;     // device QueryInterface'd to DXVK's ID3D9VkInteropDevice
    char gpuName[256] = {};
};

const BackendInfo& EnsureBackend();   // loads on first call
BackendInfo& MutableBackendInfo();
FARPROC BackendProc(const char* name);
// Creates the backend's IDirect3D9.
struct IDirect3D9* CreateBackendD3D9(UINT sdk);

// Called once a device exists: confirms the Vulkan path and logs the physical device.
void VerifyVulkanDevice(IUnknown* realDevice);

}  // namespace fve

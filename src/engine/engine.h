// Fable-specific engine integration: installs the verified patches for the detected
// executable and connects them to the settings manager.
#pragma once

namespace fve {

class Engine {
public:
    static Engine& Get();
    void Install();              // first Direct3DCreate9 (after backend load)
    void OnDeviceCreated();
    void OnFramePresented();     // once per IDirect3DDevice9::Present (game thread)
    bool Installed() const { return m_installed; }
private:
    bool m_installed = false;
};

}  // namespace fve

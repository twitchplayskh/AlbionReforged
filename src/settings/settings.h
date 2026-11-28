// Centralized settings manager.
//
// Every setting is an enumerated choice (the native Options menu shows each one as a
// left/right text slider). A setting carries its identifier, display text, values,
// default, restart requirement, capability check and runtime callback. Values persist in
// FableVulkanEnhanced.ini next to Fable.exe, which the player never needs to edit.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fve {

enum class SettingId : int {
    VulkanRenderer = 0,
    SmoothMenuCursor,
    UiRefreshRate,
    FramePacing,
    FrameRateLimit,
    CameraSmoothing,
    ModernFullscreen,
    RenderInterpolation,
    UiScale,
    FieldOfView,
    CameraBob,
    Controller,
    ControllerCamera,
    CinematicBars,
    Count
};

enum class Apply { Immediate, NextDeviceReset, NextLaunch };

struct SettingValue {
    const char* key;          // persisted token, e.g. "on", "144"
    const wchar_t* label;     // text shown in the menu, e.g. L"144 Hz"
    int number;               // numeric meaning (Hz, FPS, 0/1)
};

struct SettingDef {
    SettingId id;
    const char* key;              // ini key
    const wchar_t* label;         // row label in Video Options
    const wchar_t* description;   // shown in the Options description pane
    std::vector<SettingValue> values;
    int defaultIndex;
    Apply apply;
};

class Settings {
public:
    static Settings& Get();

    void Load();                       // safe from DllMain (kernel32 only)
    void Save() const;

    const SettingDef& Def(SettingId id) const { return m_defs[(int)id]; }
    int Index(SettingId id) const { return m_index[(int)id]; }
    int Number(SettingId id) const { return Def(id).values[Index(id)].number; }
    bool On(SettingId id) const { return Number(id) != 0; }

    // Value the running process actually uses. For NextLaunch settings this stays at the value
    // read at startup even after the player changes it (the menu shows a restart notice).
    int ActiveNumber(SettingId id) const { return Def(id).values[m_active[(int)id]].number; }
    bool ActiveOn(SettingId id) const { return ActiveNumber(id) != 0; }
    int ActiveIndex(SettingId id) const { return m_active[(int)id]; }
    bool PendingRestart(SettingId id) const { return m_active[(int)id] != m_index[(int)id]; }

    // Capability: can this value be selected on this system? `why` receives the reason.
    bool IsAvailable(SettingId id, int valueIndex, std::wstring* why = nullptr) const;
    void SetAvailability(SettingId id, int valueIndex, bool available, const wchar_t* why);

    // Validates, stores, persists and runs the runtime callback. Returns false if refused.
    bool Set(SettingId id, int valueIndex);
    void RestoreDefaults();

    using Callback = std::function<void(SettingId, int number)>;
    void OnChange(SettingId id, Callback cb) { m_callbacks[(int)id].push_back(std::move(cb)); }

    // Mark NextDeviceReset settings as applied (called by the renderer after a reset).
    void CommitDeviceResetSettings();

private:
    Settings();
    std::vector<SettingDef> m_defs;
    int m_index[(int)SettingId::Count] = {};
    int m_active[(int)SettingId::Count] = {};
    struct Avail { bool ok = true; std::wstring why; };
    std::vector<std::vector<Avail>> m_avail;
    std::vector<std::vector<Callback>> m_callbacks;
};

}  // namespace fve

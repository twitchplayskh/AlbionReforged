#include "settings/settings.h"
#include "common/log.h"
#include "common/paths.h"

#include <windows.h>
#include <cstring>

namespace fve {
namespace {
const wchar_t* kSection = L"AdvancedGraphics";

const std::wstring& IniPath() { return ConfigPath(); }

std::wstring Widen(const char* s) {
    std::wstring w;
    while (*s) w.push_back((wchar_t)(unsigned char)*s++);
    return w;
}
}  // namespace

Settings& Settings::Get() {
    static Settings s;
    return s;
}

Settings::Settings() {
    const std::vector<SettingValue> onOff = {{"off", L"Off", 0}, {"on", L"On", 1}};
    m_defs = {
        // Key kept as "VulkanRenderer" so existing settings files carry over (on = Vulkan, off = D3D9).
        {SettingId::VulkanRenderer, "VulkanRenderer", L"Renderer",
         L"Vulkan renders through DXVK. Direct3D 9 is the original renderer. "
         L"Takes effect the next time Fable is started.",
         {{"off", L"Direct3D 9", 0}, {"on", L"Vulkan", 1}}, 1,
         Apply::NextLaunch},
        {SettingId::SmoothMenuCursor, "SmoothMenuCursor", L"Smooth Menu Cursor",
         L"Moves the menu cursor every frame instead of only on the game's 15 Hz update. "
         L"Menu logic keeps its original timing.",
         onOff, 1, Apply::Immediate},
        {SettingId::UiRefreshRate, "UiRefreshRate", L"UI Refresh Rate",
         L"Highest rate at which the smooth cursor is updated. The game simulation is not affected.",
         {{"60", L"60 Hz", 60}, {"100", L"100 Hz", 100}, {"144", L"144 Hz", 144}, {"240", L"240 Hz", 240}},
         2, Apply::Immediate},
        {SettingId::FramePacing, "FramePacing", L"Improved Frame Pacing",
         L"Keeps the CPU at most one frame ahead of the GPU and presents at evenly spaced times. "
         L"Lowers input latency and frame-time variance. With Frame Rate Limit set to Unlimited it "
         L"steps aside so the frame rate can go as high as possible.",
         onOff, 1, Apply::Immediate},
        {SettingId::FrameRateLimit, "FrameRateLimit", L"Frame Rate Limit",
         L"Caps how often frames are presented, on an even schedule. Auto caps 3 FPS below the display's "
         L"refresh rate, which keeps G-Sync/FreeSync active and frame times flat. The game world always "
         L"updates 15 times a second, so the limit never changes game speed.",
         {{"auto", L"Auto (display refresh - 3)", -1}, {"30", L"30 FPS", 30}, {"60", L"60 FPS", 60},
          {"120", L"120 FPS", 120}, {"144", L"144 FPS", 144}, {"165", L"165 FPS", 165}, {"240", L"240 FPS", 240},
          {"360", L"360 FPS", 360}, {"unlimited", L"Unlimited", 0}},
         0, Apply::Immediate},
        {SettingId::CameraSmoothing, "CameraSmoothing", L"Enhanced Camera Smoothing",
         L"Feeds the game's own camera and object interpolation with the real presentation time of each "
         L"frame instead of a VSync estimate, removing judder at high or uncapped frame rates.",
         onOff, 1, Apply::Immediate},
        {SettingId::ModernFullscreen, "ModernFullscreen", L"Modern Fullscreen Handling",
         L"Uses a borderless fullscreen window on the monitor the game starts on: reliable Alt-Tab, "
         L"no display mode switch. Applies when the display is next reset or on restart.",
         onOff, 1, Apply::NextDeviceReset},
        {SettingId::RenderInterpolation, "RenderInterpolation", L"Experimental Render Interpolation",
         L"Experimental. Also schedules world updates and front-end scene interpolation from the real "
         L"presentation time, so each displayed frame shows the correct in-between state.",
         onOff, 0, Apply::Immediate},
        {SettingId::UiScale, "UiScale", L"UI Scale",
         L"Enlarges menus, the HUD and subtitles at high resolutions by laying the interface out as if "
         L"for a smaller screen and drawing it sharply at full resolution. Auto matches 1080p sizing. "
         L"Takes effect the next time Fable is started.",
         {{"100", L"100%", 100}, {"125", L"125%", 125}, {"150", L"150%", 150}, {"175", L"175%", 175},
          {"200", L"200%", 200}, {"250", L"250%", 250}, {"auto", L"Auto", 0}},
         0, Apply::NextLaunch},
        {SettingId::FieldOfView, "FieldOfView", L"Field of View",
         L"Widens the game camera's field of view. Every camera, including zoom and cutscene changes, "
         L"keeps its own behaviour with the extra angle added.",
         {{"0", L"Default", 0}, {"5", L"+5 degrees", 5}, {"10", L"+10 degrees", 10}, {"15", L"+15 degrees", 15},
          {"20", L"+20 degrees", 20}, {"25", L"+25 degrees", 25}, {"30", L"+30 degrees", 30}},
         0, Apply::Immediate},
        {SettingId::CameraBob, "CameraBob", L"Walking Camera Bob",
         L"Off steadies the camera's up-and-down bobbing while the hero walks and runs. Earthquakes, "
         L"explosions and other deliberate camera shakes are kept, and cutscene cameras are untouched.",
         {{"on", L"On", 1}, {"off", L"Off", 0}}, 0, Apply::Immediate},
        {SettingId::Controller, "Controller", L"Controller",
         L"Plays with a controller using the original Xbox control layout: Xbox pads through XInput, "
         L"PlayStation 5 and 4 controllers (DualSense, DualSense Edge, DualShock 4) directly over USB "
         L"or Bluetooth, with Cross as A, Circle as B, Square as X and Triangle as Y. Keyboard and "
         L"mouse keep working alongside it.",
         onOff, 1, Apply::Immediate},
        {SettingId::ControllerCamera, "ControllerCamera", L"Controller Camera",
         L"Modern: the right stick turns the camera freely around the hero and it stays where you "
         L"leave it, with the hero moving relative to the view. Original: the console camera, which "
         L"steps between set distances and swings itself behind the hero.",
         {{"modern", L"Modern", 1}, {"original", L"Original", 0}}, 0, Apply::Immediate},
        {SettingId::CinematicBars, "CinematicBars", L"Cinematic Black Bars",
         L"Off removes the black letterbox bars the game slides in for cutscenes and scripted "
         L"scenes, so the whole screen is used. On keeps the original bars.",
         {{"off", L"Off", 0}, {"on", L"On", 1}}, 0, Apply::Immediate},
    };
    m_avail.resize(m_defs.size());
    m_callbacks.resize(m_defs.size());
    for (size_t i = 0; i < m_defs.size(); ++i) {
        m_avail[i].resize(m_defs[i].values.size());
        m_index[i] = m_active[i] = m_defs[i].defaultIndex;
    }
}

void Settings::Load() {
    const std::wstring ini = IniPath();
    for (size_t i = 0; i < m_defs.size(); ++i) {
        wchar_t buf[64] = {};
        GetPrivateProfileStringW(kSection, Widen(m_defs[i].key).c_str(), L"", buf, 64, ini.c_str());
        int idx = m_defs[i].defaultIndex;
        for (size_t v = 0; v < m_defs[i].values.size(); ++v)
            if (_wcsicmp(buf, Widen(m_defs[i].values[v].key).c_str()) == 0) idx = (int)v;
        m_index[i] = m_active[i] = idx;
    }
}

void Settings::Save() const {
    const std::wstring ini = IniPath();
    WritePrivateProfileStringW(L"About", L"Note",
                               L"Managed by Albion Reforged (Fable: The Lost Chapters). Change these in "
                               L"Options > Video Options.",
                               ini.c_str());
    for (size_t i = 0; i < m_defs.size(); ++i)
        WritePrivateProfileStringW(kSection, Widen(m_defs[i].key).c_str(),
                                   Widen(m_defs[i].values[m_index[i]].key).c_str(), ini.c_str());
}

bool Settings::IsAvailable(SettingId id, int v, std::wstring* why) const {
    const auto& a = m_avail[(int)id][v];
    if (!a.ok && why) *why = a.why;
    return a.ok;
}

void Settings::SetAvailability(SettingId id, int v, bool ok, const wchar_t* why) {
    m_avail[(int)id][v].ok = ok;
    m_avail[(int)id][v].why = why ? why : L"";
}

bool Settings::Set(SettingId id, int v) {
    const int i = (int)id;
    if (v < 0 || v >= (int)m_defs[i].values.size()) return false;
    if (!m_avail[i][v].ok) {
        FVE_LOG("settings: refused %s=%s (unavailable)", m_defs[i].key, m_defs[i].values[v].key);
        return false;
    }
    if (m_index[i] == v) return true;
    m_index[i] = v;
    if (m_defs[i].apply == Apply::Immediate) m_active[i] = v;
    FVE_LOG("settings: %s=%s (%s)", m_defs[i].key, m_defs[i].values[v].key,
            m_defs[i].apply == Apply::Immediate ? "applied" :
            m_defs[i].apply == Apply::NextDeviceReset ? "applies on display reset" : "applies on restart");
    Save();
    if (m_defs[i].apply == Apply::Immediate)
        for (auto& cb : m_callbacks[i]) cb(id, m_defs[i].values[v].number);
    return true;
}

void Settings::RestoreDefaults() {
    for (size_t i = 0; i < m_defs.size(); ++i) Set((SettingId)i, m_defs[i].defaultIndex);
}

void Settings::CommitDeviceResetSettings() {
    for (size_t i = 0; i < m_defs.size(); ++i)
        if (m_defs[i].apply == Apply::NextDeviceReset) m_active[i] = m_index[i];
}

}  // namespace fve

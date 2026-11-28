// Cinematic letterbox bars.
//
// CDisplayEngine::StartLetterBoxMode (0x434BA0) sets the engine's letterbox flag (+0x70);
// the two scene draw paths (0x437698, 0x439377) then call CDrawLetterBoxBlackBars::Draw
// (0x644677, thiscall, ret 4) to paint the bars over the finished frame. With the setting
// off we skip only that draw: the scene, scripts and subtitles are untouched.
#include "renderer/letterbox.h"

#include <cstdint>
#include <memory>

#include "common/log.h"
#include "hooks/patch.h"
#include "settings/settings.h"

namespace fve {
namespace {

constexpr uint32_t kBarsDraw = 0x00644677;
std::unique_ptr<CallSitePatch> g_a, g_b;

void __attribute__((thiscall)) BarsDraw(void* self, void* info) {
    if (Settings::Get().ActiveNumber(SettingId::CinematicBars) == 0) return;
    reinterpret_cast<void(__attribute__((thiscall))*)(void*, void*)>(kBarsDraw)(self, info);
}

}  // namespace

void InstallLetterbox() {
    g_a = std::make_unique<CallSitePatch>("Letterbox/Draw1", 0x00437698, kBarsDraw, (void*)&BarsDraw);
    g_b = std::make_unique<CallSitePatch>("Letterbox/Draw2", 0x00439377, kBarsDraw, (void*)&BarsDraw);
    const bool ok = g_a->Enable() & g_b->Enable();
    FVE_LOG("letterbox: bar hook %s", ok ? "installed" : "unavailable");
    if (!ok) Settings::Get().SetAvailability(SettingId::CinematicBars, 0, false, L"Unsupported Fable.exe");
}

}  // namespace fve

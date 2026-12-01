#include "renderer/ui_scale.h"
#include "camera/fov.h"
#include "camera/orbit_camera.h"
#include "camera/stabilizer.h"
#include "input/gamepad.h"
#include "input/button_prompts.h"
#include "engine/engine.h"
#include "camera/present_clock.h"
#include "common/log.h"
#include "compatibility/version.h"
#include "input/smooth_cursor.h"
#include "ui/pc_video.h"
#include "ui/frontend_video.h"
#include "ui/pause_menu.h"
#include "ui/quest_screens.h"
#include "ui/exp_screen.h"
#include "ui/quest_board.h"
#include "menu/xbox_ui.h"
#include "renderer/aspect_resolution.h"
#include "renderer/letterbox.h"
#include "input/frontend_pad.h"
#include "input/ingame_pad.h"
#include "menu/xbox_hud.h"
#include "timing/profiler.h"

namespace fve {

Engine& Engine::Get() {
    static Engine e;
    return e;
}

void Engine::Install() {
    if (m_installed || !ActiveProfile()) return;
    m_installed = true;
    InstallUiScale();
    InstallFieldOfView();
    InstallOrbitCamera();
    InstallCameraStabilizer();
    InstallGamepad();
    InstallButtonPrompts();
    InstallInputDiagnostics();
    InstallXboxUi();
    InstallAspectResolution();
    InstallLetterbox();
    InstallFrontendPad();
    InstallIngamePad();
    InstallXboxHud();
    InstallPresentClock();
    InstallSmoothCursor();
    InstallPcVideo();
    InstallPauseMenu();
    InstallQuestScreens();
    InstallExperienceScreen();
    InstallQuestBoard();
    FVE_LOG("engine: patches installed");
}

void Engine::OnDeviceCreated() {}

void Engine::OnFramePresented() {
    ProfilerFrame();
    GamepadFrame();
    InputDiagnosticsFrame();
    if (!m_installed) return;
    SmoothCursorFrame();
    FrontEndVideoPresent();   // before PcVideoFrame, which drains the wheel
    FrontEndPadFrame();
    PcVideoFrame();
    IngamePadFrame();
}

}  // namespace fve

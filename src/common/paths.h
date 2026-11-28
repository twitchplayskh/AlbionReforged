#pragma once
#include <string>

namespace fve {
// Directory that contains Fable.exe (no trailing backslash).
const std::wstring& GameDir();
// Directory that holds our private payload (DXVK etc.): <GameDir>\FableVulkanEnhanced
std::wstring PayloadDir();
// Settings file: <GameDir>\FableVulkanEnhanced.ini, or the file named by the FVE_CONFIG
// environment variable (absolute, or relative to the game folder). The launcher .bat files
// use it to start Fable with a separate settings profile (e.g. the original-game baseline).
const std::wstring& ConfigPath();
}  // namespace fve

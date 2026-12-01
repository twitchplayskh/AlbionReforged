# Changelog

All notable changes to Albion Reforged. Versions follow [Semantic Versioning](https://semver.org/).

## [0.2.0] - 2026-12-01

### Added
- **Console Quest Start and Quest Completed screens.** While a controller is in use, these screens
  open in their console layouts instead of the PC windows. A or B continues, and the d-pad or right
  stick scrolls the quest description. The Quest Failed and Death screens keep their PC versions,
  which the controller already drives.
- **Console Experience Spending screen** at the Heroes' Guild while a controller is in use. You move
  through categories with the d-pad, hold A on *Buy* to spend experience, B backs out, and the right
  stick scrolls the description.
- **Console quest board.** The Heroes' Guild *Available Quests* board opens in its console layout
  while a controller is in use.
- **Console teleport screen.** The *World Cullis Gates* teleport and map screen opens in its console
  layout while a controller is in use.
- **The resolution list follows Screen Aspect Ratio.** With 4:3 selected, the Resolution option only
  offers 4:3 resolutions, up to 2880×2160 on a 4K screen. With 16:9 selected it only offers 16:9
  ones, up to 3840×2160. Auto uses your monitor's shape. Changing the aspect ratio jumps to the
  largest resolution of that shape your monitor supports, and both rows on the options page update
  straight away.

### Fixed
- The game could start in 4:3 after a launch: the default 1024×768 resolution the game uses before
  loading your profile was taken as a resolution choice. The Screen Aspect Ratio setting now decides
  the resolution when a profile loads.
- A high resolution such as 3840×2160 could be reverted on the next launch while Screen Aspect Ratio
  still said 4:3.
- After loading a save and quitting to the main menu, Video Options lost the mod's settings and its
  scroll bar and could not be scrolled. They are now rebuilt with the new main menu.

### Changed
- Picking a resolution no longer changes Screen Aspect Ratio. The aspect setting decides which
  resolutions you can pick.

### Known issues
- With UI Scale enlarging the interface (for example at 4K), loading-screen hints and the subtitles
  of pre-rendered videos are still drawn small and off-centre. In-game cutscene subtitles are fine.

## [0.1.0]

Initial version.

### Added
- **Vulkan renderer.** Direct3D 9 is translated by DXVK 3.2, with a fallback to the original
  Direct3D 9 renderer.
- **Any resolution and aspect ratio.** 4K and beyond in 16:9 or 4:3, borderless fullscreen on the
  monitor the game starts on, and reliable Alt-Tab.
- **UI Scale** (100–250 % or Auto). The menus, HUD and subtitles are laid out for a smaller screen and
  drawn sharply at full resolution.
- **Frame pacing** and a frame-rate limit that works with G-Sync and FreeSync (Auto = refresh rate − 3).
- **Real-time interpolation** of the camera and world, so high refresh rates don't judder.
- **Smooth menu cursor.** The cursor moves every frame instead of 15 times a second.
- **Controllers.** Xbox pads through XInput. DualSense, DualSense Edge and DualShock 4 natively over
  USB or Bluetooth.
- **Console menus restored.** The console hero menus, trade screens, pause menu, spell and item slot
  assignment, pop-ups and HUD all work with a pad.
- **Front-end controller support.** The title screen says *Press Any Button To Continue*. Options
  pages are fully navigable, the Apply / Cancel / Defaults buttons can be reached, the chosen button
  is highlighted in gold, and Yes / No prompts start on *No*.
- **Modern controller camera,** with the original console camera as an option.
- **Field of View** (up to +30°), steadied walking camera bob, and optional removal of the cutscene
  black bars.
- **Faster loading.** The game's zlib decompressor is replaced with zlib-ng.
- Every setting is a row in the game's own Video Options, saved to `FableVulkanEnhanced.ini`.

### Fixed
- The pause menu froze the first time it was opened with a controller.
- Clicking in the barber's shop menu crashed the game.
- A, Y and B on the console spell and item assignment screen.

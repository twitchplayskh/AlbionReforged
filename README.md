<p align="center">
  <img src="docs/images/banner.svg" alt="Albion Reforged" width="100%">
</p>

<p align="center">
  <img alt="Platform" src="https://img.shields.io/badge/platform-Windows%2010%20%2F%2011-2b3a55">
  <img alt="Game" src="https://img.shields.io/badge/game-Fable%3A%20The%20Lost%20Chapters%20(Steam)-9c6b22">
  <img alt="Renderer" src="https://img.shields.io/badge/renderer-Vulkan%20via%20DXVK%203.2-a3283c">
  <img alt="Controllers" src="https://img.shields.io/badge/controllers-Xbox%20%7C%20DualSense%20%7C%20DualShock%204-3a7d44">
  <img alt="Status" src="https://img.shields.io/badge/status-0.2.0-e9c46a">
</p>

<p align="center">
  <b>Albion Reforged</b> brings the 2005 PC release of <i>Fable: The Lost Chapters</i> up to date:
  Vulkan rendering, any resolution up to 4K and beyond, smooth high-refresh-rate play, a modern
  controller camera and the console's own controller menus, all configured from the game's own
  Options screen.
</p>

---

## Why

Fable runs its world at **15 updates a second** and guesses where to draw everything in between.
At 144 Hz and above that guess judders, the menus only notice the mouse 15 times a second, the
interface shrinks to a postage stamp at 4K, and the controller support the Xbox version shipped
with is mostly switched off. Albion Reforged fixes these problems inside the game's own engine
code: it patches the game in memory at the exact functions involved rather than hiding them behind
an overlay.

* **One file in the game folder.** A drop-in `d3d9.dll`. No ASI loader, and `Fable.exe` is never
  modified on disk.
* **It lives in the game's menus.** Every setting is a row in the game's own Video Options, made
  from rows the game already ships, so it looks, sounds and navigates like the original.
* **Reuse before rebuild.** The controller menus, HUD and prompts are the console's own, switched
  back on and adapted for the PC.

## Highlights

<p align="center"><img src="docs/images/architecture.svg" alt="How Albion Reforged sits between Fable and the GPU" width="90%"></p>

| | |
|---|---|
| 🖥️ **Vulkan renderer** | Direct3D 9 is translated to Vulkan by DXVK 3.2, with a fallback to the original Direct3D 9 renderer. |
| 📐 **Any resolution, any aspect** | 4K and beyond in 16:9 or 4:3, borderless fullscreen on the monitor the game starts on, and reliable Alt-Tab. |
| 🔍 **UI Scale** | The menus, HUD and subtitles are laid out as if for a smaller screen, then drawn sharply at full resolution (100–250 %, or Auto). |
| ⏱️ **Frame pacing** | The CPU stays at most one frame ahead of the GPU, frames are evenly spaced, and there's a frame-rate limit that respects G-Sync and FreeSync (Auto = refresh rate − 3). |
| 🎞️ **Real-time interpolation** | The camera and world are interpolated for the moment each frame actually reaches the screen, so high refresh rates don't judder. |
| 🖱️ **Smooth menu cursor** | The cursor moves every frame instead of 15 times a second, while the menu logic keeps its original timing. |
| 🎮 **Controllers** | Xbox pads through XInput. DualSense, DualSense Edge and DualShock 4 are read natively over USB or Bluetooth. |
| 🧭 **Console menus restored** | The console's hero menus, trade screen, pause menu, spell and item assignment, pop-ups and HUD all work with a pad. |
| 🎥 **Modern controller camera** | The right stick turns the camera freely around the hero, and it stays where you leave it. The original console camera is one setting away. |
| 🔭 **Field of View, camera bob, black bars** | You can add up to 30° of field of view, steady the walking bob while keeping deliberate shakes, and remove the cutscene letterbox. |
| ⚡ **Faster loading** | The game's 2004 zlib decompressor is replaced with zlib-ng. |

<p align="center"><img src="docs/images/timing.svg" alt="15 Hz world updates versus evenly paced, interpolated frames" width="90%"></p>

## Install

1. Download `AlbionReforged-<version>.zip` from the latest release.
2. Extract it into the folder that contains `Fable.exe`, for example
   `C:\Program Files (x86)\Steam\steamapps\common\Fable The Lost Chapters`:
   ```
   d3d9.dll
   FableVulkanEnhanced\dxvk_d3d9.dll
   FableVulkanEnhanced\dxvk.conf
   ```
3. Start the game from Steam as usual. The settings are under **Options → Video Options**, both in
   the main menu and in game.

**To uninstall,** delete those files, along with `FableVulkanEnhanced.ini`,
`FableVulkanEnhanced.log` and the `FableVulkanEnhanced\FrameLogs` folder if one exists.

> **Requirements:** the Steam release of *Fable: The Lost Chapters* (`Fable.exe` dated 2005-07-15),
> Windows 10 or 11, and a GPU with a Vulkan 1.3 driver. On other `Fable.exe` builds the
> renderer features still work, but the engine patches turn themselves off.

## Settings

Every setting appears in the game's **Video Options** and is saved to `FableVulkanEnhanced.ini`
(`[AdvancedGraphics]`) the moment you change it.

| Setting | Values | Default | Applies |
|---|---|---|---|
| Renderer | Vulkan · Direct3D 9 | Vulkan | next launch |
| Improved Frame Pacing | On · Off | On | immediately |
| Frame Rate Limit | Auto (refresh − 3) · 30 · 60 · 120 · 144 · 165 · 240 · 360 · Unlimited | Auto | immediately |
| Enhanced Camera Smoothing | On · Off | On | immediately |
| Experimental Render Interpolation | On · Off | Off | immediately |
| Modern Fullscreen Handling | On · Off | On | next display reset |
| UI Scale | 100 % … 250 % · Auto | 100 % | next launch |
| Screen Aspect Ratio *(game setting)* | Auto · 4:3 · 16:9 | Auto | on Apply — switches to the largest resolution of that shape, and the Resolution list then offers only that shape (up to 2880×2160 for 4:3, 3840×2160 for 16:9 on a 4K screen) |
| Field of View | Default · +5° … +30° | Default | immediately |
| Walking Camera Bob | On · Off | On | immediately |
| Cinematic Black Bars | On · Off | Off | immediately |
| Smooth Menu Cursor | On · Off | On | immediately |
| UI Refresh Rate | 60 · 100 · 144 · 240 Hz | 144 Hz | immediately |
| Controller | On · Off | On | immediately |
| Controller Camera | Modern · Original | Modern | immediately |

<details>
<summary><b>Advanced ini switches</b> (not shown in the menus)</summary>

| Section / key | Meaning |
|---|---|
| `[Performance] NoPowerThrottling=1` | Opts Fable out of Windows power throttling (EcoQoS and timer-resolution throttling). |
| `[Performance] DeviceLocalConstants=1` | A DXVK tuning option, applied at startup. |
| `[Performance] CustomDxvk=0` | `1` loads `FableVulkanEnhanced\dxvk_d3d9_fve.dll`, a DXVK build with the project's patch (`third_party/dxvk-3.2-fve.patch`). |
| `[Diagnostics] FrameLog=1` | Writes a frame-time CSV for each run to `FableVulkanEnhanced\FrameLogs\`. |
| `[Diagnostics] Census=0` | A Direct3D 9 call census (threads, zero-work draws, lock stalls), for measurement runs only. |

</details>

## Controllers

<p align="center"><img src="docs/images/controllers.svg" alt="Xbox and PlayStation face buttons" width="90%"></p>

* **The console layout, as shipped.** The game's own Xbox control scheme drives the hero, and the
  console menus and HUD come back while a pad is in use. Keyboard and mouse keep working alongside it.
* **Menus are fully navigable.** In the main menu, options pages and the Load Game list, the d-pad
  moves, A selects and B goes back. Below the last option row, the highlight drops to
  Apply / Cancel / Defaults. The pad's choice is marked in gold, and Yes / No prompts start on **No**.
* **Hero menus.** Back opens them, B closes them from the first page, and spells and items are assigned
  to slots the console way.
* **The title screen** says *Press Any Button To Continue* while a pad is connected, and any button does.
* **Console screens in place of the PC windows.** While a pad is in use, the Quest Start and Quest
  Completed screens, the Heroes' Guild quest board, the Experience Spending screen and the World
  Cullis Gates teleport screen open in their console layouts (A / B to continue, the right stick scrolls descriptions). With keyboard and mouse
  you get the PC windows as before.

## Building from source

You need **mingw-w64 i686** (GCC 13, posix threads), **CMake ≥ 3.20**, **Ninja** and **Git**.
`Fable.exe` is 32-bit, and so is everything here. CMake downloads zlib-ng 2.3.3 from GitHub the first
time it configures, or uses a checkout in `third_party/zlib-ng` if you place one there.

```sh
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake -DCMAKE_BUILD_TYPE=Release
ninja -C build            # -> build/d3d9.dll
```

DXVK is built separately:

```sh
git clone --branch v3.2 --recurse-submodules https://github.com/doitsujin/dxvk
cd dxvk
meson setup --cross-file build-win32.txt --buildtype release \
  -Denable_dxgi=false -Denable_d3d8=false -Denable_d3d10=false -Denable_d3d11=false build32
ninja -C build32          # rename src/d3d9/d3d9.dll to dxvk_d3d9.dll
```

`tools/package_release.sh <dxvk d3d9.dll>` builds the mod and writes the release zip to `dist/`.
`tools/gen_com_wrappers.py` regenerates the Direct3D 9 COM forwarding classes from the mingw headers.

<details>
<summary><b>Repository layout</b></summary>

```
src/
  bootstrap/       DLL entry, settings load, install order
  d3d9_proxy/      the d3d9.dll exports and the Direct3D 9 device wrapper
  renderer/        DXVK / D3D9 backend, borderless fullscreen, resolutions, UI scale, aspect
  timing/          frame pacing, frame-rate limit, frame-time logs
  camera/          present-time interpolation, FOV, orbit camera, camera-bob stabiliser
  input/           XInput + PlayStation HID pads, front-end and in-game controller handling, prompts
  menu/            console HUD and console-UI layout on the PC
  ui/              settings rows in the game's own Video Options, pause menu
  compatibility/   executable check, zlib-ng inflate
  hooks/           verified call-site and vtable patches
docs/              design notes, verification report, README images
third_party/       DXVK and zlib-ng licences, the optional DXVK patch
tools/             wrapper generator, front-end definition tools
```

</details>

## How it works

Every engine change is a **single, verified patch**. Before writing, the original bytes at each call
site or vtable slot are checked against the Steam executable, and every patch can be undone at
runtime. Addresses come from reverse-engineering the retail executable, cross-checked against the
FableDecomp research project.

* **Timing.** The two `CMainGameComponent::Render` call sites that predict the next VSync are fed the
  real present time from the mod's own presenter. Frame pacing and limiting happen in the `Present`
  wrapper, using a one-frame GPU run-ahead bound, anchored deadlines and a high-resolution waitable
  timer.
* **Menus.** The settings rows are cloned from On/Off rows the game ships but never uses, and are
  wired with the same NUISystem actions as the retail rows.
* **Controllers.** The console code paths still exist in the PC executable. The mod re-enables them
  (console trade screen, hero menus, slot assignment, pause menu) and fixes the places where PC-only
  code assumed a mouse.

The design notes are in [`docs/MENU_INTEGRATION.md`](docs/MENU_INTEGRATION.md), and what was tested
live is listed in [`docs/VERIFICATION.md`](docs/VERIFICATION.md).

## Known limitations

* Button prompts use the Xbox icons with every controller. PlayStation icons are planned.
* With UI Scale above 100 %, loading-screen hints and pre-rendered video subtitles are still drawn
  small and off-centre.
* Engine patches only apply to the Steam `Fable.exe` (2005-07-15). Other builds get the renderer
  features only.

## Credits

* **[DXVK](https://github.com/doitsujin/dxvk)** by Philip Rebohle and contributors, under the zlib licence (`third_party/DXVK-LICENSE`).
* **[zlib-ng](https://github.com/zlib-ng/zlib-ng)**, under the zlib licence (`third_party/ZLIB-NG-LICENSE.md`).
* **FableDecomp** research, used for function names and address cross-checks (MIT).
* **[AlbionSecrets' FableControllerSupport](https://github.com/AlbionSecrets/FableControllerSupport)**.
  The in-game controller navigation (pop-ups, save/load confirmation, quest-failed screen, options and
  hotbar assignment) and the controller HUD follow the approach and game facts it documents. The code
  here is an independent implementation.

*Fable* is a trademark of Microsoft Corporation. This project is not affiliated with or endorsed by
Microsoft, Lionhead Studios or Xbox Game Studios. It contains no game code or assets: you need your
own copy of the game.

# Menus and controller UI

The mod's settings appear in two places. Both are built by one module
(`src/ui/settings_rows.*`), from an On/Off row definition the game ships, so they look and navigate
like the game's own rows. Each row shows the setting's current value when its page opens and saves a
change the moment it is made (`FableVulkanEnhanced.ini`).

| Where | Code | Row built from | Page |
|---|---|---|---|
| Main menu → Video Options | `src/ui/frontend_video.cpp` | `UI_OPTIONS_TEXT_SLIDER_WHOLE_VIBRATION` (frontend.bin) | `UI_FRONTEND_LIST_VIDEO_MENU`, scrolls with the selection (`src/ui/row_window.*`) |
| In game, Esc → Options → Video Options | `src/ui/pc_video.cpp` | `PC_OPTIONS_TEXT_SLIDER_WHOLE_DECALS` (game.bin) | `PC_VIDEO_PREFS_LIST`, 18 rows, mouse wheel and scroll thumb |

## Text slider values

`CTextSlider::Update` (0x548AF0) refreshes the shown value by putting item `+0x15C` in state 3 and
then item `+0x160` in state 1. Before a page activates, `nui::PresetSliderIndex` writes all the index
fields (as `RevertValue` does). Once the page is on screen, `nui::ChangeSliderIndex` must leave the
previously shown item in `+0x160`. Writing the same index to both fields fades every value out.

## Controller pause menu

`CTCInGameMenu::OpenInGameMenuPC` (0x4830A1) builds `UI_LIST_PAUSE_MENU`. Its list initialisation call
(0x484ED2) is redirected (`src/ui/pause_menu.cpp`) so that, just before it runs, the console's Xbox
Live entry (whose actions do nothing on the PC) is taken out of the selectable entries and hidden.

## CList internals used

| Offset | Contents |
|---|---|
| `+0x164` / `+0x168` | Selectable entries |
| `+0x1C8` | One flag byte per entry |
| `+0x17C` | Twelve-byte offsets per entry |
| `+0xE4` | The entries' indices among the children (`+0xB0`) |
| `+0x15C` | Selection |

`nui::TakeOutOfEntries` and `nui::ReplaceEntry` keep these in step, and are only used before the list
is initialised.

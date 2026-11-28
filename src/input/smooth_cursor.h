// Smooth Menu Cursor + UI Refresh Rate.
//
// Retail: in-game NUISystem menus (Options, inventory, quest screens, ...) move their
// CMouseCursor only when the world update dispatches a mouse-move event (EEvent 0x19,
// CMouseCursor::ProcessEvent 0x55C6F0), i.e. at 15 Hz. FableUIFix raised that rate by
// running the update more often, which is what crashed at high rates.
//
// Here the menu logic keeps its retail timing. Every rendered frame (capped at the UI
// Refresh Rate) the cursor is shown at
//     authoritative position + (mouse motion queued since the last world update) * gain
// using the cursor's own move-and-clamp code path (the original ProcessEvent with a
// temporary delta). When the real world update delivers its event the cursor is first put
// back at the authoritative position, then the game applies the real delta exactly as in
// retail - so the logical cursor, hover tests and clicks always end where retail would.
// The gain (event units per mouse count) is measured from the game's own events, so the
// game's sensitivity and UI scaling are respected without hard-coding them.
#pragma once

namespace fve {
void InstallSmoothCursor();
void SmoothCursorFrame();   // once per presented frame
}  // namespace fve

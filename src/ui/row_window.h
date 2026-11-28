// A list page that shows a fixed number of rows and scrolls through more.
//
// The game's option pages hold as many rows as their frame shows. With the mod's rows added,
// the page keeps showing that many: the rows in the window are placed one pitch apart from the
// first row's position, the others are hidden (skipped by the list's Draw), moved away from the
// mouse and have their screen primitives released. The window follows the list's selection
// whenever it moves (and the mouse wheel in between), so
// the controller, keyboard and the list's own scrolling code move through every row.
#pragma once
#include "ui/nui.h"

namespace fve {

class RowWindow {
public:
    // `visible`: rows the page shows at once. Keeps the list itself from sliding (the game's
    // selection code slides an overfull list with ChangePositionDelta, frame and all).
    // `fallbackPitch`: row spacing to use when the list stacks its rows on one spot (lists that
    // are not scrolling lists in the game's data); 0 = wait for the list's own layout.
    void Attach(nui::Component* list, int visible, const char* tag, float fallbackPitch = 0.0f);
    void Detach();
    // A layout known in advance (first row position, row spacing) instead of learning it.
    void SetLayout(const nui::Vec2& base, float pitch);
    // The page is opening: back to the top; rows past the first page hidden until laid out.
    void Reset();
    // Per frame while the list exists. True once the layout is known.
    bool Update();
    // Leaving: the next opening starts at the first page (the rows fade out with the page).
    void Top();

    // Mouse wheel: move the window by `rows` (the selection is followed again when it moves).
    void Scroll(int rows) { m_window += rows; }
    void SetFirst(int row) { m_window = row; }   // scroll bar: show from this row (clamped on Update)

    nui::Component* list() const { return m_list; }
    const nui::Vec2& Base() const { return m_base; }
    float Pitch() const { return m_pitch; }
    int First() const { return m_window; }     // first row shown
    int Visible() const { return m_visible; }
    bool HaveLayout() const { return m_haveLayout; }

private:
    void Apply();
    nui::Component* m_list = nullptr;
    const char* m_tag = "";
    int m_visible = 0, m_window = 0, m_applied = -1;
    bool m_haveLayout = false;
    bool m_known = false;   // base and pitch learned (kept for the life of the list)
    nui::Vec2 m_base{};
    float m_pitch = 0.0f, m_fallbackPitch = 0.0f;
    int m_waited = 0;
    int m_lastSel = -1;
};

}  // namespace fve

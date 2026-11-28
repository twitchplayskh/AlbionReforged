#include "ui/row_window.h"

#include <cmath>
#include <vector>

#include "common/log.h"

namespace fve {
namespace {

#define TC __attribute__((thiscall))
constexpr uint32_t kChangePositionDelta = 0x0052EAF0;   // CComponent vtable +0x84
std::vector<nui::Component*> g_heldLists;

TC void ListMoveFilter(nui::Component* list, const nui::Vec2* d, float dur, int flags) {
    for (nui::Component* l : g_heldLists)
        if (l == list) return;
    reinterpret_cast<void(TC*)(nui::Component*, const nui::Vec2*, float, int)>(kChangePositionDelta)(list, d, dur, flags);
}

// Hidden rows are skipped by the list's Draw, but the 2D renderer keeps showing the screen
// primitives they registered last, so hiding also releases them (the game rebuilds them when
// the row draws again).
void Hide(nui::Component* c) {
    nui::SetHidden(c, true);
    nui::ReleasePrimitives(c);
}

uint32_t ListState(nui::Component* list) { return *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(list) + 0x14C); }

}  // namespace

void RowWindow::Attach(nui::Component* list, int visible, const char* tag, float fallbackPitch) {
    Detach();
    m_fallbackPitch = fallbackPitch;
    m_list = list;
    m_known = false;
    m_visible = visible > 0 ? visible : 1;
    m_tag = tag;
    if (nui::ReplaceSlot(list, 0x84, (void*)&ListMoveFilter)) g_heldLists.push_back(list);
    else FVE_LOG("%s: could not hold the list in place", tag);
    Reset();
}

void RowWindow::Detach() {
    for (size_t i = 0; i < g_heldLists.size(); ++i)
        if (g_heldLists[i] == m_list) g_heldLists.erase(g_heldLists.begin() + i--);
    m_list = nullptr;
    m_haveLayout = false;
}

void RowWindow::SetLayout(const nui::Vec2& base, float pitch) {
    m_base = base;
    m_pitch = pitch;
    m_known = true;
}

void RowWindow::Reset() {
    m_window = 0;
    m_applied = -1;
    m_haveLayout = false;
    m_waited = 0;
    m_lastSel = -1;
    if (!m_list) return;
    const int n = nui::EntryCount(m_list);
    for (int i = m_visible; i < n; ++i) Hide(nui::Entry(m_list, i));
}

void RowWindow::Top() {
    // Only forget the place: re-placing rows now would force them visible while the page fades.
    m_window = 0;
    m_applied = -1;
    m_haveLayout = false;
    m_waited = 0;
    m_lastSel = -1;
}

bool RowWindow::Update() {
    if (!m_list) return false;
    const int total = nui::EntryCount(m_list);
    if (!m_haveLayout) {
        for (int i = m_visible; i < total; ++i) Hide(nui::Entry(m_list, i));
        if (ListState(m_list) != 3 || total < 2) return false;
        // Learned once per list: our rows are moved afterwards, so their positions never teach
        // the layout again.
        if (!m_known) {
            const nui::Vec2 a = nui::Position(nui::Entry(m_list, 0)), b = nui::Position(nui::Entry(m_list, 1));
            float pitch = b.y - a.y;
            if (pitch <= 1.0f) {   // not placed yet - or a list that leaves its rows on one spot
                if (m_fallbackPitch <= 0.0f || ++m_waited < 3) return false;
                pitch = m_fallbackPitch;
            }
            m_base = a;
            m_pitch = pitch;
            m_known = true;
            FVE_LOG("%s: rows from %.0f,%.0f, %.0f apart, %d of %d on the page", m_tag, a.x, a.y, m_pitch, m_visible, total);
        }
        m_haveLayout = true;
        m_applied = -1;
    }
    const int sel = nui::SelectedEntry(m_list);
    if (sel >= 0 && sel < total && sel != m_lastSel) {   // follow the selection when it moves
        if (sel < m_window) m_window = sel;
        if (sel >= m_window + m_visible) m_window = sel - m_visible + 1;
    }
    m_lastSel = sel;
    if (m_window > total - m_visible) m_window = total > m_visible ? total - m_visible : 0;
    if (m_window < 0) m_window = 0;
    Apply();
    return true;
}

void RowWindow::Apply() {
    const int total = nui::EntryCount(m_list);
    // A state change animates a row back to its data position; put such rows back.
    bool moved = false;
    for (int i = 0; i < total && !moved; ++i) {
        const int slot = i - m_window;
        const float want = slot >= 0 && slot < m_visible ? m_base.y + m_pitch * (float)slot : -4000.0f;
        moved = std::fabs(nui::Position(nui::Entry(m_list, i)).y - want) > m_pitch * 0.5f;
    }
    if (m_window == m_applied && !moved) return;
    const bool scrolled = m_window != m_applied;
    m_applied = m_window;
    for (int i = 0; i < total; ++i) {
        nui::Component* c = nui::Entry(m_list, i);
        const int slot = i - m_window;
        const bool on = slot >= 0 && slot < m_visible;
        nui::SetHidden(c, !on);
        if (on) {
            nui::SetPosition(c, {m_base.x, m_base.y + m_pitch * (float)slot});
            // Activating a list fades out (alpha 0) the entries outside its area.
            nui::ShowIfFaded(c);
            // Screen primitives are not refreshed while a row is off screen; dropping them makes
            // the game rebuild them at the row's new place.
            if (scrolled) nui::ReleasePrimitives(c);
        } else {
            nui::SetPosition(c, {m_base.x, -4000.0f});
            nui::ReleasePrimitives(c);
        }
    }
}

}  // namespace fve

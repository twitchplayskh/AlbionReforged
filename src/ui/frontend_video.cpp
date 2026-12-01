// The mod's settings in the main menu's Video Options (UI_FRONTEND_SCREEN_VIDEO_OPTIONS_PC,
// list UI_FRONTEND_LIST_VIDEO_MENU), below the game's own rows.
//
// Rows are built from the front end's own On/Off row that the PC never shows (the console's
// vibration row) and added to the list's selectable entries, so the controller, keyboard and
// mouse treat them like the retail rows. The page shows as many rows as the game's and scrolls
// with the selection (RowWindow). Changes are saved as they are made (SettingsRows).
#include "ui/frontend_video.h"

#include <windows.h>

#include "common/log.h"
#include "input/dinput_hook.h"
#include "input/frontend_pad.h"
#include "renderer/ui_scale.h"
#include "ui/row_window.h"
#include "ui/settings_rows.h"

namespace fve {
namespace {

constexpr RowStyle kStyle = {
    "UI_OPTIONS_TEXT_SLIDER_WHOLE_VIBRATION", "UI_OPTIONS_SLIDER_TEXT_VIBRATION", "UI_OPTIONS_VIBRATION_TEXT_SLIDER",
    "UI_OPTIONS_TEXT_SLIDER_ITEM_TEMPLATE", /*frontEnd*/ true, /*initialise*/ true};

SettingsRows g_rows;
RowWindow g_window;
nui::Component* g_list = nullptr;
bool g_up = false;   // the page is on screen and its rows have their baseline
bool g_open = false; // between the page opening (5) and closing (6)
ULONGLONG g_lastUpdate = 0;   // GetTickCount64 of the list's last update
bool g_cleared = true;

// Scroll bar right of the rows, built from the front end's own graphics: its round scroll
// buttons (the save and key lists' arrows, FE_SCROLL_UP/DOWN) at the ends, the options slider
// track (FE_OPTIONS_HORIZONTAL_BAR) stretched between them as the track, and the dialog frame's
// light edge (UI_TABLE_TEST_V_L) stretched as the thumb, sized to the share of rows on the page.
// Click the buttons to move a row, click the track to move a page, or drag the thumb.
// Sizes in menu units (one texel at zoom 1), measured from the textures in frontend.big:
constexpr float kButton = 32.0f;            // scroll button sprite, circle drawn in 3..28
constexpr float kTrackSpriteW = 16.0f, kTrackPadY = 4.0f, kTrackVisibleH = 24.0f;   // 16 x 32, rows 4..27
constexpr float kTrackW = 8.0f;
constexpr float kThumbSprite = 8.0f, kThumbW = 14.0f;   // 8 x 8, columns 0..6 drawn
struct Part { nui::CountedPtr c; bool shown = false; };
Part g_upButton, g_downButton, g_track, g_thumb;
bool g_haveBar = false;
// geometry as last placed (list coordinates)
float g_barX = 0, g_barTop = 0, g_barBottom = 0, g_trackTop = 0, g_trackLen = 0, g_thumbY = 0, g_thumbLen = 0;
bool g_dragging = false, g_wasDown = false;
float g_grab = 0;

bool MakePart(Part& p, const char* def) {
    nui::Component* c = nui::CreateFrontEndComponent(def);
    if (!c) { FVE_LOG("fe-video: %s not available", def); return false; }
    p.c = nui::MakeCounted(c);
    nui::CountedPtr add = nui::Copy(p.c);
    nui::AddChild(g_list, add);
    nui::Release(add);
    nui::Initialise(c);
    nui::SetHidden(c, true);
    nui::SetPosition(c, {0.0f, -4000.0f});
    return true;
}

void ShowPart(Part& p, bool show, const nui::Vec2& at) {
    if (!p.c.ptr) return;
    if (show) {
        nui::SetPosition(p.c.ptr, at);
        if (!p.shown) {
            nui::SetHidden(p.c.ptr, false);
            nui::ShowIfFaded(p.c.ptr);
        }   // a drawn sprite follows its position and zoom; releasing it here made it vanish
    } else if (p.shown) {
        nui::SetHidden(p.c.ptr, true);
        nui::ReleasePrimitives(p.c.ptr);
        nui::SetPosition(p.c.ptr, {0.0f, -4000.0f});
    }
    p.shown = show;
}

void MakeScrollParts() {
    // Track and thumb first, so the buttons draw over the track's ends.
    g_haveBar = MakePart(g_track, "UI_OPTIONS_HORIZONTAL_BAR") & MakePart(g_thumb, "UI_TABLE_DIALOG_SPRITE_V_L") &
                MakePart(g_upButton, "UI_REDEFINER_LIST_ARROW_UP") & MakePart(g_downButton, "UI_REDEFINER_LIST_ARROW_DOWN");
    FVE_LOG("fe-video: scroll bar %s", g_haveBar ? "added" : "NOT added (a part is missing)");
}

void HideArrows() {
    for (Part* p : {&g_track, &g_thumb, &g_upButton, &g_downButton}) ShowPart(*p, false, {});
    g_dragging = false;
}

int MaxFirst() {
    const int total = nui::EntryCount(g_list), vis = g_window.Visible();
    return total > vis ? total - vis : 0;
}

void PlaceArrows() {
    if (!g_haveBar) return;
    const int first = g_window.First(), vis = g_window.Visible(), maxFirst = MaxFirst();
    if (maxFirst == 0) { HideArrows(); return; }
    // Before the page's first layout is learned, the retail layout (first row at 0,0, 30 apart):
    // the bar then shows while the page is still fading in.
    const bool known = g_window.Pitch() > 1.0f;
    const nui::Vec2 b = known ? g_window.Base() : nui::Vec2{0.0f, 0.0f};
    const float p = known ? g_window.Pitch() : 30.0f;
    g_barX = b.x + 490.0f;   // clear of the rows' right-hand buttons
    g_barTop = b.y - 6.0f;
    g_barBottom = b.y + p * (float)vis - 2.0f;
    g_trackTop = g_barTop + kButton - 2.0f;             // the thumb moves between the buttons
    g_trackLen = (g_barBottom - kButton + 2.0f) - g_trackTop;
    const int total = nui::EntryCount(g_list);
    g_thumbLen = g_trackLen * (float)vis / (float)total;
    if (g_thumbLen < 16.0f) g_thumbLen = 16.0f;
    g_thumbY = g_trackTop + (g_trackLen - g_thumbLen) * (float)first / (float)maxFirst;
    static int lastFirst = -1;
    static float lastTop = -1;
    if (g_thumb.shown && first == lastFirst && g_barTop == lastTop) return;   // unchanged
    lastFirst = first;
    lastTop = g_barTop;
    const float cx = g_barX + kButton * 0.5f;   // centre line of the buttons
    // The track runs from the up button's centre to the down button's centre (hidden under them).
    const float railTop = g_barTop + kButton * 0.5f, railLen = (g_barBottom - kButton * 0.5f) - railTop;
    const float zy = railLen / kTrackVisibleH;
    nui::SetZoom(g_track.c.ptr, {kTrackW / kTrackSpriteW, zy});
    nui::SetZoom(g_thumb.c.ptr, {kThumbW / 7.0f, g_thumbLen / kThumbSprite});
    ShowPart(g_track, true, {cx - kTrackW * 0.5f, railTop - kTrackPadY * zy});
    ShowPart(g_thumb, true, {cx - kThumbW * 0.5f, g_thumbY});
    ShowPart(g_upButton, true, {g_barX, g_barTop});
    ShowPart(g_downButton, true, {g_barX, g_barBottom - kButton});
}

// Mouse on the bar.
void BarMouse() {
    const bool down = (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
    const bool pressed = down && !g_wasDown;
    g_wasDown = down;
    if (!down) g_dragging = false;
    if (!g_haveBar || !g_thumb.shown) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != GetCurrentProcessId()) return;
    float cx, cy;
    if (!FrontEndCursor(&cx, &cy)) return;
    // The pointer is in 2D screen pixels; menus are laid out on a 640 x 480 screen.
    int sw = 640, sh = 480;
    UiScreenSize2D(sw, sh);
    const nui::Vec2 lp = nui::Position(g_list);   // the list's place on the menu screen
    const float x = cx * 640.0f / (float)sw - lp.x, y = cy * 480.0f / (float)sh - lp.y;
    const int maxFirst = MaxFirst();
    if (pressed) {
        static int logged = 0;
        if (logged++ < 20)
            FVE_LOG("fe-video: click at %.0f,%.0f in list space (pointer %.0f,%.0f on %dx%d; bar x %.0f-%.0f, y %.0f-%.0f)",
                    x, y, cx, cy, sw, sh, g_barX, g_barX + kButton, g_barTop, g_barBottom);
        if (x < g_barX - 4.0f || x > g_barX + kButton + 4.0f || y < g_barTop || y > g_barBottom) return;
        if (y < g_trackTop) g_window.Scroll(-1);
        else if (y > g_trackTop + g_trackLen) g_window.Scroll(1);
        else if (y >= g_thumbY && y <= g_thumbY + g_thumbLen) { g_dragging = true; g_grab = y - g_thumbY; }
        else g_window.Scroll(y < g_thumbY ? -g_window.Visible() : g_window.Visible());
        return;
    }
    if (g_dragging && g_trackLen > g_thumbLen) {
        const float t = (y - g_grab - g_trackTop) / (g_trackLen - g_thumbLen);
        int row = (int)(t * (float)maxFirst + 0.5f);
        row = row < 0 ? 0 : row > maxFirst ? maxFirst : row;
        g_window.SetFirst(row);
    }
}

// Takes our rows' screen primitives off the screen. The 2D renderer keeps showing what a
// component registered until it is released, so rows that stop being drawn without fading out
// first (the page closed while it was still opening) stayed on screen.
void ClearRows(const char* why) {
    if (g_cleared) return;
    g_cleared = true;
    int n = 0;
    for (auto& r : g_rows.rows()) n += nui::ReleasePrimitives(r.row.ptr);
    HideArrows();
    FVE_LOG("fe-video: rows taken off the screen (%s, %d primitives)", why, n);
}

void SaveNow(const char* why) {
    if (!g_up) return;
    if (const int n = g_rows.SaveChanges()) FVE_LOG("fe-video: %d setting(s) saved (%s)", n, why);
}

}  // namespace

void FrontEndVideoListState(void* listPtr, int state) {
    auto* list = static_cast<nui::Component*>(listPtr);
    if (list == g_list && state == 0) ClearRows("page closed");
    if (list == g_list && (state == 6 || state == 0)) {
        SaveNow("page closed");
        g_up = false;
        g_open = false;
        HideArrows();   // they do not fade with the page
        if (state == 6) g_window.Top();
    }
    if (state != 5 || !nui::Available()) return;
    // Back in the main menu after playing, the front end has been rebuilt: a new Video Options list.
    // The old one went with the old front end; our references to its parts are left alone (the
    // game may still point at them) and everything is built again for the new list.
    if (g_list && list != g_list) {
        g_rows.Retire();
        g_window.Detach();
        for (Part* p : {&g_track, &g_thumb, &g_upButton, &g_downButton}) *p = Part{};
        g_haveBar = false;
        g_dragging = false;
        g_up = false;
        g_list = nullptr;
        g_cleared = true;
        FVE_LOG("fe-video: new Video Options list (front end rebuilt)");
    }
    if (!g_list || list == g_list) g_open = true;
    *reinterpret_cast<int*>(static_cast<uint8_t*>(list) + 0x15C) = 0;   // always open on the first row
    if (!g_list) {
        const int retail = nui::EntryCount(list);
        if (!g_rows.Create(kStyle, "fe-video")) return;
        g_rows.AddTo(list);
        g_list = list;
        g_window.Attach(list, retail, "fe-video");
        MakeScrollParts();
        FVE_LOG("fe-video: %u settings added below %d video rows", (unsigned)g_rows.rows().size(), retail);
    } else if (list == g_list) {
        g_rows.ShowCurrentValues();
        g_window.Reset();
    }
}

void FrontEndVideoFrame(void* list) {
    if (list != g_list || !g_list) return;
    g_lastUpdate = GetTickCount64();
    g_cleared = false;
    const bool laidOut = g_window.Update();
    if (g_open) PlaceArrows();
    if (!laidOut) return;
    if (!g_up) {
        g_up = true;
        g_rows.TakeBaseline();
        return;
    }
    SaveNow("changed");
}

void FrontEndVideoPresent() {
    // Mouse wheel over the open page scrolls it (one row per notch).
    if (g_open && g_list && GetTickCount64() - g_lastUpdate < 250) {
        static long acc = 0;
        const long w = MouseQueue::Get().TakeWheel();
        acc += w;
        int rows = 0;
        while (acc >= 120) { --rows; acc -= 120; }
        while (acc <= -120) { ++rows; acc += 120; }
        if (w > 0 && w < 120 && rows == 0) { --rows; acc = 0; }   // high-resolution wheels
        if (w < 0 && w > -120 && rows == 0) { ++rows; acc = 0; }
        if (rows) g_window.Scroll(rows);
        BarMouse();
    } else {
        g_dragging = false;
    }
    // The list's update runs every frame while its screen is up; a quarter of a second without
    // one means the page has gone.
    if (g_list && !g_cleared && GetTickCount64() - g_lastUpdate > 250) ClearRows("page no longer updated");
}

void FrontEndVideoCommit() { SaveNow("Apply"); }

bool FrontEndVideoShowAspect(int value) {
    if (!g_open || !g_list || GetTickCount64() - g_lastUpdate > 250) return false;
    nui::Component* s = nui::FindChild(g_list, "UI_OPTIONS_SCREEN_ASPECT_RATIO_TEXT_SLIDER");
    if (!s) return false;
    nui::ChangeSliderIndex(s, value);
    return true;
}

bool FrontEndVideoShowResolution(int value) {
    if (!g_open || !g_list || GetTickCount64() - g_lastUpdate > 250) return false;
    nui::Component* s = nui::FindChild(g_list, "UI_OPTIONS_RESOLUTION_TEXT_SLIDER");
    if (!s) return false;
    nui::ChangeSliderIndex(s, value);
    return true;
}

}  // namespace fve

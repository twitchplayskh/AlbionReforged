#include "menu/xbox_ui.h"
#include "common/log.h"
#include "hooks/patch.h"

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <map>
#include <utility>

namespace fve {
namespace {

#define TC __attribute__((thiscall))

// CComponent accessors (shared by every component vtable, slots +0x1D0 / +0x1D4).
constexpr uint32_t kUseRelativeZoom = 0x0052F3A0;      // (flags+0x12E >> 6) & 1
constexpr uint32_t kUseRelativePosition = 0x0052F3B0;  // flags+0x12E >> 7
// Coordinate conversions, thiscall(Vec2* out, float x, float y), ret 8.
constexpr uint32_t kScreenToDesign = 0x0052E530;
constexpr uint32_t kDesignToScreen = 0x0052E580;

const uint8_t kZoomBytes[] = {0x33, 0xC0, 0x8A, 0x81, 0x2E, 0x01, 0x00, 0x00, 0xC1, 0xE8, 0x06};
const uint8_t kPosBytes[] = {0x0F, 0xB6, 0x81, 0x2E, 0x01, 0x00, 0x00, 0xC1, 0xE8, 0x07, 0xC3};
const uint8_t kS2DBytes[] = {0x83, 0xEC, 0x08, 0xD9, 0x44, 0x24, 0x0C, 0x8B, 0xC1};
const uint8_t kD2SBytes[] = {0x83, 0xEC, 0x08, 0xD9, 0x44, 0x24, 0x0C, 0x8B, 0xC1};

uint8_t& RelCoords() { return *reinterpret_cast<uint8_t*>(0x013B8768); }
float ScreenW() { return *reinterpret_cast<float*>(0x013B876C); }
float ScreenH() { return *reinterpret_cast<float*>(0x013B8770); }
float DesignW() { return *reinterpret_cast<float*>(0x01375CD4); }
float DesignH() { return *reinterpret_cast<float*>(0x01375CD8); }

bool g_on = true;

// Which accessor answered "yes" on our behalf just before a conversion call.
enum Kind { kNone, kZoom, kPos };
Kind g_kind = kNone;
uint32_t g_kindSite = 0;   // return address of the accessor call that set g_kind
void* g_kindComp = nullptr;  // the component the accessor was asked about
// Diagnostics: (accessor site, conversion return address) -> count; conversion 0 = none followed.
std::map<std::pair<uint32_t, uint32_t>, unsigned> g_pairs;
void Note(uint32_t conv) {
    if (g_kind != kNone) ++g_pairs[{g_kindSite, conv}];
}

// Return addresses of the conversion calls that directly follow an accessor test.
const uint32_t kZoomSites[] = {0x0052ED4D, 0x0052F83E};
const uint32_t kPosSitesD2S[] = {0x0052EEFE, 0x005301AE, 0x00531C6C, 0x00531C97, 0x00531D83, 0x00531DC8,
                                 0x00531FAA, 0x00531FC8, 0x005320C2, 0x005320F9, 0x00532326, 0x0053234A,
                                 0x00532468, 0x005324A5};
// Of those, the call sites that convert a position difference (CList::CanMove): scale only.
const uint32_t kPosSitesDelta[] = {0x0053782E, 0x005378A0};
// Of those, the call sites whose caller then multiplies the result by the component's inherited
// zoom (+0x110/+0x114): the conversion must pre-divide so the product lands where it should.
const uint32_t kPosSitesTimesZoom[] = {0x00531C97, 0x00531DC8, 0x00531FC8, 0x005320F9, 0x0053234A, 0x005324A5};
const uint32_t kPosSitesS2D[] = {0x0052EA70, 0x0052EB30};

template <size_t N>
bool In(uint32_t a, const uint32_t (&t)[N]) {
    for (uint32_t v : t)
        if (v == a) return true;
    return false;
}

uint8_t* P(void* c) { return reinterpret_cast<uint8_t*>(c); }
void* ParentOf(void* c) {
    void* p = *reinterpret_cast<void**>(P(c) + 0x118);
    return p ? p : *reinterpret_cast<void**>(P(c) + 0xC8);
}
bool VCall(void* c, uint32_t slot) {
    return reinterpret_cast<bool(TC*)(void*)>((*reinterpret_cast<uint32_t**>(c))[slot / 4])(c);
}

// True when `c` anchors an Xbox screen: it has no parent (or is marked absolute) and the top of
// its tree is a UI_* definition that does not already ask for relative coordinates.
bool XboxTree(void* c) {
    void* top = c;
    for (int i = 0; i < 32; ++i) {
        void* p = ParentOf(top);
        if (!p) break;
        top = p;
    }
    if (P(top)[0x12E] & 0xC0) return false;
    auto* data = *reinterpret_cast<char***>(P(top) + 0x20);
    const char* n = data ? *data : nullptr;
    // UI_MOUSE_POINTER is the PC mouse cursor, not a console screen.
    return n && n[0] == 'U' && n[1] == 'I' && n[2] == '_' && strcmp(n, "UI_MOUSE_POINTER") != 0;
}

bool XboxAnchor(void* c, uint32_t absoluteSlot) {
    void* parent = ParentOf(c);
    if (parent && !VCall(c, absoluteSlot)) return false;
    return XboxTree(c);
}

// Reads one int from a component's definition (vtable +0x1B0 hands out a counted reference).
int DefInt(void* c, uint32_t off) {
    void* hold = nullptr;
    auto** pp = reinterpret_cast<uint8_t**(TC*)(void*, void**)>((*reinterpret_cast<uint32_t**>(c))[0x1B0 / 4])(c, &hold);
    const int v = (pp && *pp) ? *reinterpret_cast<int*>(*pp + off) : 0;
    if (hold) {
        int* rc = reinterpret_cast<int*>(P(hold) + 4);
        if (--*rc == 0) reinterpret_cast<void(TC*)(void*)>((*reinterpret_cast<uint32_t**>(hold))[1])(hold);
    }
    return v;
}

TC uint32_t UseRelativeZoom(void* c) {
    const uint32_t native = (P(c)[0x12E] >> 6) & 1;
    Note(0);
    g_kind = kNone;
    if (native || !g_on || !RelCoords()) return native;
    if (!XboxAnchor(c, 0x19C)) return 0;
    g_kind = kZoom;
    g_kindComp = c;
    g_kindSite = (uint32_t)__builtin_return_address(0);
    return 1;
}

TC uint32_t UseRelativePosition(void* c) {
    const uint32_t native = P(c)[0x12E] >> 7;
    Note(0);
    g_kind = kNone;
    if (native || !g_on || !RelCoords()) return native;
    if (!XboxAnchor(c, 0x198)) return 0;
    g_kind = kPos;
    g_kindComp = c;
    g_kindSite = (uint32_t)__builtin_return_address(0);
    return 1;
}

struct Vec2 { float x, y; };

void Uniform(float& s, float& ox, float& oy) {
    const float sx = ScreenW() / DesignW(), sy = ScreenH() / DesignH();
    s = sx < sy ? sx : sy;
    ox = (ScreenW() - DesignW() * s) * 0.5f;
    oy = (ScreenH() - DesignH() * s) * 0.5f;
}

void DivideByInheritedZoom(float& x, float& y) {
    if (!g_kindComp) return;
    const float kx = *reinterpret_cast<float*>(P(g_kindComp) + 0x110);
    const float ky = *reinterpret_cast<float*>(P(g_kindComp) + 0x114);
    if (kx > 1e-4f) x /= kx;
    if (ky > 1e-4f) y /= ky;
}

DWORD g_xbDrawnAt = 0;   // last time a console screen was laid out (for the 4:3 clip)

TC Vec2* DesignToScreen(Vec2* out, float x, float y) {
    const uint32_t ret = (uint32_t)__builtin_return_address(0);
    Note(ret);
    const Kind k = g_kind;
    g_kind = kNone;
    if (RelCoords()) {
        if (k == kPos && In(ret, kPosSitesDelta)) {
            float s, ox, oy;
            Uniform(s, ox, oy);
            x *= s;
            y *= s;
        } else if ((k == kZoom && In(ret, kZoomSites)) || (k == kPos && In(ret, kPosSitesD2S))) {
            g_xbDrawnAt = GetTickCount();
            float s, ox, oy;
            Uniform(s, ox, oy);
            if (k == kZoom) { x *= s; y *= s; }
            else {
                x = x * s + ox;
                y = y * s + oy;
                if (In(ret, kPosSitesTimesZoom)) DivideByInheritedZoom(x, y);
            }
        } else {
            x = x / DesignW() * ScreenW();
            y = y / DesignH() * ScreenH();
        }
    }
    out->x = x;
    out->y = y;
    return out;
}

TC Vec2* ScreenToDesign(Vec2* out, float x, float y) {
    const uint32_t ret = (uint32_t)__builtin_return_address(0);
    Note(ret | 0x80000000u);
    const Kind k = g_kind;
    g_kind = kNone;
    if (RelCoords()) {
        if (k == kPos && In(ret, kPosSitesS2D)) {
            // ChangePosition (0x52EA70) is called with definition positions (design units:
            // unchanged). ChangePositionDelta (0x52EB30) gets scroll steps the list computed in
            // screen units, so only the scale is undone.
            if (ret == 0x0052EB30) {
                float s, ox, oy;
                Uniform(s, ox, oy);
                x /= s;
                y /= s;
            }
        } else {
            x = x / ScreenW() * DesignW();
            y = y / ScreenH() * DesignH();
        }
    }
    out->x = x;
    out->y = y;
    return out;
}

}  // namespace

// ---- Inlined conversions -------------------------------------------------------------------
// CComponent::Update (0x531EC0) and UpdateZoom (0x52F5C0) convert design->screen inline instead
// of calling 0x52E580. Each block is redirected to a thunk that asks UniformInline* below.
extern "C" {
float fve_xbox_inline_x = 0, fve_xbox_tmp = 0, fve_xbox_fx = 1, fve_xbox_fy = 1;

void fve_xbox_inline_pos_z(const float* in, float* outY);
void fve_xbox_inline_pos(const float* in, float* outY) {
    Note(1);
    const Kind k = g_kind;
    const uint32_t site = g_kindSite;
    g_kind = kNone;
    float x = in[0], y = in[1];
    if (k == kPos && (site == 0x005328BB || site == 0x00532A4A)) {
        float s, ox, oy;
        Uniform(s, ox, oy);
        x = x * s + ox;
        y = y * s + oy;
    } else {
        x = x / DesignW() * ScreenW();
        y = y / DesignH() * ScreenH();
    }
    fve_xbox_inline_x = x;
    *outY = y;
}
// Variant for the inlined blocks whose result is then multiplied by +0x110/+0x114.
void fve_xbox_inline_pos_z(const float* in, float* outY) {
    const bool ours = g_kind == kPos && (g_kindSite == 0x005328BB || g_kindSite == 0x00532A4A);
    fve_xbox_inline_pos(in, outY);
    if (ours) DivideByInheritedZoom(fve_xbox_inline_x, *outY);
}

void fve_xbox_zoom_factors() {
    Note(2);
    const Kind k = g_kind;
    const uint32_t site = g_kindSite;
    g_kind = kNone;
    if (k == kZoom && site == 0x0052F79C) {
        float s, ox, oy;
        Uniform(s, ox, oy);
        fve_xbox_fx = fve_xbox_fy = s;
    } else {
        fve_xbox_fx = ScreenW() / DesignW();
        fve_xbox_fy = ScreenH() / DesignH();
    }
}
// CList visible-window maths (0x5379F5 / CanMove) through the scalar converters 0x52E470 (x)
// and 0x52E4D0 (y). The window comes from definition ints +0x14C..+0x158 (left, top, right,
// bottom) and is compared with the children's converted rectangles, so it must match them.
float fve_xbox_scalar(int axis, void* list, uint32_t ret, float v) {
    if (!RelCoords()) return v;
    const float def = axis ? v / DesignH() * ScreenH() : v / DesignW() * ScreenW();
    if (!g_on || !list || !XboxTree(list)) return def;
    float s, ox, oy;
    Uniform(s, ox, oy);
    switch (ret) {
        case 0x00537B79: return v * s + ox;
        case 0x00537B8E: return v * s + oy;
        case 0x00537BA3: { const float L = (float)DefInt(list, 0x14C), R = (float)DefInt(list, 0x154); return R * s + ox + L - R; }
        case 0x00537BC7: { const float T = (float)DefInt(list, 0x150), B = (float)DefInt(list, 0x158); return B * s + oy + T - B; }
        case 0x0053785C: return v * s;
        default: return def;
    }
}
// CList visible-window test (0x5379F5, a PC addition: the console CList has no such test).
// On the console each row's opacity comes only from its distance to the selection
// (1 - d * fade, the definition's fade being 1/3: the selection +-2 show, the rest are
// transparent), set when the offsets are built and carried along by the carousel scroll.
// Xbox lists therefore always pass, and the fades the test would apply are skipped
// (fve_xb_FadeIn), so the console's own opacities stay in charge.
int fve_xbox_relax = 1;
int fve_xbox_contains(void* list, const float* r, const float* p, int site) {
    (void)site;
    if (fve_xbox_relax && g_on && list && XboxTree(list)) return 1;
    return p[0] >= r[0] && p[0] <= r[2] && p[1] >= r[1] && p[1] <= r[3];
}
// CList::SetSelectedChild (0x5360B1) moves the whole list a row at a time (ChangePositionDelta)
// when the new selection is flagged not visible. On the console the visible flags always cover
// the neighbours of the selection, so this only fires on PC (during the restore after a
// sub-screen, before the flags settle) and pushes the carousel off centre. Xbox lists skip it.
int fve_xbox_is_tree(void* c) { return (g_on && c && XboxTree(c)) ? 1 : 0; }
void fve_xb_SelShift();
void fve_xb_MaskOut();
void fve_xb_FadeIn();
void fve_xb_SaveFocus();
void fve_xb_SavedDlg(); void fve_xb_SavedText(); void fve_xb_SavedCb2(); void fve_xb_MgrAdd(); void fve_xb_MgrRem(); void fve_xb_MgrAdd2(); void fve_xb_MgrRem2(); void fve_xb_Disp1(); void fve_xb_Disp2(); void fve_xb_SvCb(); void fve_xb_SvSkipOk(); void fve_xb_SvSkipPause(); void fve_xb_SvSkipPlace();
// The console's own "game saved" dialog (its definitions are still in the PC game.bin).
extern const char fve_ui_saved_dlg[] = "UI_DIALOG_GAME_SAVED_GAME";
extern const char fve_ui_saved_text[] = "UI_GAME_SAVED_GAME_TEXT";
// Diagnostic: CList::SetSelectedChild (vtable +0x284) on Xbox lists, with its caller.
using SetSelFn = void(TC*)(void*, int);
SetSelFn g_origSetSel = reinterpret_cast<SetSelFn>(0x005360B1);
TC void SetSelectedLogged(void* list, int index) {
    if (list && XboxTree(list) && *reinterpret_cast<int*>(P(list) + 0x15C) != index) {
        auto* data = *reinterpret_cast<char***>(P(list) + 0x20);
        FVE_LOG("xboxui: SetSelectedChild %s %d -> %d from %08X", data && *data ? *data : "?",
                *reinterpret_cast<int*>(P(list) + 0x15C), index, (uint32_t)__builtin_return_address(0));
    }
    g_origSetSel(list, index);
}
void fve_xb_CP1(); void fve_xb_CP2();
void fve_xb_SX(); void fve_xb_SY();
void fve_xb_A(); void fve_xb_B(); void fve_xb_C(); void fve_xb_D(); void fve_xb_Ex(); void fve_xb_Ey();
}

#define FVE_XB_POS(name, in, out, back) FVE_XB_POSF(name, in, out, back, fve_xbox_inline_pos)
#define FVE_XB_POSF(name, in, out, back, fn)                \
    ".globl _" #name "\n_" #name ":\n"                      \
    "  fstp %st(0)\n"                                        \
    "  pushal\n"                                             \
    "  leal (32+" #out ")(%esp), %ecx\n"                     \
    "  leal (32+" #in ")(%esp), %eax\n"                      \
    "  pushl %ecx\n  pushl %eax\n"                           \
    "  call _" #fn "\n"                                      \
    "  addl $8, %esp\n"                                      \
    "  popal\n"                                              \
    "  flds _fve_xbox_inline_x\n"                            \
    "  pushl $" #back "\n  ret\n"

__asm__(FVE_XB_POS(fve_xb_A, 0x40, 0x84, 0x00532919)
        FVE_XB_POSF(fve_xb_B, 0x38, 0x74, 0x00532969, fve_xbox_inline_pos_z)
        FVE_XB_POS(fve_xb_C, 0x20, 0x54, 0x00532AA3)
        FVE_XB_POSF(fve_xb_D, 0x28, 0x9C, 0x00532B0B, fve_xbox_inline_pos_z)
        // CList visibility update (0x5379F5), branch for a row outside the visible band: the
        // row still fades out, but an Xbox list keeps it flagged visible. On the console every
        // row passed the window test; the selection logic (first/last visible row clamps,
        // whole-list shifts) depends on that, and only the fade should hide the far rows.
        ".globl _fve_xb_MaskOut\n_fve_xb_MaskOut:\n"
        "  pushl %eax\n  pushl %ecx\n  pushl %edx\n"
        "  pushl %esi\n  call _fve_xbox_is_tree\n  addl $4, %esp\n"
        "  movl %eax, %edx\n"
        "  movl 0x1c8(%esi), %eax\n"
        "  movl 0x70(%ebp), %ecx\n"
        "  movb %dl, (%ecx,%eax)\n"
        "  popl %edx\n  popl %ecx\n  popl %eax\n"
        "  ret\n"
        // CFrontEndManager save/load result dialogs (SaveGame 0x47E196 and four siblings) hand
        // focus back to the PC pause screen (+0xEC) without checking it exists. Saving from the
        // console Hero Save screen leaves it null, and the game crashed reading it. The console
        // code has no such step; skip it when the PC screen is absent.
        // SaveGame (0x47E196) builds the PC "game saved" dialog, which is driven by the mouse;
        // with a controller its OK handling crashed (0x55CB67). When the save came from the
        // console Hero Save screen (no PC pause screen at +0xEC) the console dialog is used, as
        // in the Xbox build (0x313AC9): UI_DIALOG_GAME_SAVED_GAME / UI_GAME_SAVED_GAME_TEXT.
        // Each thunk replaces one `push imm32` of the PC name.
        ".globl _fve_xb_SavedDlg\n_fve_xb_SavedDlg:\n"
        "  popl %eax\n"
        "  cmpl $0, 0xec(%esi)\n"
        "  jne 4f\n"
        "  pushl $_fve_ui_saved_dlg\n"
        "  jmp *%eax\n"
        "4:\n  pushl $0x012368D4\n"
        "  jmp *%eax\n"
        ".globl _fve_xb_SavedText\n_fve_xb_SavedText:\n"
        "  popl %eax\n"
        "  cmpl $0, 0xec(%esi)\n"
        "  jne 5f\n"
        "  pushl $_fve_ui_saved_text\n"
        "  jmp *%eax\n"
        "5:\n  pushl $0x012368BC\n"
        "  jmp *%eax\n"
        // The console dialog class (vtable 0x122FAF4, ctor 0x41CB70) has one callback, set by
        // slot 0x238 and run on accept; it has no 0x23C slot (the PC dialog's second callback),
        // so that call is skipped for it. Replaces `call [eax+0x23c]` at 0x47E466.
        // The PC save/load code hands the UI manager's input list (CManager vt+8, 0x55CA40) the
        // PC pause screen without checking it exists; in controller mode it doesn't, a null
        // entry goes in, and the next button press crashes in the dispatch loop (0x55CB67).
        ".globl _fve_xb_MgrAdd\n_fve_xb_MgrAdd:\n"
        "  movl $0x0055CA40, %eax\n  jmp 7f\n"
        ".globl _fve_xb_MgrRem\n_fve_xb_MgrRem:\n"
        "  movl $0x0055C9C0, %eax\n  jmp 7f\n"
        ".globl _fve_xb_MgrAdd2\n_fve_xb_MgrAdd2:\n"
        "  movl $0x0055CA90, %eax\n  jmp 7f\n"
        ".globl _fve_xb_MgrRem2\n_fve_xb_MgrRem2:\n"
        "  movl $0x0055CA00, %eax\n"
        "7:\n  cmpl $0, 4(%esp)\n"
        "  je 8f\n"
        "  jmp *%eax\n"
        "8:\n  ret $4\n"
        // Input dispatch loops over those lists (0x55CB64, 0x55CBA7): skip a null entry.
        ".globl _fve_xb_Disp1\n_fve_xb_Disp1:\n"
        "  movl 8(%esi), %ecx\n  testl %ecx, %ecx\n  jnz 1f\n"
        "  pushl $0x0055CB7A\n  ret\n"
        "1:\n  movl (%ecx), %eax\n  pushl %edi\n  call *8(%eax)\n"
        "  pushl $0x0055CB6D\n  ret\n"
        ".globl _fve_xb_Disp2\n_fve_xb_Disp2:\n"
        "  movl 8(%esi), %ecx\n  testl %ecx, %ecx\n  jnz 1f\n"
        "  pushl $0x0055CBBD\n  ret\n"
        "1:\n  movl (%ecx), %eax\n  pushl %edi\n  call *8(%eax)\n"
        "  pushl $0x0055CBB0\n  ret\n"
        // Console save flow (no PC pause screen at +0xEC), as the Xbox SaveGame (0x313AC9) does
        // it: the dialog's one callback is CloseInGameMenuViaGameEvent (0x47D21C, = Xbox
        // 0x313031 via 0x3137AE) instead of the PC SavedConfirmed; the PC OK-button wiring,
        // the PC pause-screen focus hand-back and the mouse-relative placement are skipped.
        // Only the dialog's own input registration (0x47E536..0x47E571, 0x47E5BE) is kept.
        ".globl _fve_xb_SvCb\n_fve_xb_SvCb:\n"
        "  movl $0x0047DB73, %ebx\n"
        "  cmpl $0, 0xec(%esi)\n  jne 1f\n"
        "  movl $0x0047D21C, %ebx\n"
        "1:\n  ret\n"
        ".globl _fve_xb_SvSkipOk\n_fve_xb_SvSkipOk:\n"
        "  cmpl $0, 0xec(%esi)\n  je 1f\n"
        "  movl 0xac(%esi), %eax\n  ret\n"
        "1:\n  movl $0x0047E536, (%esp)\n  ret\n"
        ".globl _fve_xb_SvSkipPause\n_fve_xb_SvSkipPause:\n"
        "  cmpl $0, 0xec(%esi)\n  je 1f\n"
        "  movl 0xec(%esi), %eax\n  ret\n"
        "1:\n  movl $0x0047E5BE, (%esp)\n  ret\n"
        ".globl _fve_xb_SvSkipPlace\n_fve_xb_SvSkipPlace:\n"
        "  cmpl $0, 0xec(%esi)\n  je 1f\n"
        "  movl $0x0041CC2B, %eax\n  jmp *%eax\n"
        "1:\n  movl $0x0047E642, (%esp)\n  ret\n"
        ".globl _fve_xb_SavedCb2\n_fve_xb_SavedCb2:\n"
        "  cmpl $0x0122FAF4, %eax\n"
        "  je 6f\n"
        "  jmp *0x23c(%eax)\n"
        "6:\n  ret $4\n"
        ".globl _fve_xb_SaveFocus\n_fve_xb_SaveFocus:\n"
        "  movl 0xec(%esi), %eax\n"
        "  testl %eax, %eax\n"
        "  jz 3f\n"
        "  leal 4(%eax), %ecx\n"
        "  movl (%ecx), %eax\n"
        "  pushl $0x19\n"
        "  call *0xc(%eax)\n"
        "3:\n  ret\n"
        // The window test's fade-in of a row (0x537E39, ChangeColour) - skipped for Xbox lists.
        ".globl _fve_xb_FadeIn\n_fve_xb_FadeIn:\n"
        "  pushl %eax\n  pushl %ecx\n  pushl %edx\n"
        "  pushl %esi\n  call _fve_xbox_is_tree\n  addl $4, %esp\n"
        "  testl %eax, %eax\n"
        "  popl %edx\n  popl %ecx\n  popl %eax\n"
        "  jnz 2f\n"
        "  jmp *0x98(%eax)\n"
        "2:\n  ret $0xc\n"
        ".globl _fve_xb_SelShift\n_fve_xb_SelShift:\n"
        "  pushl %eax\n  pushl %ecx\n  pushl %edx\n"
        "  pushl %ecx\n  call _fve_xbox_is_tree\n  addl $4, %esp\n"
        "  testl %eax, %eax\n"
        "  popl %edx\n  popl %ecx\n  popl %eax\n"
        "  jnz 1f\n"
        "  jmp *0x84(%eax)\n"
        "1:\n  ret $0xc\n"
        ".globl _fve_xb_CP1\n_fve_xb_CP1:\n"
        "  movl 4(%esp), %eax\n  pushl $1\n  pushl %eax\n  pushl %ecx\n  pushl %esi\n"
        "  call _fve_xbox_contains\n  addl $16, %esp\n  ret $4\n"
        ".globl _fve_xb_CP2\n_fve_xb_CP2:\n"
        "  movl 4(%esp), %eax\n  pushl $2\n  pushl %eax\n  pushl %ecx\n  pushl %esi\n"
        "  call _fve_xbox_contains\n  addl $16, %esp\n  ret $4\n"
        ".globl _fve_xb_SX\n_fve_xb_SX:\n"
        "  pushl %ecx\n  pushl %edx\n"
        "  pushl 12(%esp)\n"          // v
        "  pushl 12(%esp)\n"          // return address (shifted by the push above)
        "  pushl %esi\n  pushl $0\n"
        "  call _fve_xbox_scalar\n"
        "  addl $16, %esp\n"
        "  popl %edx\n  popl %ecx\n"
        "  ret $4\n"
        ".globl _fve_xb_SY\n_fve_xb_SY:\n"
        "  pushl %ecx\n  pushl %edx\n"
        "  pushl 12(%esp)\n"
        "  pushl 12(%esp)\n"
        "  pushl %esi\n  pushl $1\n"
        "  call _fve_xbox_scalar\n"
        "  addl $16, %esp\n"
        "  popl %edx\n  popl %ecx\n"
        "  ret $4\n"
        ".globl _fve_xb_Ex\n_fve_xb_Ex:\n"
        "  fstps _fve_xbox_tmp\n"
        "  pushal\n  call _fve_xbox_zoom_factors\n  popal\n"
        "  flds _fve_xbox_tmp\n"
        "  fmuls _fve_xbox_fx\n"
        "  pushl $0x0052F7B8\n  ret\n"
        ".globl _fve_xb_Ey\n_fve_xb_Ey:\n"
        "  fmuls _fve_xbox_fy\n"
        "  pushl $0x0052F7DC\n  ret\n");

namespace {

struct InlineSite { uint32_t at; uint32_t len; void (*thunk)(); uint8_t first[3]; };
const InlineSite kInline[] = {
    {0x005328F0, 0x29, &fve_xb_A, {0xDD, 0xD8, 0xD9}},
    {0x00532943, 0x26, &fve_xb_B, {0xDD, 0xD8, 0xD9}},
    {0x00532A7D, 0x26, &fve_xb_C, {0xDD, 0xD8, 0xD9}},
    {0x00532AE2, 0x29, &fve_xb_D, {0xDD, 0xD8, 0xD9}},
    {0x0052F7AC, 0x0C, &fve_xb_Ex, {0xD8, 0x35, 0xD4}},
    {0x0052F7D0, 0x0C, &fve_xb_Ey, {0xD8, 0x35, 0xD8}},
};

bool Jmp(uint32_t at, void* to) {
    uint8_t j[5] = {0xE9};
    const int32_t rel = (int32_t)((uint32_t)to - (at + 5));
    memcpy(j + 1, &rel, 4);
    return WriteCode(at, j, 5);
}

}  // namespace

void XboxUiEnable(bool on) { g_on = on; }
void XboxUiRelax(bool on) { fve_xbox_relax = on; }
void XboxUiStats() {
    for (auto& e : g_pairs) FVE_LOG("xboxui: accessor %08X -> conv %08X x%u", e.first.first, e.first.second, e.second);
    g_pairs.clear();
}
bool XboxUiEnabled() { return g_on; }

bool XboxUiOnScreen() { return GetTickCount() - g_xbDrawnAt < 200; }

bool XboxUiClip(float* left, float* right) {
    if (!g_on || !RelCoords() || GetTickCount() - g_xbDrawnAt > 200) return false;
    float s, ox, oy;
    Uniform(s, ox, oy);
    if (ox < 1.0f) return false;
    *left = ox / ScreenW();
    *right = (ox + DesignW() * s) / ScreenW();
    return true;
}

void InstallXboxUi() {
    if (!BytesEqual(kUseRelativeZoom, kZoomBytes, sizeof(kZoomBytes)) ||
        !BytesEqual(kUseRelativePosition, kPosBytes, sizeof(kPosBytes)) ||
        !BytesEqual(kScreenToDesign, kS2DBytes, sizeof(kS2DBytes)) ||
        !BytesEqual(kDesignToScreen, kD2SBytes, sizeof(kD2SBytes))) {
        FVE_LOG("xboxui: code not recognised, not installed");
        return;
    }
    const bool ok = Jmp(kUseRelativeZoom, reinterpret_cast<void*>(&UseRelativeZoom)) &&
                    Jmp(kUseRelativePosition, reinterpret_cast<void*>(&UseRelativePosition)) &&
                    Jmp(kScreenToDesign, reinterpret_cast<void*>(&ScreenToDesign)) &&
                    Jmp(kDesignToScreen, reinterpret_cast<void*>(&DesignToScreen));
    int inl = 0;
    for (const auto& site : kInline) {
        if (!BytesEqual(site.at, site.first, 3)) { FVE_LOG("xboxui: inline site %08X not recognised", site.at); continue; }
        uint8_t buf[0x30];
        memset(buf, 0x90, sizeof(buf));
        buf[0] = 0xE9;
        const int32_t rel = (int32_t)((uint32_t)site.thunk - (site.at + 5));
        memcpy(buf + 1, &rel, 4);
        if (WriteCode(site.at, buf, site.len)) ++inl;
    }
    const uint8_t kScalarX[] = {0xA0, 0x68, 0x87, 0x3B, 0x01, 0x84, 0xC0};
    const uint8_t kScalarY[] = {0xA0, 0x68, 0x87, 0x3B, 0x01, 0x84, 0xC0};
    int sc = 0;
    if (BytesEqual(0x0052E470, kScalarX, sizeof(kScalarX)) && Jmp(0x0052E470, reinterpret_cast<void*>(&fve_xb_SX))) ++sc;
    if (BytesEqual(0x0052E4D0, kScalarY, sizeof(kScalarY)) && Jmp(0x0052E4D0, reinterpret_cast<void*>(&fve_xb_SY))) ++sc;
    // UI manager input lists (+4, +0xC): add/remove ignore a null component.
    static VtableSlotPatch mgr1("ui mgr add", 0x01230134 + 0x08, 0x0055CA40, reinterpret_cast<void*>(&fve_xb_MgrAdd));
    static VtableSlotPatch mgr2("ui mgr rem", 0x01230134 + 0x14, 0x0055C9C0, reinterpret_cast<void*>(&fve_xb_MgrRem));
    static VtableSlotPatch mgr3("ui mgr add2", 0x01230134 + 0x24, 0x0055CA90, reinterpret_cast<void*>(&fve_xb_MgrAdd2));
    static VtableSlotPatch mgr4("ui mgr rem2", 0x01230134 + 0x28, 0x0055CA00, reinterpret_cast<void*>(&fve_xb_MgrRem2));
    {
        const uint8_t dispOrig[] = {0x8B, 0x4E, 0x08, 0x8B, 0x01, 0x57, 0xFF, 0x50, 0x08};
        int d = 0;
        struct { uint32_t site; void (*t)(); } ds[] = {{0x0055CB64, &fve_xb_Disp1}, {0x0055CBA7, &fve_xb_Disp2}};
        for (auto& x : ds) {
            if (!BytesEqual(x.site, dispOrig, 9)) continue;
            uint8_t c[9];
            memset(c, 0x90, 9);
            c[0] = 0xE9;
            const int32_t rel = (int32_t)((uint32_t)x.t - (x.site + 5));
            memcpy(c + 1, &rel, 4);
            if (WriteCode(x.site, c, 9)) ++d;
        }
        FVE_LOG("xboxui: input dispatch null guards %d/2", d);
    }
    FVE_LOG("xboxui: manager null guards %d/4", (int)mgr1.Enable() + mgr2.Enable() + mgr3.Enable() + mgr4.Enable());
    static CallSitePatch cp1("xbox vis tl", 0x00537DB4, 0x00535CD0, reinterpret_cast<void*>(&fve_xb_CP1));
    static CallSitePatch cp2("xbox vis br", 0x00537DD4, 0x00535CD0, reinterpret_cast<void*>(&fve_xb_CP2));
    const bool cps = cp1.Enable() && cp2.Enable();
    {
        const uint8_t maskOrig[] = {0x8B, 0x86, 0xC8, 0x01, 0x00, 0x00, 0x8B, 0x4D, 0x70, 0xC6, 0x04, 0x01, 0x00};
        if (BytesEqual(0x00537EC3, maskOrig, sizeof(maskOrig))) {
            uint8_t c[0x20];
            memset(c, 0x90, sizeof(c));
            c[0] = 0xE8;
            int32_t rel = (int32_t)((uint32_t)&fve_xb_MaskOut - (0x00537EC3 + 5));
            memcpy(c + 1, &rel, 4);
            c[5] = 0xE9;
            rel = (int32_t)(0x00537EE3 - (0x00537EC3 + 10));
            memcpy(c + 6, &rel, 4);
            WriteCode(0x00537EC3, c, sizeof(c));
        } else FVE_LOG("xboxui: visibility mask site not recognised");
        const uint8_t focusOrig[] = {0x8B, 0x86, 0xEC, 0x00, 0x00, 0x00, 0x8D, 0x48, 0x04, 0x8B, 0x01, 0x6A, 0x19, 0xFF, 0x50, 0x0C};
        int focusSites = 0;
        for (uint32_t site : {0x0047D0A6u, 0x0047DAE8u, 0x0047E5AEu, 0x0047E89Du, 0x0047F4F4u}) {
            if (!BytesEqual(site, focusOrig, sizeof(focusOrig))) continue;
            uint8_t c[16];
            memset(c, 0x90, sizeof(c));
            c[0] = 0xE8;
            const int32_t rel = (int32_t)((uint32_t)&fve_xb_SaveFocus - (site + 5));
            memcpy(c + 1, &rel, 4);
            if (WriteCode(site, c, sizeof(c))) ++focusSites;
        }
        FVE_LOG("xboxui: save dialog focus guards %d/5", focusSites);
        struct { uint32_t site, str; void (*thunk)(); } names[] = {
            {0x0047E366, 0x012368D4, &fve_xb_SavedDlg},
            {0x0047E3A8, 0x012368BC, &fve_xb_SavedText},
            {0x0047E3F3, 0x012368BC, &fve_xb_SavedText},
        };
        int nameSites = 0;
        for (auto& n : names) {
            uint8_t orig[5] = {0x68};
            memcpy(orig + 1, &n.str, 4);
            if (!BytesEqual(n.site, orig, 5)) continue;
            uint8_t c[5] = {0xE8};
            const int32_t rel = (int32_t)((uint32_t)n.thunk - (n.site + 5));
            memcpy(c + 1, &rel, 4);
            if (WriteCode(n.site, c, 5)) ++nameSites;
        }
        const uint8_t cb2Orig[] = {0xFF, 0x90, 0x3C, 0x02, 0x00, 0x00};
        if (BytesEqual(0x0047E466, cb2Orig, 6)) {
            uint8_t c[6] = {0xE8, 0, 0, 0, 0, 0x90};
            const int32_t rel = (int32_t)((uint32_t)&fve_xb_SavedCb2 - (0x0047E466 + 5));
            memcpy(c + 1, &rel, 4);
            if (WriteCode(0x0047E466, c, 6)) ++nameSites;
        }
        FVE_LOG("xboxui: console save dialog sites %d/4", nameSites);
        struct { uint32_t site; uint8_t len; const char* orig; void (*t)(); } flow[] = {
            {0x0047E44F, 5, "\xBB\x73\xDB\x47\x00", &fve_xb_SvCb},
            {0x0047E47C, 6, "\x8B\x86\xAC\x00\x00\x00", &fve_xb_SvSkipOk},
            {0x0047E572, 6, "\x8B\x86\xEC\x00\x00\x00", &fve_xb_SvSkipPause},
            {0x0047E5CC, 5, "\xE8\x5A\xE6\xF9\xFF", &fve_xb_SvSkipPlace},
        };
        int flowSites = 0;
        for (auto& f : flow) {
            if (!BytesEqual(f.site, reinterpret_cast<const uint8_t*>(f.orig), f.len)) continue;
            uint8_t c[6] = {0xE8, 0, 0, 0, 0, 0x90};
            const int32_t rel = (int32_t)((uint32_t)f.t - (f.site + 5));
            memcpy(c + 1, &rel, 4);
            if (WriteCode(f.site, c, f.len)) ++flowSites;
        }
        FVE_LOG("xboxui: console save flow sites %d/4", flowSites);
        const uint8_t fadeOrig[] = {0xFF, 0x90, 0x98, 0x00, 0x00, 0x00};
        if (BytesEqual(0x00537E39, fadeOrig, 6)) {
            uint8_t c[6] = {0xE8, 0, 0, 0, 0, 0x90};
            const int32_t rel = (int32_t)((uint32_t)&fve_xb_FadeIn - (0x00537E39 + 5));
            memcpy(c + 1, &rel, 4);
            WriteCode(0x00537E39, c, 6);
        } else FVE_LOG("xboxui: fade-in site not recognised");
        // (The whole-list shifts in SetSelectedChild / ScrollToFirstChild / ScrollToLastChild are
        // left alone: with every row flagged visible they move the list by zero rows, as on the
        // console, and they are part of the wrap-around at the ends of the list.)
    }
    FVE_LOG("xboxui: %s (inline sites %d/6, scalar %d/2, vis %d)", ok ? "installed" : "patch failed", inl, sc, cps);
}

}  // namespace fve

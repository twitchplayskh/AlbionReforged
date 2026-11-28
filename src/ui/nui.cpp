#include "ui/nui.h"
#include "common/log.h"
#include "compatibility/version.h"

#include <cstring>
#include <windows.h>

namespace fve::nui {
namespace {

#define TC __attribute__((thiscall))
// CCharString (one pointer). ctor(const char*, int len) / dtor.
using CharStrCtor = void(TC*)(void* self, const char* s, int len);
using CharStrDtor = void(TC*)(void* self);
using CreateComponentFn = Component*(TC*)(void* mgr, void* name, bool frontEnd);
using CountedCtor = void(TC*)(CountedPtr* self, Component* p);
using CountedDtor = void(TC*)(CountedPtr* self);
using FindChildFn = Component*(TC*)(Component* self, uint32_t nameByValue);
using SetTextFn = void(TC*)(Component* self, void* str, bool symbol, bool flag);
using AddChildFn = void(TC*)(Component* self, CountedPtr* child);
using ActionCtor = void(TC*)(void* self);
using ActionCountedCtor = void(TC*)(CountedPtr* self, void* action);
using AddParamComponentFn = void(TC*)(void* action, void* componentObserver, CountedPtr* actionPtr);
using AddParamValueFn = void(TC*)(void* paramList, void** value);
using AttachActionFn = void(TC*)(Component* self, CountedPtr* action);
using NewFn = void*(__cdecl*)(size_t);

const auto kCharStrCtor = reinterpret_cast<CharStrCtor>(0x0099EBF0);
const auto kCharStrDtor = reinterpret_cast<CharStrDtor>(0x0099EAE0);
const auto kCreateComponent = reinterpret_cast<CreateComponentFn>(0x0041DB1D);
const auto kCountedCtor = reinterpret_cast<CountedCtor>(0x00429C15);
const auto kCountedDtor = reinterpret_cast<CountedDtor>(0x004291DE);
const auto kActionCtor = reinterpret_cast<ActionCtor>(0x0042BE50);
const auto kActionCounted = reinterpret_cast<ActionCountedCtor>(0x0042AA29);
const auto kActionCountedDtor = reinterpret_cast<CountedDtor>(0x00429160);
const auto kAddParamComponent = reinterpret_cast<AddParamComponentFn>(0x0053FDE0);
const auto kAddParamValue = reinterpret_cast<AddParamValueFn>(0x0042B646);
const auto kGameNew = reinterpret_cast<NewFn>(0x00BFEA1A);   // the game's operator new

constexpr uint32_t kTextSliderVtbl = 0x01248A8C;
constexpr uint32_t kValueEventVtbl = 0x012366F4;   // action parameter: input event
constexpr uint32_t kValueKindVtbl = 0x0122F844;

template <class F> F Slot(Component* c, uint32_t off) {
    return reinterpret_cast<F>((*reinterpret_cast<uint32_t**>(c))[off / 4]);
}

struct CharStr {
    void* data = nullptr;
    explicit CharStr(const char* s) { kCharStrCtor(&data, s, -1); }
    ~CharStr() { if (data) kCharStrDtor(&data); }
    // Hand the object to a callee that takes CCharString by value (callee destroys it).
    uint32_t Release() { uint32_t v = reinterpret_cast<uint32_t>(data); data = nullptr; return v; }
};

// CWideString (one pointer to {wchar_t* begin, wchar_t* end, ...}): ctor(const wchar_t*) / dtor.
using WideStrCtor = void(TC*)(void* self, const wchar_t* s);
using WideStrDtor = void(TC*)(void* self);
const auto kWideStrCtor = reinterpret_cast<WideStrCtor>(0x0099B800);
const auto kWideStrDtor = reinterpret_cast<WideStrDtor>(0x0099B510);
struct WideStr {
    void* data = nullptr;
    explicit WideStr(const wchar_t* s) { kWideStrCtor(&data, s); }
    ~WideStr() { kWideStrDtor(&data); }
};

Component* Manager() { return *reinterpret_cast<Component**>(0x013B8710); }

}  // namespace

bool Available() {
    const GameProfile* p = ActiveProfile();
    return p && *reinterpret_cast<uint32_t*>(kTextSliderVtbl + 0x238) == 0x005491A0;
}

Component* CreateComponent(const char* def) {
    Component* mgr = Manager();
    if (!mgr) return nullptr;
    CharStr s(def);
    return kCreateComponent(mgr, &s.data, false);
}

Component* CreateFrontEndComponent(const char* def) {
    Component* mgr = Manager();
    if (!mgr) return nullptr;
    CharStr s(def);
    return kCreateComponent(mgr, &s.data, true);
}

CountedPtr MakeCounted(Component* c) {
    CountedPtr p;
    kCountedCtor(&p, c);
    return p;
}

void Release(CountedPtr& p) {
    if (p.ptr || p.rb) kCountedDtor(&p);
    p = {};
}

CountedPtr Copy(const CountedPtr& p) {
    CountedPtr c = p;
    if (c.rb) ++*c.rb;
    return c;
}

Component* FindChild(Component* parent, const char* name) {
    if (!parent) return nullptr;
    CharStr s(name);
    return Slot<FindChildFn>(parent, 0x0C)(parent, s.Release());
}

void SetText(Component* text, const wchar_t* str) {
    if (!text) return;
    // CText vtable +0x240 takes a CWideString; as in OpenPCOptionsMenu, the text is tried as a
    // text.big symbol first and shown literally when it is not one.
    WideStr s(str);
    Slot<SetTextFn>(text, 0x240)(text, &s.data, true, true);
}

void AddChild(Component* parent, CountedPtr& child) { Slot<AddChildFn>(parent, 0xEC)(parent, &child); }
void AddChildDynamically(Component* list, CountedPtr& child) { Slot<AddChildFn>(list, 0xF0)(list, &child); }
void AddScrollingChild(Component* list, CountedPtr& child) { Slot<AddChildFn>(list, 0x240)(list, &child); }

uint32_t Vtable(Component* c) { return c ? *reinterpret_cast<uint32_t*>(c) : 0; }

void Die(Component* c) {
    using DieFn = void(TC*)(Component*);
    Slot<DieFn>(c, 0x144)(c);
}

bool ReplaceDraw(Component* c, DrawFn hook) {
    auto* vt = *reinterpret_cast<uint32_t**>(c);
    if (vt[2] == reinterpret_cast<uint32_t>(hook)) return true;   // already ours
    int n = 0;
    // A slot may already point into this DLL (another patch), so count by "executable code".
    auto isCode = [](uint32_t a) {
        if (a > 0x00401000 && a < 0x00C30000) return true;
        MEMORY_BASIC_INFORMATION mbi{};
        if (a < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi))) return false;
        return mbi.State == MEM_COMMIT &&
               (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
    };
    while (n < 400 && isCode(vt[n])) ++n;
    if (n < 3) return false;
    // [original Draw][RTTI locator][slots...]; instances keep pointing at slot 0.
    auto* block = new uint32_t[n + 2];
    block[0] = vt[2];
    block[1] = vt[-1];
    for (int i = 0; i < n; ++i) block[2 + i] = vt[i];
    block[2 + 2] = reinterpret_cast<uint32_t>(hook);
    *reinterpret_cast<uint32_t**>(c) = block + 2;
    return true;
}

DrawFn OriginalDraw(Component* c) {
    auto* vt = *reinterpret_cast<uint32_t**>(c);
    return reinterpret_cast<DrawFn>(vt[-2]);
}

Vec2 Position(Component* c) { return *reinterpret_cast<Vec2*>(reinterpret_cast<uint8_t*>(c) + 0x34); }

void SetPosition(Component* c, const Vec2& p) {
    using ChangePositionFn = void(TC*)(Component*, const Vec2*, float, int);
    Slot<ChangePositionFn>(c, 0x7C)(c, &p, 0.0f, 0);
}

void SetZoom(Component* c, const Vec2& z) {
    using ChangeZoomFn = void(TC*)(Component*, const Vec2*, float, int);
    Slot<ChangeZoomFn>(c, 0x8C)(c, &z, 0.0f, 0);
}

bool IsCode(uint32_t a) {
    if (a > 0x00401000 && a < 0x00C30000) return true;
    MEMORY_BASIC_INFORMATION mbi{};
    if (a < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi))) return false;
    return mbi.State == MEM_COMMIT &&
           (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

bool ReplaceSlot(Component* c, uint32_t off, void* fn) {
    auto* vt = *reinterpret_cast<uint32_t**>(c);
    if (vt[off / 4] == reinterpret_cast<uint32_t>(fn)) return true;   // already ours
    // Slots may already point into this DLL (other patches), so the table is measured by
    // "executable code" rather than by the game's image range.
    int n = 0;
    while (n < 400 && IsCode(vt[n])) ++n;
    if (n <= (int)(off / 4)) return false;
    auto* block = new uint32_t[n + 2];
    block[0] = reinterpret_cast<uint32_t>(vt);   // [-2]: the vtable this copy was made from
    block[1] = vt[-1];                           // [-1]: RTTI locator
    for (int i = 0; i < n; ++i) block[2 + i] = vt[i];
    block[2 + off / 4] = reinterpret_cast<uint32_t>(fn);
    *reinterpret_cast<uint32_t**>(c) = block + 2;
    return true;
}

std::string Name(Component* c) {
    // CComponent::Name (CCharString) at +0x20 -> data -> char*.
    auto* data = *reinterpret_cast<char***>(reinterpret_cast<uint8_t*>(c) + 0x20);
    return data && *data ? std::string(*data) : std::string();
}

int ChildCount(Component* c) {
    auto* b = reinterpret_cast<uint8_t*>(c) + 0xB0;
    return (int)((*reinterpret_cast<uintptr_t*>(b + 4) - *reinterpret_cast<uintptr_t*>(b)) / 8);
}

Component* Child(Component* c, int i) {
    auto* begin = *reinterpret_cast<CountedPtr**>(reinterpret_cast<uint8_t*>(c) + 0xB0);
    return begin[i].ptr;
}

bool IsTextSlider(Component* c) { return Vtable(c) == kTextSliderVtbl; }

int SliderIndex(Component* s) { return *reinterpret_cast<int*>(reinterpret_cast<uint8_t*>(s) + 0x15C); }

void PresetSliderIndex(Component* s, int i) {
    auto* b = reinterpret_cast<uint8_t*>(s);
    *reinterpret_cast<int*>(b + 0x15C) = i;
    *reinterpret_cast<int*>(b + 0x160) = i;
    *reinterpret_cast<int*>(b + 0x164) = i;
    *reinterpret_cast<int*>(b + 0x194) = i;
    b[0x168] = 1;
}

void ChangeSliderIndex(Component* s, int i) {
    auto* b = reinterpret_cast<uint8_t*>(s);
    const int shown = *reinterpret_cast<int*>(b + 0x15C);
    const int count = ChildCount(s);
    if (i == shown || i < 0 || i >= count) return;
    *reinterpret_cast<int*>(b + 0x160) = shown < 0 || shown >= count ? i : shown;
    *reinterpret_cast<int*>(b + 0x15C) = i;
    *reinterpret_cast<int*>(b + 0x164) = i;
    *reinterpret_cast<int*>(b + 0x194) = i;
    b[0x168] = 1;
}

namespace {
CountedPtr NewAction(uint32_t id) {
    void* a = kGameNew(0x10);
    kActionCtor(a);
    CountedPtr p;
    kActionCounted(&p, a);
    *reinterpret_cast<uint32_t*>(a) = id;
    return p;
}
void AddValue(CountedPtr& action, uint32_t vtbl, uint32_t kind, uint32_t value) {
    auto* v = static_cast<uint32_t*>(kGameNew(0xC));
    v[0] = vtbl; v[1] = kind; v[2] = value;
    void* vp = v;
    kAddParamValue(reinterpret_cast<uint8_t*>(action.ptr) + 4, &vp);
}
void AddParam(CountedPtr& action, Component* c) {
    kAddParamComponent(action.ptr, reinterpret_cast<uint8_t*>(c) + 0x18, &action);
}
void WireArrow(Component* list, Component* row, Component* slider, Component* arrow, uint32_t event) {
    CountedPtr a1 = NewAction(0x110);            // select this row
    AddParam(a1, row);
    Slot<AttachActionFn>(arrow, 0x138)(arrow, &a1);

    CountedPtr a2 = NewAction(0xE6);             // send left/right to the slider
    AddValue(a2, kValueEventVtbl, 3, event);
    AddParam(a2, slider);
    Slot<AttachActionFn>(arrow, 0x140)(arrow, &a2);

    CountedPtr a3 = NewAction(0xF5);             // list input -> this arrow
    AddParam(a3, arrow);
    AddValue(a3, kValueKindVtbl, 5, 0x19);
    Slot<AttachActionFn>(list, 0x10C)(list, &a3);

    CountedPtr a4 = NewAction(0xF9);
    AddParam(a4, arrow);
    AddValue(a4, kValueKindVtbl, 5, 0x19);
    Slot<AttachActionFn>(list, 0x118)(list, &a4);

    kActionCountedDtor(&a4);
    kActionCountedDtor(&a3);
    kActionCountedDtor(&a2);
    kActionCountedDtor(&a1);
}
}  // namespace

void WireRowArrows(Component* list, Component* row, Component* slider) {
    if (Component* l = FindChild(row, "PC_OPTIONS_LEFT_ARROW")) WireArrow(list, row, slider, l, 0x14);
    if (Component* r = FindChild(row, "PC_OPTIONS_RIGHT_ARROW")) WireArrow(list, row, slider, r, 0x15);
}

}  // namespace fve::nui

namespace fve::nui {
namespace {
// Persistent 2D primitives. NUI drawables register engine primitives through
// CEnginePrimitiveHandle members ({?, CEnginePersistentPrimitive* obj}, obj refcount at +4)
// that stay on screen until the handle is released; the game only releases them in the
// component destructors. Offsets come from those destructors (~CText 0x54F6E0,
// ~CSprite 0x41AB40, ...) and are matched by RTTI base class so subclasses are covered.
struct HandleSet { uint32_t typeDescriptor; uint32_t offs[2]; };
constexpr HandleSet kHandleSets[] = {
    {0x0137C200, {0x168, 0x170}},   // CText
    {0x0137BC2C, {0x170, 0x178}},   // CIconText
    {0x0137587C, {0x15C, 0}},       // CSprite (CSlider, CListArrow, CMorphingSprite, ...)
    {0x0137BB00, {0x15C, 0}},       // CViewport
    {0x0137C294, {0x164, 0}},       // CMesh
    {0x0137BF28, {0x160, 0}},       // CMovie
};
bool InImage(uint32_t p) { return p >= 0x00400000 && p < 0x0146C000; }

int ReleaseHandle(uint8_t* h) {
    auto*& obj = *reinterpret_cast<uint32_t**>(h + 4);
    if (!obj) return 0;
    if (obj[1] == 1)   // last reference: unregister from the 2D renderer (handle vtable +0x0C)
        reinterpret_cast<void(TC*)(void*, void*)>((*reinterpret_cast<uint32_t**>(obj))[3])(obj, h);
    if (uint32_t* o = obj) {
        if (--o[1] == 0) reinterpret_cast<void(TC*)(void*)>((*reinterpret_cast<uint32_t**>(o))[1])(o);
    }
    obj = nullptr;
    return 1;
}

int ReleaseOwn(Component* c) {
    const uint32_t* vt = *reinterpret_cast<uint32_t**>(c);
    const uint32_t col = vt[-1];                 // per-instance vtable clones keep RTTI at [-1]
    if (!InImage(col) || !InImage(*reinterpret_cast<uint32_t*>(col + 16))) return 0;
    const uint32_t chd = *reinterpret_cast<uint32_t*>(col + 16);
    const uint32_t n = *reinterpret_cast<uint32_t*>(chd + 8);
    const uint32_t arr = *reinterpret_cast<uint32_t*>(chd + 12);
    if (n > 16 || !InImage(arr)) return 0;
    int released = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t td = **reinterpret_cast<uint32_t**>(arr + 4 * i);
        for (const auto& s : kHandleSets) {
            if (s.typeDescriptor != td) continue;
            for (uint32_t off : s.offs)
                if (off) released += ReleaseHandle(reinterpret_cast<uint8_t*>(c) + off);
            return released;   // the most derived drawable base owns all of its handles
        }
    }
    return 0;
}

int ReleaseVector(Component* c, uint32_t off) {
    auto* b = reinterpret_cast<uint8_t*>(c) + off;
    auto* begin = *reinterpret_cast<CountedPtr**>(b);
    auto* end = *reinterpret_cast<CountedPtr**>(b + 4);
    int n = 0;
    if (!begin || end < begin || end - begin > 256) return 0;
    for (auto* p = begin; p != end; ++p)
        if (p->ptr) n += ReleasePrimitives(p->ptr);
    return n;
}
}  // namespace

int ReleasePrimitives(Component* c) {
    if (!c) return 0;
    return ReleaseOwn(c) + ReleaseVector(c, 0xB0) + ReleaseVector(c, 0xBC);   // children, dying children
}

}  // namespace fve::nui

namespace fve::nui {

uint32_t TypeOf(Component* c) { return Slot<uint32_t(TC*)(Component*)>(c, 0x104)(c); }
uint32_t TargetState(Component* c) { return Slot<uint32_t(TC*)(Component*)>(c, 0x15C)(c); }
void SetState(Component* c, int state) { Slot<void(TC*)(Component*, int)>(c, 0xC0)(c, state); }
Component* Parent(Component* c) { return Slot<Component*(TC*)(Component*)>(c, 0xD0)(c); }
bool IsHidden(Component* c) { return (static_cast<uint8_t*>(c)[0x12E] & 1) != 0; }
void SetHidden(Component* c, bool hidden) {
    uint8_t& f = static_cast<uint8_t*>(c)[0x12E];
    f = hidden ? (f | 1) : (f & ~1);
}
void Initialise(Component* c) { Slot<void(TC*)(Component*)>(c, 0xAC)(c); }
void SetColour(Component* c, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    using ChangeColourFn = void(TC*)(Component*, const uint8_t*, float, int);
    const uint8_t rgba[4] = {r, g, b, a};
    Slot<ChangeColourFn>(c, 0x98)(c, rgba, 0.0f, 0);
}

namespace {
Component* FirstText(Component* c, int depth) {
    if (!c || depth > 3) return nullptr;
    const int n = ChildCount(c);
    for (int i = 0; i < n; ++i) {
        Component* ch = Child(c, i);
        if (ch && TypeOf(ch) == 6) return ch;
    }
    for (int i = 0; i < n; ++i)
        if (Component* t = FirstText(Child(c, i), depth + 1)) return t;
    return nullptr;
}
struct Marked { Component* text; uint8_t rgba[4]; };
Marked g_marked[8];
}  // namespace

void PadMark(Component* button, bool on) {
    if (!button || !Readable(button, 0x200)) return;
    const uint32_t vt = *static_cast<uint32_t*>(button);
    if (vt < 0x01200000 || vt >= 0x01300000) return;   // not a live Fable UI object
    Component* t = FirstText(button, 0);
    if (!t) return;
    using GetColourFn = const uint8_t*(TC*)(Component*, uint8_t*);
    uint8_t tmp[4] = {};
    const uint8_t* col = Slot<GetColourFn>(t, 0xE0)(t, tmp);
    if (!col) return;
    Marked* m = nullptr;
    for (auto& e : g_marked)
        if (e.text == t) m = &e;
    if (on) {
        constexpr uint8_t kGold[3] = {255, 200, 60};
        if (!m) {
            for (auto& e : g_marked)
                if (!e.text) { m = &e; break; }
            if (!m) m = &g_marked[0];
            m->text = t;
            memcpy(m->rgba, col, 4);
        }
        if (col[0] != kGold[0] || col[1] != kGold[1] || col[2] != kGold[2]) {
            if (!(col[0] == kGold[0] && col[1] == kGold[1])) memcpy(m->rgba, col, 3);   // the definition recoloured it
            SetColour(t, kGold[0], kGold[1], kGold[2], col[3]);
        }
    } else if (m) {
        SetColour(t, m->rgba[0], m->rgba[1], m->rgba[2], col[3]);
        m->text = nullptr;
    }
}

void ShowIfFaded(Component* c) {
    using GetColourFn = const uint8_t*(TC*)(Component*, uint8_t*);
    using ChangeColourFn = void(TC*)(Component*, const uint8_t*, float, int);
    uint8_t tmp[4] = {};
    const uint8_t* col = Slot<GetColourFn>(c, 0xE0)(c, tmp);
    if (!col || col[3] != 0) return;
    const uint8_t rgba[4] = {col[0], col[1], col[2], 0xFF};
    Slot<ChangeColourFn>(c, 0x98)(c, rgba, 0.0f, 0);
}

namespace {
template <class T> struct Vec {   // MSVC 7.1 std::vector: begin, end, capacity
    T* begin; T* end; T* cap;
    int size() const { return begin ? (int)(end - begin) : 0; }
    void erase(int i) {
        if (i < 0 || i >= size()) return;
        memmove(begin + i, begin + i + 1, (size() - i - 1) * sizeof(T));
        --end;
    }
};
struct Offset12 { uint8_t b[12]; };
template <class T> Vec<T>& V(Component* c, uint32_t off) { return *reinterpret_cast<Vec<T>*>(static_cast<uint8_t*>(c) + off); }
int ChildIndex(Component* parent, Component* child) {
    auto& ch = V<CountedPtr>(parent, 0xB0);
    for (int i = 0; i < ch.size(); ++i)
        if (ch.begin[i].ptr == child) return i;
    return -1;
}
int IndexOf(Vec<Component*>& v, Component* c) {
    for (int i = 0; i < v.size(); ++i)
        if (v.begin[i] == c) return i;
    return -1;
}
int IndexOfInt(Vec<int>& v, int x) {
    for (int i = 0; i < v.size(); ++i)
        if (v.begin[i] == x) return i;
    return -1;
}
}  // namespace

int EntryCount(Component* list) { return V<Component*>(list, 0x164).size(); }
Component* Entry(Component* list, int i) {
    auto& e = V<Component*>(list, 0x164);
    return i >= 0 && i < e.size() ? e.begin[i] : nullptr;
}
int SelectedEntry(Component* list) { return *reinterpret_cast<int*>(static_cast<uint8_t*>(list) + 0x15C); }

bool TakeOutOfEntries(Component* list, Component* entry) {
    auto& entries = V<Component*>(list, 0x164);
    const int i = IndexOf(entries, entry);
    if (i < 0) return false;
    const int child = ChildIndex(list, entry);
    entries.erase(i);
    auto& flags = V<uint8_t>(list, 0x1C8);
    if (flags.size() > i) flags.erase(i);
    auto& offs = V<Offset12>(list, 0x17C);
    if (offs.size() > i) offs.erase(i);
    auto& scrolling = V<int>(list, 0xE4);
    const int k = IndexOfInt(scrolling, child);
    if (k >= 0) scrolling.erase(k);
    int& sel = *reinterpret_cast<int*>(static_cast<uint8_t*>(list) + 0x15C);
    if (sel > i) --sel;
    if (sel >= entries.size()) sel = entries.size() > 0 ? 0 : sel;
    SetHidden(entry, true);
    return true;
}

bool ReplaceEntry(Component* list, Component* entry, CountedPtr& replacement) {
    auto& entries = V<Component*>(list, 0x164);
    const int i = IndexOf(entries, entry);
    if (i < 0 || !replacement.ptr) return false;
    const int oldChild = ChildIndex(list, entry);
    CountedPtr add = Copy(replacement);
    AddScrollingChild(list, add);
    Release(add);
    const int n = entries.size() - 1;   // the replacement, appended last
    if (n <= i || entries.begin[n] != replacement.ptr) return false;
    entries.begin[i] = entries.begin[n];
    --entries.end;
    auto& flags = V<uint8_t>(list, 0x1C8);
    if (flags.size() == n + 1) { flags.begin[i] = flags.begin[n]; --flags.end; }
    auto& offs = V<Offset12>(list, 0x17C);
    if (offs.size() == n + 1) { offs.begin[i] = offs.begin[n]; --offs.end; }
    auto& scrolling = V<int>(list, 0xE4);
    const int k = IndexOfInt(scrolling, oldChild);
    if (k >= 0 && scrolling.size() > 0) {
        scrolling.begin[k] = scrolling.begin[scrolling.size() - 1];
        --scrolling.end;
    }
    SetHidden(entry, true);
    return true;
}

bool Readable(const void* p, uint32_t size) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY;
    if (!(mbi.Protect & ok) || (mbi.Protect & PAGE_GUARD)) return false;
    return static_cast<const uint8_t*>(p) + size <= static_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
}

}  // namespace fve::nui

// Thin wrappers over Fable's own NUISystem routines (Steam Fable.exe 2005-07-15).
// Every function here calls the game's code; nothing re-implements UI behaviour.
// Addresses verified by disassembly of CTCInventory::OpenPCOptionsMenu (0x58AF10), which
// uses exactly these calls to build its own option rows.
#pragma once
#include <cstdint>
#include <string>

namespace fve::nui {

using Component = void;

// CCountedPointer<T>: { T* ptr; RefBlock* rb }, RefBlock { int count; deleter; T* }.
struct CountedPtr {
    Component* ptr = nullptr;
    int* rb = nullptr;
};

bool Available();                                   // profile + vtable sanity checks
Component* CreateComponent(const char* defName);    // CFrontEndManager::CreateComponent(name, false)
Component* CreateFrontEndComponent(const char* defName);   // same, from the front-end definitions
CountedPtr MakeCounted(Component* c);               // new ref block (count 1), like the game
void Release(CountedPtr& p);                        // CCountedPointer destructor
CountedPtr Copy(const CountedPtr& p);               // shares the block (count + 1)
Component* FindChild(Component* parent, const char* name);   // vtable +0x0C (recursive)
void SetText(Component* text, const wchar_t* s);    // CText vtable +0x240(CWideString, true, true)
void AddChild(Component* parent, CountedPtr& child);              // vtable +0xEC
void AddChildDynamically(Component* list, CountedPtr& child);     // vtable +0xF0
void AddScrollingChild(Component* list, CountedPtr& child);       // CList vtable +0x240 (selectable entry)
uint32_t Vtable(Component* c);
struct Vec2 { float x, y; };
void Die(Component* c);
// Give one component instance a private copy of its vtable with Draw (+0x08) replaced.
// The hook receives the original Draw via OriginalDraw(c). Other instances are unaffected.
using DrawFn = void(__attribute__((thiscall))*)(Component*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
bool ReplaceDraw(Component* c, DrawFn hook);
DrawFn OriginalDraw(Component* c);                             // vtable +0x144: the game's own removal
Vec2 Position(Component* c);                        // CComponent::Position (+0x34)
void SetPosition(Component* c, const Vec2& p);      // vtable +0x7C ChangePosition(pos, 0, 0)
void SetZoom(Component* c, const Vec2& z);          // vtable +0x8C ChangeZoom(zoom, 0, 0)
// Per-instance vtable clone with one slot replaced (layout [original vtable][RTTI][slots]).
// Returns true if the slot holds `fn` afterwards.
bool ReplaceSlot(Component* c, uint32_t slotOffset, void* fn);
std::string Name(Component* c);
// Children vector (CCountedPointer elements) at +0xB0/+0xB4.
int ChildCount(Component* c);
// Unregisters the persistent 2D engine primitives of c and its descendants (what the
// component destructors do). Returns the number of handles released.
int ReleasePrimitives(Component* c);
Component* Child(Component* c, int i);

// CTextSlider (vtable 0x1248A8C) selection.
bool IsTextSlider(Component* c);
int SliderIndex(Component* s);              // SelectedChild +0x15C
// Before the slider's screen activates: selected/previous/start/original item, as
// CTextSlider::RevertValue (0x5491A0) writes them. Activation then shows that item.
void PresetSliderIndex(Component* s, int i);
// While the slider is on screen. CTextSlider::Update (0x548AF0) refreshes the display by putting
// item +0x15C in state 3 and then item +0x160 in state 1, so +0x160 must name the item shown
// until now (writing the same index to both, as RevertValue does, fades every value out).
void ChangeSliderIndex(Component* s, int i);

// Wire a row's arrows exactly as OpenPCOptionsMenu does (actions 0x110/0xE6/0xF5/0xF9).
void WireRowArrows(Component* list, Component* row, Component* slider);

// ---- component state ----
uint32_t TypeOf(Component* c);                  // vtable +0x104 (5 table, 7 menu entry, 8 list, 16 text slider, ...)
uint32_t TargetState(Component* c);             // vtable +0x15C
void SetState(Component* c, int state);         // vtable +0xC0
Component* Parent(Component* c);                // vtable +0xD0
bool IsHidden(Component* c);                    // +0x12E bit 0 (skipped by the parent's Draw)
void SetHidden(Component* c, bool hidden);
void Initialise(Component* c);                  // vtable +0xAC: state-0 data into live values, recursively
void ShowIfFaded(Component* c);                 // alpha 0 (faded out by a list) -> alpha 255 now
void SetColour(Component* c, uint8_t r, uint8_t g, uint8_t b, uint8_t a);   // vtable +0x98, at once

// ---- CList ----
// Selectable (scrolling) entries: +0x164/+0x168 pointers, +0x1C8 one flag byte each, +0x17C
// twelve-byte offsets each, +0xE4 their indices among the children (+0xB0). Selection +0x15C.
int EntryCount(Component* list);
Component* Entry(Component* list, int i);
int SelectedEntry(Component* list);
// Before the list is initialised: makes `entry` a plain hidden child, no longer selectable.
bool TakeOutOfEntries(Component* list, Component* entry);
// Before the list is initialised: `replacement` (added to the list) takes `entry`'s place in
// the selection order; `entry` stays a hidden child.
bool ReplaceEntry(Component* list, Component* entry, CountedPtr& replacement);

// Controller focus mark: the first text inside a button is drawn in gold while the pad's
// selection is on it (the PC buttons' own hover change is easy to miss). Call every frame for the
// focused button (the definition's states can recolour the text); on=false restores its colour.
void PadMark(Component* button, bool on);

// Memory checks for objects the game may already have freed.
bool Readable(const void* p, uint32_t size = 4);

}  // namespace fve::nui

// Safe, verified, reversible code patches.
//
// All patches here replace small, fully-understood units in the original executable:
//   * CallSitePatch  - redirects one `E8 rel32` call instruction to a new target.
//   * VtableSlotPatch - swaps one pointer in a vtable (.rdata).
//   * IatPatch       - swaps one import address table entry.
// Each verifies the original bytes before writing, refuses on mismatch, records the
// original so the change can be undone, and never installs twice. Writes use
// VirtualProtect + FlushInstructionCache. No inline trampolines, so no instruction
// relocation and no partially-overwritten instructions.
#pragma once
#include <cstdint>

namespace fve {

class CallSitePatch {
public:
    CallSitePatch(const char* name, uint32_t site, uint32_t expectedTarget, void* replacement)
        : m_name(name), m_site(site), m_expected(expectedTarget), m_repl(replacement) {}
    bool Verify() const;       // site is `E8` and currently calls expectedTarget
    bool Enable();             // idempotent
    bool Disable();            // idempotent; restores original rel32
    bool Set(bool on) { return on ? Enable() : Disable(); }
    bool Enabled() const { return m_on; }
    const char* Name() const { return m_name; }
private:
    const char* m_name;
    uint32_t m_site, m_expected;
    void* m_repl;
    bool m_on = false;
};

class VtableSlotPatch {
public:
    VtableSlotPatch(const char* name, uint32_t slotAddress, uint32_t expectedTarget, void* replacement)
        : m_name(name), m_slot(slotAddress), m_expected(expectedTarget), m_repl(replacement) {}
    bool Verify() const;
    bool Enable();
    bool Disable();
    bool Enabled() const { return m_on; }
    uint32_t Original() const { return m_expected; }
private:
    const char* m_name;
    uint32_t m_slot, m_expected;
    void* m_repl;
    bool m_on = false;
};

// Replace an import of the main executable. Returns the previous function or nullptr.
void* PatchImport(const char* dll, const char* func, void* replacement);

// Write `size` bytes at `addr` with protection handling. Returns false on failure.
bool WriteCode(uint32_t addr, const void* data, uint32_t size);
// True if `size` bytes at `addr` equal `expected`.
bool BytesEqual(uint32_t addr, const void* expected, uint32_t size);

}  // namespace fve

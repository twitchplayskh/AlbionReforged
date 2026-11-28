#include "hooks/patch.h"
#include "common/log.h"

#include <windows.h>
#include <cstring>

namespace fve {

bool WriteCode(uint32_t addr, const void* data, uint32_t size) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), size, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(reinterpret_cast<void*>(addr), data, size);
    DWORD tmp = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), size, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), size);
    return true;
}

bool BytesEqual(uint32_t addr, const void* expected, uint32_t size) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    return std::memcmp(reinterpret_cast<void*>(addr), expected, size) == 0;
}

// ---------------------------------------------------------------------------------------------
static uint32_t CallTarget(uint32_t site) {
    int32_t rel;
    std::memcpy(&rel, reinterpret_cast<void*>(site + 1), 4);
    return site + 5 + rel;
}

bool CallSitePatch::Verify() const {
    const uint8_t op = *reinterpret_cast<const uint8_t*>(m_site);
    if (op != 0xE8) return false;
    const uint32_t t = CallTarget(m_site);
    return t == m_expected || (m_on && t == reinterpret_cast<uint32_t>(m_repl));
}

bool CallSitePatch::Enable() {
    if (m_on) return true;
    if (!Verify()) {
        FVE_LOG("patch: %s REFUSED - call site %08X does not call %08X", m_name, m_site, m_expected);
        return false;
    }
    const int32_t rel = (int32_t)(reinterpret_cast<uint32_t>(m_repl) - (m_site + 5));
    if (!WriteCode(m_site + 1, &rel, 4)) return false;
    m_on = true;
    FVE_LOG("patch: %s enabled (%08X -> %p)", m_name, m_site, m_repl);
    return true;
}

bool CallSitePatch::Disable() {
    if (!m_on) return true;
    const int32_t rel = (int32_t)(m_expected - (m_site + 5));
    if (!WriteCode(m_site + 1, &rel, 4)) return false;
    m_on = false;
    FVE_LOG("patch: %s disabled (original call restored)", m_name);
    return true;
}

// ---------------------------------------------------------------------------------------------
bool VtableSlotPatch::Verify() const {
    const uint32_t cur = *reinterpret_cast<const uint32_t*>(m_slot);
    return cur == m_expected || (m_on && cur == reinterpret_cast<uint32_t>(m_repl));
}

bool VtableSlotPatch::Enable() {
    if (m_on) return true;
    if (!Verify()) {
        FVE_LOG("patch: %s REFUSED - vtable slot %08X does not hold %08X", m_name, m_slot, m_expected);
        return false;
    }
    const uint32_t v = reinterpret_cast<uint32_t>(m_repl);
    if (!WriteCode(m_slot, &v, 4)) return false;
    m_on = true;
    FVE_LOG("patch: %s enabled (slot %08X)", m_name, m_slot);
    return true;
}

bool VtableSlotPatch::Disable() {
    if (!m_on) return true;
    if (!WriteCode(m_slot, &m_expected, 4)) return false;
    m_on = false;
    FVE_LOG("patch: %s disabled", m_name);
    return true;
}

// ---------------------------------------------------------------------------------------------
void* PatchImport(const char* dll, const char* func, void* replacement) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<char*>(base + imp->Name), dll) != 0) continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk
                                                                                            : imp->FirstThunk));
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<char*>(ibn->Name), func) != 0) continue;
            void* prev = reinterpret_cast<void*>(iat->u1.Function);
            uint32_t v = reinterpret_cast<uint32_t>(replacement);
            if (!WriteCode(reinterpret_cast<uint32_t>(&iat->u1.Function), &v, 4)) return nullptr;
            FVE_LOG("patch: import %s!%s redirected", dll, func);
            return prev;
        }
    }
    return nullptr;
}

}  // namespace fve

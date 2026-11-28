#include "input/dinput_hook.h"
#include "common/log.h"
#include "d3d9_proxy/generated/fvedidevice8_base.h"
#include "d3d9_proxy/generated/fvedinput8_base.h"
#include "hooks/patch.h"

#include <windows.h>
#include <deque>
#include <cstdlib>

namespace fve {
namespace {

const GUID kGUID_SysMouse = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
const GUID kIID_IDirectInput8W = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};

class MouseDevice;
MouseDevice* g_mouse = nullptr;
CRITICAL_SECTION g_cs;
bool g_csInit = false;
bool g_queueing = false;
long g_wheel = 0;
bool g_blocked = false;
bool g_park = false;
MouseMotion g_consumed;
long g_injX = 0, g_injY = 0;   // controller camera motion not yet handed to the game

struct Lock {
    Lock() { EnterCriticalSection(&g_cs); }
    ~Lock() { LeaveCriticalSection(&g_cs); }
};

class MouseDevice final : public FveDIDevice8Base {
public:
    explicit MouseDevice(IDirectInputDevice8W* real) : FveDIDevice8Base(real) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectInputDevice8W) {
            AddRef();
            *ppv = static_cast<IDirectInputDevice8W*>(this);
            return S_OK;
        }
        return m_real->QueryInterface(riid, ppv);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = m_real->Release();
        if (n == 0) {
            Lock l;
            if (g_mouse == this) g_mouse = nullptr;
            delete this;
        }
        return n;
    }

    // Pull everything the device has buffered into our queue.
    HRESULT Drain() {
        HRESULT last = DI_OK;
        for (;;) {
            DIDEVICEOBJECTDATA buf[64];
            DWORD n = 64;
            HRESULT hr = m_real->GetDeviceData(sizeof(DIDEVICEOBJECTDATA), buf, &n, 0);
            if (FAILED(hr)) return hr;
            if (hr == DI_BUFFEROVERFLOW) m_overflow = true;
            last = hr;
            for (DWORD i = 0; i < n; ++i) m_queue.push_back(buf[i]);
            if (n < 64) break;
        }
        return last;
    }

    HRESULT STDMETHODCALLTYPE GetDeviceData(DWORD cb, LPDIDEVICEOBJECTDATA out, LPDWORD inOut, DWORD flags) override {
        Lock l;
        if (g_blocked) {
            // Controller mode: the mouse is ignored. Read and discard what the device has; on the
            // first read after blocking starts, hand the game one large motion that parks its
            // cursor in the bottom-left corner, away from every menu row.
            Drain();
            m_queue.clear();
            if (!inOut) return DIERR_INVALIDPARAM;
            const bool peek = (flags & DIGDD_PEEK) != 0;
            DWORD give = 0;
            if (g_park && out && cb == sizeof(DIDEVICEOBJECTDATA) && *inOut >= 2) {
                const DWORD t = GetTickCount();
                out[0] = {DIMOFS_X, (DWORD)(LONG)-40000, t, 0, 0};
                out[1] = {DIMOFS_Y, (DWORD)(LONG)40000, t, 1, 0};
                give = 2;
                if (!peek) g_park = false;
            }
            if (!peek && out && cb == sizeof(DIDEVICEOBJECTDATA)) {
                const DWORD t = GetTickCount();
                if (g_injX && give < *inOut) { out[give++] = {DIMOFS_X, (DWORD)g_injX, t, 2, 0}; g_injX = 0; }
                if (g_injY && give < *inOut) { out[give++] = {DIMOFS_Y, (DWORD)g_injY, t, 3, 0}; g_injY = 0; }
            }
            *inOut = give;
            return DI_OK;
        }
        if (g_injX || g_injY) {
            const DWORD t = GetTickCount();
            if (g_injX) m_queue.push_back({DIMOFS_X, (DWORD)g_injX, t, 2, 0});
            if (g_injY) m_queue.push_back({DIMOFS_Y, (DWORD)g_injY, t, 3, 0});
            g_injX = g_injY = 0;
        }
        if (!g_queueing && m_queue.empty()) {
            HRESULT hr = m_real->GetDeviceData(cb, out, inOut, flags);
            if (SUCCEEDED(hr) && out && inOut && cb == sizeof(DIDEVICEOBJECTDATA) && !(flags & DIGDD_PEEK))
                for (DWORD i = 0; i < *inOut; ++i)
                    if (out[i].dwOfs == DIMOFS_Z) g_wheel += (LONG)out[i].dwData;
            return hr;
        }
        if (!inOut) return DIERR_INVALIDPARAM;
        HRESULT hr = Drain();
        if (FAILED(hr) && m_queue.empty()) return hr;
        const bool peek = (flags & DIGDD_PEEK) != 0;
        DWORD want = *inOut, give = 0;
        if (cb != sizeof(DIDEVICEOBJECTDATA) && out) return m_real->GetDeviceData(cb, out, inOut, flags);
        for (auto it = m_queue.begin(); it != m_queue.end() && give < want; ++it, ++give) {
            if (out) out[give] = *it;
            if (!peek) {
                if (it->dwOfs == DIMOFS_X) g_consumed.x += (LONG)it->dwData;
                else if (it->dwOfs == DIMOFS_Y) g_consumed.y += (LONG)it->dwData;
                else if (it->dwOfs == DIMOFS_Z) g_wheel += (LONG)it->dwData;
            }
        }
        if (!peek) m_queue.erase(m_queue.begin(), m_queue.begin() + give);
        *inOut = give;
        const bool overflow = m_overflow;
        if (!peek) m_overflow = false;
        return overflow ? DI_BUFFEROVERFLOW : DI_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDeviceState(DWORD cb, LPVOID data) override {
        HRESULT hr = m_real->GetDeviceState(cb, data);
        if (g_blocked && SUCCEEDED(hr) && data) memset(data, 0, cb);
        return hr;
    }

    MouseMotion Pending() const {
        MouseMotion m;
        for (const auto& r : m_queue) {
            if (r.dwOfs == DIMOFS_X) m.x += (LONG)r.dwData;
            else if (r.dwOfs == DIMOFS_Y) m.y += (LONG)r.dwData;
        }
        return m;
    }
    void ClearQueueToGame() {}   // queue is always handed to the game in order; nothing dropped

    std::deque<DIDEVICEOBJECTDATA> m_queue;
    bool m_overflow = false;
};


// --- Controller diagnostics -------------------------------------------------------------
// Fable's CJoystickDX (0xAB6B10 / 0xAB6E40) enumerates DI8DEVCLASS_GAMECTRL devices, uses the
// DIJOYSTATE format and maps buffered records by offset: lX/lY -> left stick, lZ/lRz -> right
// stick, buttons 0..11 -> Xbox pad buttons 1..12; lRx/lRy, sliders and the POV hat are ignored.
// This wrapper only logs what the controller sends and what the game asks for.
const char* GameMeaning(DWORD ofs) {
    switch (ofs) {
        case 0x00: return "lX -> game left stick X";
        case 0x04: return "lY -> game left stick Y";
        case 0x08: return "lZ -> game RIGHT stick X";
        case 0x0C: return "lRx (ignored by the game)";
        case 0x10: return "lRy (ignored by the game)";
        case 0x14: return "lRz -> game RIGHT stick Y";
        case 0x18: case 0x1C: return "slider (ignored)";
        case 0x20: case 0x24: case 0x28: case 0x2C: return "POV hat / D-pad (ignored by the game)";
    }
    if (ofs >= 0x30 && ofs < 0x3C) {
        static const char* names[] = {"X", "Y", "BLACK", "A", "B", "WHITE", "btn7", "btn8", "btn9", "btn10", "btn11", "btn12"};
        static char buf[64];
        wsprintfA(buf, "button %lu -> game Xbox '%s'", ofs - 0x30, names[ofs - 0x30]);
        return buf;
    }
    if (ofs >= 0x3C && ofs < 0x50) return "button >= 12 (ignored by the game)";
    return "?";
}

int g_joyLines = 0;
constexpr int kMaxJoyLines = 400;

class JoyDevice final : public FveDIDevice8Base {
public:
    explicit JoyDevice(IDirectInputDevice8W* real) : FveDIDevice8Base(real) {
        DIDEVCAPS caps{};
        caps.dwSize = sizeof(caps);
        if (SUCCEEDED(m_real->GetCapabilities(&caps)))
            FVE_LOG("controller: device caps: %lu axes, %lu buttons, %lu POVs, flags %08lX", caps.dwAxes, caps.dwButtons,
                    caps.dwPOVs, caps.dwFlags);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override { return m_real->QueryInterface(riid, ppv); }
    ULONG STDMETHODCALLTYPE AddRef() override { return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = m_real->Release();
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE SetProperty(REFGUID g, LPCDIPROPHEADER h) override {
        HRESULT hr = m_real->SetProperty(g, h);
        FVE_LOG("controller: game SetProperty(%p, obj %lu how %lu) -> %08lX", &g, h ? h->dwObj : 0, h ? h->dwHow : 0, hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Acquire() override {
        HRESULT hr = m_real->Acquire();
        if (hr != m_lastAcquire) FVE_LOG("controller: Acquire -> %08lX", hr);
        m_lastAcquire = hr;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND w, DWORD f) override {
        HRESULT hr = m_real->SetCooperativeLevel(w, f);
        FVE_LOG("controller: SetCooperativeLevel(flags %08lX) -> %08lX", f, hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceData(DWORD cb, LPDIDEVICEOBJECTDATA out, LPDWORD inOut, DWORD flags) override {
        HRESULT hr = m_real->GetDeviceData(cb, out, inOut, flags);
        if (SUCCEEDED(hr) && out && inOut && cb >= sizeof(DIDEVICEOBJECTDATA) && !(flags & DIGDD_PEEK)) {
            for (DWORD i = 0; i < *inOut && g_joyLines < kMaxJoyLines; ++i) {
                const DWORD ofs = out[i].dwOfs, data = out[i].dwData;
                const bool axis = ofs < 0x20;
                if (axis) {   // log axes only on large moves, so the log is not flooded
                    const long v = (long)data;
                    long& last = m_axis[ofs / 4];
                    if (std::labs(v - last) < 12000) continue;
                    last = v;
                }
                ++g_joyLines;
                FVE_LOG("controller: ofs %02lX data %ld  (%s)", ofs, (long)data, GameMeaning(ofs));
            }
        }
        return hr;
    }
private:
    HRESULT m_lastAcquire = 1;
    long m_axis[8] = {};
};

struct EnumCtx { LPDIENUMDEVICESCALLBACKW cb; LPVOID ref; };
BOOL CALLBACK LogEnum(LPCDIDEVICEINSTANCEW d, LPVOID p) {
    auto* c = static_cast<EnumCtx*>(p);
    char name[260] = {}, prod[260] = {};
    WideCharToMultiByte(CP_UTF8, 0, d->tszInstanceName, -1, name, sizeof(name), nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, d->tszProductName, -1, prod, sizeof(prod), nullptr, nullptr);
    FVE_LOG("controller: game sees device '%s' (%s), type %08lX", name, prod, d->dwDevType);
    return c->cb(d, c->ref);
}

class DInput final : public FveDInput8Base {
public:
    explicit DInput(IDirectInput8W* real) : FveDInput8Base(real) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == kIID_IDirectInput8W) {
            AddRef();
            *ppv = static_cast<IDirectInput8W*>(this);
            return S_OK;
        }
        return m_real->QueryInterface(riid, ppv);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return m_real->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = m_real->Release();
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKW cb, LPVOID ref, DWORD flags) override {
        FVE_LOG("controller: game enumerates devices of class %lu (flags %lu)", type, flags);
        if (!cb) return m_real->EnumDevices(type, cb, ref, flags);
        EnumCtx c{cb, ref};
        HRESULT hr = m_real->EnumDevices(type, &LogEnum, &c, flags);
        FVE_LOG("controller: enumeration done -> %08lX", hr);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFGUID guid, LPDIRECTINPUTDEVICE8W* dev, LPUNKNOWN outer) override {
        HRESULT hr = m_real->CreateDevice(guid, dev, outer);
        const GUID kSysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
        if (SUCCEEDED(hr) && dev && *dev && guid != kGUID_SysMouse && guid != kSysKeyboard) {
            FVE_LOG("controller: game opened a game controller - logging its input");
            *dev = new JoyDevice(*dev);
        }
        if (SUCCEEDED(hr) && dev && *dev && guid == kGUID_SysMouse) {
            Lock l;
            auto* m = new MouseDevice(*dev);
            g_mouse = m;
            *dev = m;
            FVE_LOG("input: system mouse device wrapped");
        }
        return hr;
    }
};

using PFN_DI8Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

HRESULT WINAPI Hook_DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID* out, LPUNKNOWN outer) {
    static PFN_DI8Create real = nullptr;
    if (!real) {
        HMODULE m = GetModuleHandleW(L"dinput8.dll");
        if (!m) m = LoadLibraryW(L"dinput8.dll");
        real = reinterpret_cast<PFN_DI8Create>(GetProcAddress(m, "DirectInput8Create"));
    }
    if (!real) return E_FAIL;
    HRESULT hr = real(inst, ver, riid, out, outer);
    if (SUCCEEDED(hr) && out && *out && riid == kIID_IDirectInput8W) {
        *out = static_cast<IDirectInput8W*>(new DInput(static_cast<IDirectInput8W*>(*out)));
        FVE_LOG("input: IDirectInput8W wrapped");
    } else if (SUCCEEDED(hr)) {
        FVE_LOG("input: DirectInput8Create with a non-W interface - not wrapped");
    }
    return hr;
}

bool HookInstalledHere() {
    // Read the current IAT entry without changing it.
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<char*>(base + imp->Name), "DINPUT8.dll") != 0) continue;
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + imp->FirstThunk);
        for (; iat->u1.Function; ++iat)
            if (iat->u1.Function == reinterpret_cast<uint32_t>(&Hook_DirectInput8Create)) return true;
    }
    return false;
}

}  // namespace

void InstallDirectInputHook() {
    if (!g_csInit) {
        InitializeCriticalSection(&g_cs);
        g_csInit = true;
    }
    if (!PatchImport("DINPUT8.dll", "DirectInput8Create", reinterpret_cast<void*>(&Hook_DirectInput8Create)))
        FVE_LOG("input: could not hook DirectInput8Create (import not found)");
}

void EnsureDirectInputHook() {
    if (!HookInstalledHere()) {
        FVE_LOG("input: DirectInput import was re-bound by the loader - re-hooking");
        InstallDirectInputHook();
    }
}

MouseQueue& MouseQueue::Get() {
    static MouseQueue q;
    return q;
}

bool MouseQueue::HaveMouse() const { return g_mouse != nullptr; }

void MouseQueue::PollDevice() {
    if (!g_csInit || !g_queueing) return;
    Lock l;
    if (g_mouse) g_mouse->Drain();
}

MouseMotion MouseQueue::Pending() const {
    if (!g_csInit) return {};
    Lock l;
    return g_mouse ? g_mouse->Pending() : MouseMotion{};
}

MouseMotion MouseQueue::TakeConsumed() {
    if (!g_csInit) return {};
    Lock l;
    MouseMotion m = g_consumed;
    g_consumed = {};
    return m;
}

void MouseQueue::SetQueueing(bool on) {
    if (!g_csInit) return;
    Lock l;
    g_queueing = on;
}

bool MouseQueue::Queueing() const { return g_queueing; }

}  // namespace fve

namespace fve {
void MouseQueue::SetBlocked(bool on) {
    Lock l;
    if (on && !g_blocked) g_park = true;
    if (!on) g_park = false;
    if (on != g_blocked) FVE_LOG("mouse: %s", on ? "ignored (controller in use)" : "enabled");
    g_blocked = on;
}
bool MouseQueue::Blocked() const { return g_blocked; }
void MouseQueue::InjectMotion(long dx, long dy) {
    if (!g_csInit) return;
    Lock l;
    g_injX += dx;
    g_injY += dy;
}

long MouseQueue::TakeWheel() {
    if (!g_csInit) return 0;
    Lock l;
    long w = g_wheel;
    g_wheel = 0;
    return w;
}
}  // namespace fve

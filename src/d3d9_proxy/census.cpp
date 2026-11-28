#include "d3d9_proxy/census.h"
#include "d3d9_proxy/generated/fvedevice9_base.h"
#include "common/log.h"
#include "common/paths.h"

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace fve {

bool g_census = false;

namespace {

DWORD g_mainThread = 0;
constexpr int kMethods = kFveDevice9MethodCount;

// Calls from other threads: atomic, any thread.
volatile LONG g_foreign[kMethods] = {};
SRWLOCK g_lock = SRWLOCK_INIT;                 // guards the maps and lock statistics below
std::unordered_map<DWORD, unsigned> g_foreignThreads;

// Main-thread window counters (only the creating/presenting thread writes these).
struct Window {
    uint64_t frames = 0, calls = 0, draws = 0, upDraws = 0, zeroPrim = 0, noEffect = 0;
    uint64_t perMethod[kMethods] = {};
    uint64_t state[(int)CensusState::Count] = {}, repeat[(int)CensusState::Count] = {};
} g_win;
LARGE_INTEGER g_qpf{}, g_lastLog{};

// Last value per (kind, slot) for repeat detection; unknown until first set.
constexpr unsigned kSlots = 1024;
uintptr_t g_val[(int)CensusState::Count][kSlots];
bool g_valid[(int)CensusState::Count][kSlots];

// Render-state shadow for zero-work detection (defaults per the D3D9 documentation).
DWORD g_rs[256];
void ResetShadow() {
    for (DWORD& v : g_rs) v = 0;
    g_rs[D3DRS_ZENABLE] = D3DZB_TRUE;
    g_rs[D3DRS_ZWRITEENABLE] = TRUE;
    g_rs[D3DRS_STENCILENABLE] = FALSE;
    g_rs[D3DRS_COLORWRITEENABLE] = 0xF;
    memset(g_valid, 0, sizeof g_valid);
}

// ---- lock statistics ----
enum LockKind { kVB, kIB, kTex, kKinds };
const char* const kKindName[kKinds] = {"vertex buffer", "index buffer", "texture"};
enum LockFlag { kDiscard, kNoOverwrite, kReadOnly, kPlain, kFlags };
const char* const kFlagName[kFlags] = {"DISCARD", "NOOVERWRITE", "READONLY", "no flags"};
struct LockStats {
    uint64_t count[kKinds][kFlags] = {};
    uint64_t stalls[kKinds][kFlags] = {};      // locks over 0.5 ms
    double stallMs[kKinds][kFlags] = {};
    double maxMs = 0;
    int maxKind = 0, maxFlag = 0;
    uint64_t foreign = 0;
} g_locks;

LockFlag Classify(DWORD flags) {
    if (flags & D3DLOCK_DISCARD) return kDiscard;
    if (flags & D3DLOCK_NOOVERWRITE) return kNoOverwrite;
    if (flags & D3DLOCK_READONLY) return kReadOnly;
    return kPlain;
}

void RecordLock(LockKind k, DWORD flags, LONGLONG t0, LONGLONG t1) {
    const double ms = (t1 - t0) * 1000.0 / (double)g_qpf.QuadPart;
    const LockFlag f = Classify(flags);
    const bool foreign = g_mainThread && GetCurrentThreadId() != g_mainThread;
    AcquireSRWLockExclusive(&g_lock);
    ++g_locks.count[k][f];
    if (ms > 0.5) {
        ++g_locks.stalls[k][f];
        g_locks.stallMs[k][f] += ms;
    }
    if (ms > g_locks.maxMs) {
        g_locks.maxMs = ms;
        g_locks.maxKind = k;
        g_locks.maxFlag = f;
    }
    if (foreign) {
        ++g_locks.foreign;
        ++g_foreignThreads[GetCurrentThreadId()];
    }
    ReleaseSRWLockExclusive(&g_lock);
}

LONGLONG Now() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}

// ---- vtable hooks on the runtime's resource classes ----
// IDirect3DVertexBuffer9 / IndexBuffer9: Lock = slot 11, Unlock = 12.
// IDirect3DTexture9: LockRect = slot 19.
struct Hooked { void** vt; void* orig; };
std::vector<Hooked> g_hooks[kKinds];

void* OriginalFor(LockKind k, void* self) {
    void** vt = *reinterpret_cast<void***>(self);
    for (const Hooked& h : g_hooks[k])
        if (h.vt == vt) return h.orig;
    return nullptr;
}

HRESULT STDMETHODCALLTYPE VBLock(IDirect3DVertexBuffer9* self, UINT off, UINT size, void** p, DWORD flags) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DVertexBuffer9*, UINT, UINT, void**, DWORD);
    auto orig = reinterpret_cast<Fn>(OriginalFor(kVB, self));
    const LONGLONG t0 = Now();
    const HRESULT hr = orig(self, off, size, p, flags);
    RecordLock(kVB, flags, t0, Now());
    return hr;
}

HRESULT STDMETHODCALLTYPE IBLock(IDirect3DIndexBuffer9* self, UINT off, UINT size, void** p, DWORD flags) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DIndexBuffer9*, UINT, UINT, void**, DWORD);
    auto orig = reinterpret_cast<Fn>(OriginalFor(kIB, self));
    const LONGLONG t0 = Now();
    const HRESULT hr = orig(self, off, size, p, flags);
    RecordLock(kIB, flags, t0, Now());
    return hr;
}

HRESULT STDMETHODCALLTYPE TexLock(IDirect3DTexture9* self, UINT level, D3DLOCKED_RECT* r, const RECT* rect, DWORD flags) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
    auto orig = reinterpret_cast<Fn>(OriginalFor(kTex, self));
    const LONGLONG t0 = Now();
    const HRESULT hr = orig(self, level, r, rect, flags);
    RecordLock(kTex, flags, t0, Now());
    return hr;
}

void Watch(LockKind k, void* obj, int slot, void* hook) {
    if (!g_census || !obj) return;
    void** vt = *reinterpret_cast<void***>(obj);
    AcquireSRWLockExclusive(&g_lock);
    bool known = false;
    for (const Hooked& h : g_hooks[k]) known |= h.vt == vt;
    if (!known && g_hooks[k].size() < 8) {
        DWORD old;
        if (VirtualProtect(&vt[slot], sizeof(void*), PAGE_READWRITE, &old)) {
            g_hooks[k].push_back({vt, vt[slot]});
            vt[slot] = hook;
            VirtualProtect(&vt[slot], sizeof(void*), old, &old);
            FVE_LOG("census: timing %s locks (vtable %p)", kKindName[k], (void*)vt);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void Log() {
    Window& w = g_win;
    const double f = w.frames ? (double)w.frames : 1.0;
    const double draws = (double)w.draws;
    char line[1024];
    int o = snprintf(line, sizeof line, "census: %llu frames | per frame: %.0f device calls, %.1f draws (%.1f from game memory)",
                     (unsigned long long)w.frames, w.calls / f, draws / f, w.upDraws / f);
    o += snprintf(line + o, sizeof line - o, ", zero-work draws %.2f (no primitives %.2f, nothing written %.2f)",
                  (w.zeroPrim + w.noEffect) / f, w.zeroPrim / f, w.noEffect / f);
    FVE_LOG("%s", line);

    static const char* const kState[] = {"render", "tex-stage", "sampler", "texture", "stream", "indices",
                                         "vshader", "pshader", "decl", "fvf"};
    o = snprintf(line, sizeof line, "census: state changes per frame (share repeating the current value):");
    for (int k = 0; k < (int)CensusState::Count; ++k)
        if (w.state[k])
            o += snprintf(line + o, sizeof line - o, " %s %.0f (%.0f%%)", kState[k], w.state[k] / f,
                          100.0 * w.repeat[k] / (double)w.state[k]);
    FVE_LOG("%s", line);

    // busiest methods
    std::vector<std::pair<uint64_t, int>> top;
    for (int m = 0; m < kMethods; ++m)
        if (w.perMethod[m]) top.push_back({w.perMethod[m], m});
    std::sort(top.rbegin(), top.rend());
    o = snprintf(line, sizeof line, "census: busiest calls per frame:");
    for (size_t i = 0; i < top.size() && i < 10; ++i)
        o += snprintf(line + o, sizeof line - o, " %s %.0f", kFveDevice9MethodNames[top[i].second], top[i].first / f);
    FVE_LOG("%s", line);

    // other threads
    LONG foreignTotal = 0;
    o = snprintf(line, sizeof line, "census: device calls from other threads:");
    for (int m = 0; m < kMethods; ++m) {
        const LONG n = InterlockedExchange(&g_foreign[m], 0);
        if (!n) continue;
        foreignTotal += n;
        if (o < 700) o += snprintf(line + o, sizeof line - o, " %s %ld", kFveDevice9MethodNames[m], n);
    }
    AcquireSRWLockExclusive(&g_lock);
    LockStats L = g_locks;
    g_locks = LockStats{};
    std::unordered_map<DWORD, unsigned> threads;
    threads.swap(g_foreignThreads);
    ReleaseSRWLockExclusive(&g_lock);
    if (!foreignTotal && !L.foreign) snprintf(line + o, sizeof line - o, " none (all on thread %lu)", g_mainThread);
    else snprintf(line + o, sizeof line - o, " | resource locks from other threads %llu | threads %zu",
                  (unsigned long long)L.foreign, threads.size());
    FVE_LOG("%s", line);

    o = snprintf(line, sizeof line, "census: locks per frame:");
    for (int k = 0; k < kKinds; ++k)
        for (int fl = 0; fl < kFlags; ++fl)
            if (L.count[k][fl])
                o += snprintf(line + o, sizeof line - o, " %s %s %.2f%s", kKindName[k], kFlagName[fl], L.count[k][fl] / f,
                              L.stalls[k][fl] ? "" : ",");
    FVE_LOG("%s", line);
    o = snprintf(line, sizeof line, "census: lock stalls over 0.5 ms:");
    bool any = false;
    for (int k = 0; k < kKinds; ++k)
        for (int fl = 0; fl < kFlags; ++fl)
            if (L.stalls[k][fl]) {
                any = true;
                o += snprintf(line + o, sizeof line - o, " %s %s %llu (%.1f ms total),", kKindName[k], kFlagName[fl],
                              (unsigned long long)L.stalls[k][fl], L.stallMs[k][fl]);
            }
    snprintf(line + o, sizeof line - o, any ? " slowest %.2f ms (%s %s)" : " none (slowest %.2f ms)", L.maxMs,
             kKindName[L.maxKind], kFlagName[L.maxFlag]);
    FVE_LOG("%s", line);
    g_win = Window{};
}

}  // namespace

void InitCensus() {
    g_census = GetPrivateProfileIntW(L"Diagnostics", L"Census", 0, ConfigPath().c_str()) != 0;
    QueryPerformanceFrequency(&g_qpf);
    ResetShadow();
    if (g_census) FVE_LOG("census: Direct3D 9 call census on (summary every 10 s)");
}

void CensusDeviceCreated() {
    if (!g_census) return;
    if (!g_mainThread) FVE_LOG("census: device thread %lu", GetCurrentThreadId());
    g_mainThread = GetCurrentThreadId();
    ResetShadow();
}

void CensusCall(int m) {
    if (!g_mainThread || m < 0 || m >= kMethods) return;
    if (GetCurrentThreadId() != g_mainThread) {
        InterlockedIncrement(&g_foreign[m]);
        AcquireSRWLockExclusive(&g_lock);
        ++g_foreignThreads[GetCurrentThreadId()];
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    ++g_win.calls;
    ++g_win.perMethod[m];
}

void CensusValue(CensusState kind, unsigned slot, uintptr_t value) {
    if (!g_census || GetCurrentThreadId() != g_mainThread) return;
    const int k = (int)kind;
    ++g_win.state[k];
    if (slot >= kSlots) return;
    if (g_valid[k][slot] && g_val[k][slot] == value) ++g_win.repeat[k];
    g_val[k][slot] = value;
    g_valid[k][slot] = true;
}

void CensusRenderState(D3DRENDERSTATETYPE s, DWORD v) {
    if (!g_census || GetCurrentThreadId() != g_mainThread) return;
    const bool known = (unsigned)s < 256;
    ++g_win.state[(int)CensusState::Render];
    if (known && g_rs[s] == v) ++g_win.repeat[(int)CensusState::Render];
    if (known) g_rs[s] = v;
}

void CensusDraw(UINT prims, bool user) {
    if (!g_census || GetCurrentThreadId() != g_mainThread) return;
    ++g_win.draws;
    if (user) ++g_win.upDraws;
    if (!prims) ++g_win.zeroPrim;
    else if (g_rs[D3DRS_COLORWRITEENABLE] == 0 && !g_rs[D3DRS_STENCILENABLE] &&
             (g_rs[D3DRS_ZENABLE] == D3DZB_FALSE || !g_rs[D3DRS_ZWRITEENABLE]))
        ++g_win.noEffect;
}

void CensusReset() { ResetShadow(); }

void CensusFrame() {
    if (!g_census) return;
    ++g_win.frames;
    const LONGLONG now = Now();
    if (!g_lastLog.QuadPart) g_lastLog.QuadPart = now;
    if ((now - g_lastLog.QuadPart) > 10 * g_qpf.QuadPart) {
        g_lastLog.QuadPart = now;
        Log();
    }
}

void CensusWatchVertexBuffer(IDirect3DVertexBuffer9* vb) { Watch(kVB, vb, 11, (void*)&VBLock); }
void CensusWatchIndexBuffer(IDirect3DIndexBuffer9* ib) { Watch(kIB, ib, 11, (void*)&IBLock); }
void CensusWatchTexture(IDirect3DTexture9* tex) { Watch(kTex, tex, 19, (void*)&TexLock); }

}  // namespace fve

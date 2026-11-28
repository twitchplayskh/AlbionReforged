#include "compatibility/fast_inflate.h"
#include "common/log.h"
#include "common/paths.h"
#include "compatibility/version.h"
#include "hooks/patch.h"

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <zlib.h>   // zlib-ng, zlib-compatible API (symbols prefixed fve_)

namespace fve {
namespace {

// Fable TLC (Steam) zlib 1.2.1 entry points, all cdecl. Prologue bytes are checked before
// patching; each copied prologue is whole instructions without relative operands.
struct Entry {
    const char* name;
    uint32_t addr;
    uint8_t prologue[8];
    uint32_t len;          // bytes moved into the trampoline (>= 5)
    void* replacement;
    void* original;        // trampoline: copied prologue + jmp back
};

using PFN_inflate = int(__cdecl*)(z_streamp, int);
using PFN_stream = int(__cdecl*)(z_streamp);

CRITICAL_SECTION g_lock;
std::unordered_set<void*> g_ours;   // internal states created by zlib-ng

bool Ours(z_streamp s) {
    if (!s || !s->state) return false;
    EnterCriticalSection(&g_lock);
    const bool ours = g_ours.count(s->state) != 0;
    LeaveCriticalSection(&g_lock);
    return ours;
}

void Track(void* state, bool add) {
    EnterCriticalSection(&g_lock);
    if (add) g_ours.insert(state);
    else g_ours.erase(state);
    LeaveCriticalSection(&g_lock);
}

// ---- Diagnostics: how long before the game decompresses a chunk did it arrive from disk? ----
// Decides whether chunks could be decompressed in the background ahead of time.
struct ReadRec { uintptr_t lo, hi; LONGLONG tIssue, tDone; DWORD thread; };
constexpr unsigned kReads = 1024;
ReadRec g_reads[kReads];
unsigned g_readN = 0;
SRWLOCK g_readLock = SRWLOCK_INIT;
std::unordered_map<LPOVERLAPPED, std::pair<LPOVERLAPPED_COMPLETION_ROUTINE, unsigned>> g_pendingReads;
using PFN_ReadFile = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
using PFN_ReadFileEx = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPOVERLAPPED, LPOVERLAPPED_COMPLETION_ROUTINE);
PFN_ReadFile g_ReadFile = nullptr;
PFN_ReadFileEx g_ReadFileEx = nullptr;

LONGLONG Qpc() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}
double QpcMs(LONGLONG d) {
    static const double inv = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / (double)f.QuadPart; }();
    return d * inv;
}

unsigned RecordRead(LPVOID buf, DWORD n, bool done) {
    AcquireSRWLockExclusive(&g_readLock);
    const unsigned idx = g_readN++ % kReads;
    const LONGLONG now = Qpc();
    g_reads[idx] = {reinterpret_cast<uintptr_t>(buf), reinterpret_cast<uintptr_t>(buf) + n, now, done ? now : 0,
                    GetCurrentThreadId()};
    ReleaseSRWLockExclusive(&g_readLock);
    return idx;
}

BOOL WINAPI Hook_ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ovl) {
    const BOOL ok = g_ReadFile(h, buf, n, got, ovl);
    if (buf && n >= 64) RecordRead(buf, n, ok || GetLastError() != ERROR_IO_PENDING);
    return ok;
}

void CALLBACK ReadDone(DWORD err, DWORD bytes, LPOVERLAPPED ovl) {
    LPOVERLAPPED_COMPLETION_ROUTINE orig = nullptr;
    AcquireSRWLockExclusive(&g_readLock);
    auto it = g_pendingReads.find(ovl);
    if (it != g_pendingReads.end()) {
        orig = it->second.first;
        g_reads[it->second.second].tDone = Qpc();
        g_pendingReads.erase(it);
    }
    ReleaseSRWLockExclusive(&g_readLock);
    if (orig) orig(err, bytes, ovl);
}

BOOL WINAPI Hook_ReadFileEx(HANDLE h, LPVOID buf, DWORD n, LPOVERLAPPED ovl, LPOVERLAPPED_COMPLETION_ROUTINE cb) {
    if (!buf || n < 64 || !ovl || !cb) return g_ReadFileEx(h, buf, n, ovl, cb);
    const unsigned idx = RecordRead(buf, n, false);
    AcquireSRWLockExclusive(&g_readLock);
    g_pendingReads[ovl] = {cb, idx};
    ReleaseSRWLockExclusive(&g_readLock);
    const BOOL ok = g_ReadFileEx(h, buf, n, ovl, &ReadDone);
    if (!ok) {
        AcquireSRWLockExclusive(&g_readLock);
        g_pendingReads.erase(ovl);
        ReleaseSRWLockExclusive(&g_readLock);
    }
    return ok;
}

struct ChunkStats {
    unsigned chunks = 0, matched = 0, pendingAtUse = 0;
    double inflateMs = 0, maxMs = 0;
    uint64_t bytesIn = 0, bytesOut = 0;
    std::vector<float> gaps;                       // ms from read completion to decompression
    std::unordered_map<DWORD, unsigned> threads;   // decompressing thread -> chunks
    std::unordered_map<DWORD, unsigned> readers;   // reading thread -> matched chunks
    LONGLONG lastLog = 0;
} g_chunk;
CRITICAL_SECTION g_statLock;

void LogChunkStats(bool force) {
    ChunkStats& c = g_chunk;
    const LONGLONG now = Qpc();
    if (!force && (c.chunks < 1 || QpcMs(now - c.lastLog) < 10000.0)) return;
    c.lastLog = now;
    if (!c.chunks) return;
    std::vector<float> g = c.gaps;
    std::sort(g.begin(), g.end());
    auto pct = [&](double q) { return g.empty() ? -1.0 : (double)g[(size_t)(q * (g.size() - 1))]; };
    char thr[160] = {}, rd[160] = {};
    int o = 0;
    for (auto& [t, n] : c.threads) o += snprintf(thr + o, sizeof(thr) - o, "%lu:%u ", t, n);
    o = 0;
    for (auto& [t, n] : c.readers) o += snprintf(rd + o, sizeof(rd) - o, "%lu:%u ", t, n);
    FVE_LOG("inflate-stats: %u chunks %.1f MB -> %.1f MB, %.1f ms total, max %.2f ms; %u matched a disk read "
            "(%u still in flight) gap ms p10 %.1f p50 %.1f p90 %.1f; decompress threads %s; read threads %s",
            c.chunks, c.bytesIn / 1048576.0, c.bytesOut / 1048576.0, c.inflateMs, c.maxMs, c.matched,
            c.pendingAtUse, pct(0.1), pct(0.5), pct(0.9), thr, rd);
    c = ChunkStats{};
    c.lastLog = now;
}

int __cdecl Hook_inflateInit_(z_streamp strm, const char* version, int streamSize);
int __cdecl Hook_inflate(z_streamp strm, int flush);
int __cdecl Hook_inflateReset(z_streamp strm);
int __cdecl Hook_inflateEnd(z_streamp strm);

Entry g_entries[] = {
    {"inflateInit_", 0xC02310, {0x8B, 0x44, 0x24, 0x0C, 0x8B, 0x4C, 0x24, 0x08}, 8, (void*)&Hook_inflateInit_, nullptr},
    {"inflate", 0xC02470, {0x8B, 0x44, 0x24, 0x04, 0x83, 0xEC, 0x38}, 7, (void*)&Hook_inflate, nullptr},
    {"inflateReset", 0xC021F0, {0x8B, 0x54, 0x24, 0x04, 0x33, 0xC9}, 6, (void*)&Hook_inflateReset, nullptr},
    {"inflateEnd", 0xC038D0, {0x56, 0x8B, 0x74, 0x24, 0x08}, 5, (void*)&Hook_inflateEnd, nullptr},
};
enum { kInit, kInflate, kReset, kEnd };

volatile LONG g_calls = 0, g_foreign = 0;

int __cdecl Hook_inflateInit_(z_streamp strm, const char* version, int streamSize) {
    if (!strm || streamSize != (int)sizeof(z_stream) || !version || version[0] != '1')
        return reinterpret_cast<int(__cdecl*)(z_streamp, const char*, int)>(g_entries[kInit].original)(
            strm, version, streamSize);
    const int r = inflateInit(strm);   // zlib-ng; uses the game's zalloc/zfree/opaque
    if (r == Z_OK) Track(strm->state, true);
    return r;
}

int __cdecl Hook_inflate(z_streamp strm, int flush) {
    if (!Ours(strm)) {
        if (InterlockedIncrement(&g_foreign) == 1) FVE_LOG("inflate: a stream not created by zlib-ng - using the game's zlib");
        return reinterpret_cast<PFN_inflate>(g_entries[kInflate].original)(strm, flush);
    }
    if (InterlockedIncrement(&g_calls) == 1) FVE_LOG("inflate: first zlib-ng inflate call (flush %d)", flush);
    const bool chunkStart = strm->total_in == 0;
    const uintptr_t in = reinterpret_cast<uintptr_t>(strm->next_in);
    const uLong outBefore = strm->total_out, inBefore = strm->total_in;
    const LONGLONG t0 = Qpc();
    const int r = inflate(strm, flush);
    const LONGLONG t1 = Qpc();
    EnterCriticalSection(&g_statLock);
    ChunkStats& c = g_chunk;
    const double ms = QpcMs(t1 - t0);
    c.inflateMs += ms;
    c.maxMs = std::max(c.maxMs, ms);
    c.bytesIn += strm->total_in - inBefore;
    c.bytesOut += strm->total_out - outBefore;
    if (chunkStart) {
        ++c.chunks;
        ++c.threads[GetCurrentThreadId()];
        AcquireSRWLockShared(&g_readLock);
        const unsigned n = std::min(g_readN, kReads);
        for (unsigned k = 1; k <= n; ++k) {
            const ReadRec& rr = g_reads[(g_readN - k) % kReads];
            if (in >= rr.lo && in < rr.hi) {
                ++c.matched;
                ++c.readers[rr.thread];
                if (!rr.tDone) ++c.pendingAtUse;
                else if (c.gaps.size() < 20000) c.gaps.push_back((float)QpcMs(t0 - rr.tDone));
                break;
            }
        }
        ReleaseSRWLockShared(&g_readLock);
    }
    LogChunkStats(false);
    LeaveCriticalSection(&g_statLock);
    return r;
}

int __cdecl Hook_inflateReset(z_streamp strm) {
    if (!Ours(strm)) return reinterpret_cast<PFN_stream>(g_entries[kReset].original)(strm);
    return inflateReset(strm);
}

int __cdecl Hook_inflateEnd(z_streamp strm) {
    if (!Ours(strm)) return reinterpret_cast<PFN_stream>(g_entries[kEnd].original)(strm);
    void* state = strm->state;
    const int r = inflateEnd(strm);
    Track(state, false);
    return r;
}

}  // namespace

void InstallFastInflate() {
    if (!ActiveProfile()) return;
    if (!GetPrivateProfileIntW(L"Compatibility", L"FastInflate", 1, ConfigPath().c_str())) {
        FVE_LOG("inflate: zlib-ng replacement disabled in the ini");
        return;
    }
    for (const Entry& e : g_entries)
        if (!BytesEqual(e.addr, e.prologue, e.len)) {
            FVE_LOG("inflate: %s at 0x%08X does not match - zlib-ng replacement not installed", e.name, e.addr);
            return;
        }
    InitializeCriticalSection(&g_lock);
    auto* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return;
    for (Entry& e : g_entries) {
        // Trampoline to the original: moved prologue, then jmp to the rest of the function.
        memcpy(tramp, e.prologue, e.len);
        tramp[e.len] = 0xE9;
        const int32_t back = (int32_t)(e.addr + e.len) - (int32_t)(uintptr_t)(tramp + e.len + 5);
        memcpy(tramp + e.len + 1, &back, 4);
        e.original = tramp;
        tramp += 32;
    }
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    for (Entry& e : g_entries) {
        uint8_t jmp[8];
        jmp[0] = 0xE9;
        const int32_t rel = (int32_t)(uintptr_t)e.replacement - (int32_t)(e.addr + 5);
        memcpy(jmp + 1, &rel, 4);
        for (uint32_t i = 5; i < e.len; ++i) jmp[i] = 0xCC;   // never reached
        WriteCode(e.addr, jmp, e.len);
    }
    FVE_LOG("inflate: game zlib 1.2.1 inflate redirected to zlib-ng %s", zlibVersion());
    InitializeCriticalSection(&g_statLock);
    g_chunk.lastLog = Qpc();
    if (GetPrivateProfileIntW(L"Diagnostics", L"InflateTrace", 0, ConfigPath().c_str())) {
        g_ReadFile = reinterpret_cast<PFN_ReadFile>(PatchImport("KERNEL32.dll", "ReadFile", (void*)&Hook_ReadFile));
        g_ReadFileEx = reinterpret_cast<PFN_ReadFileEx>(PatchImport("KERNEL32.dll", "ReadFileEx", (void*)&Hook_ReadFileEx));
        if (!g_ReadFile) g_ReadFile = &ReadFile;
        if (!g_ReadFileEx) g_ReadFileEx = &ReadFileEx;
        FVE_LOG("inflate: read/decompress timing trace on");
    }
}

}  // namespace fve

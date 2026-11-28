#include "timing/profiler.h"
#include "common/log.h"
#include "common/paths.h"

#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>
#include <d3d9.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fve {
namespace {

constexpr int kStackWords = 1024;          // 4 KB of stack scanned per sample
constexpr DWORD kReportMs = 15000;

// Display mode of the current device: each report covers one mode (menus and gameplay use
// different back buffers), and a change starts a new report.
volatile LONG g_modeSerial = 0;
volatile LONG g_modeW = 0, g_modeH = 0, g_modeInterval = 0;

HANDLE g_target = nullptr;
uintptr_t g_stackBase = 0;
uintptr_t g_textLo = 0, g_textHi = 0;      // Fable.exe code section
uintptr_t g_exeLo = 0, g_exeHi = 0;
std::wstring g_path;
volatile LONG g_frames = 0;

// ---- frame spikes: frames much longer than the running average, with the main-thread
// samples taken during them ----
struct Sample { LONGLONG qpc; uint32_t eip, caller, fable; };
constexpr int kRing = 4096;
Sample g_ring[kRing];          // written and read by the sampler thread only
uint32_t g_ringN = 0;

struct Spike { LONGLONG t0, t1; float ms, presMs, paceMs; };
std::vector<Spike> g_spikeQueue;   // main thread -> sampler, under g_cs
float g_lastPresMs = 0, g_lastPaceMs = 0;

struct SpikeStats {
    uint32_t count = 0, samples = 0, gpuSide = 0;
    double msSum = 0;
    struct Worst { float ms, presMs, paceMs; uint32_t samples; uint32_t top; };
    std::vector<Worst> worst;
    std::unordered_map<uint32_t, uint32_t> exclusive, callers, fable;
};

struct Module {
    uintptr_t lo = 0, hi = 0;
    std::string name;
    bool system = false;                                  // Windows / C runtime: look past it for the caller
    std::vector<std::pair<uintptr_t, uintptr_t>> exec;    // executable sections
};
std::vector<Module> g_mods;

const char* const kSystem[] = {"ntdll.dll", "win32u.dll", "kernelbase.dll", "kernel32.dll", "user32.dll",
                               "gdi32.dll", "gdi32full.dll", "msvcrt.dll", "ucrtbase.dll", "msvcr71.dll",
                               "wow64.dll", "wow64win.dll", "combase.dll", "rpcrt4.dll", "sechost.dll"};

void RefreshModules() {
    HMODULE list[512];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), list, sizeof list, &bytes)) return;
    g_mods.clear();
    for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < 512; ++i) {
        MODULEINFO mi{};
        if (!K32GetModuleInformation(GetCurrentProcess(), list[i], &mi, sizeof mi)) continue;
        Module m;
        m.lo = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
        m.hi = m.lo + mi.SizeOfImage;
        char path[MAX_PATH] = {};
        GetModuleFileNameA(list[i], path, MAX_PATH);
        const char* slash = strrchr(path, '\\');
        m.name = slash ? slash + 1 : path;
        for (const char* sys : kSystem)
            if (_stricmp(m.name.c_str(), sys) == 0) m.system = true;
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(m.lo);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(m.lo + dos->e_lfanew);
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (int k = 0; k < nt->FileHeader.NumberOfSections; ++k)
            if (sec[k].Characteristics & IMAGE_SCN_MEM_EXECUTE)
                m.exec.push_back({m.lo + sec[k].VirtualAddress, m.lo + sec[k].VirtualAddress + sec[k].Misc.VirtualSize});
        g_mods.push_back(std::move(m));
    }
    std::sort(g_mods.begin(), g_mods.end(), [](const Module& a, const Module& b) { return a.lo < b.lo; });
}

const Module* FindModule(uintptr_t a) {
    auto it = std::upper_bound(g_mods.begin(), g_mods.end(), a, [](uintptr_t v, const Module& m) { return v < m.lo; });
    if (it == g_mods.begin()) return nullptr;
    --it;
    return a < it->hi ? &*it : nullptr;
}

bool InExec(const Module& m, uintptr_t a) {
    for (auto& r : m.exec)
        if (a >= r.first && a < r.second) return true;
    return false;
}

// Any module: true if a CALL instruction ends right before 'ret'.
bool CallBefore(const Module& m, uintptr_t ret) {
    if (!InExec(m, ret) || !InExec(m, ret - 7)) return false;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(ret);
    return b[-5] == 0xE8 || (b[-2] == 0xFF && (b[-1] & 0x38) == 0x10) || (b[-3] == 0xFF && (b[-2] & 0x38) == 0x10) ||
           (b[-6] == 0xFF && (b[-5] & 0x38) == 0x10) || (b[-7] == 0xFF && (b[-6] & 0x38) == 0x10);
}

// "module!export+0xNN" for the nearest exported function at or below the address.
std::string Describe(uintptr_t a) {
    if (a >= g_exeLo && a < g_exeHi) {
        char buf[32];
        snprintf(buf, sizeof buf, "0x%08X", (unsigned)a);
        return buf;
    }
    const Module* m = FindModule(a);
    if (!m) return "?";
    const char* best = nullptr;
    uintptr_t bestRva = 0;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(m->lo);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(m->lo + dos->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const uintptr_t rva = a - m->lo;
    if (dir.VirtualAddress && dir.Size) {
        auto* ex = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(m->lo + dir.VirtualAddress);
        auto* funcs = reinterpret_cast<DWORD*>(m->lo + ex->AddressOfFunctions);
        auto* names = reinterpret_cast<DWORD*>(m->lo + ex->AddressOfNames);
        auto* ords = reinterpret_cast<WORD*>(m->lo + ex->AddressOfNameOrdinals);
        for (DWORD i = 0; i < ex->NumberOfNames; ++i) {
            const uintptr_t f = funcs[ords[i]];
            if (f <= rva && f >= bestRva && !(f >= dir.VirtualAddress && f < dir.VirtualAddress + dir.Size)) {
                bestRva = f;
                best = reinterpret_cast<const char*>(m->lo + names[i]);
            }
        }
    }
    char buf[256];
    if (best && rva - bestRva < 0x4000)
        snprintf(buf, sizeof buf, "%s!%s+0x%X", m->name.c_str(), best, (unsigned)(rva - bestRva));
    else
        snprintf(buf, sizeof buf, "%s+0x%X", m->name.c_str(), (unsigned)rva);
    return buf;
}

struct Counts {
    uint64_t samples = 0, failed = 0;
    std::unordered_map<uint32_t, uint32_t> exclusive;   // EIP & ~0xF
    std::unordered_map<uint32_t, uint32_t> inclusive;   // Fable.exe call targets on the stack
    std::unordered_map<uint32_t, uint32_t> sites;       // Fable.exe return sites on the stack
    std::unordered_map<uint32_t, uint32_t> callers;     // first non-system caller when stopped in system code
    std::unordered_map<uint32_t, uint32_t> fableEntry;  // Fable.exe call that led outside the game
    LONG w = 0, h = 0, interval = 0;
    SpikeStats spikes;
};

bool InText(uintptr_t a) { return a >= g_textLo && a < g_textHi; }

// True if the bytes before a stack value form a CALL instruction ending there.
bool CallPreceded(uintptr_t ret, uint32_t* target) {
    if (ret < g_textLo + 7 || !InText(ret)) return false;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(ret);
    if (b[-5] == 0xE8) {
        const uintptr_t t = ret + *reinterpret_cast<const int32_t*>(b - 4);
        *target = InText(t) ? (uint32_t)t : 0;
        return true;
    }
    *target = 0;
    return (b[-2] == 0xFF && (b[-1] & 0x38) == 0x10) || (b[-3] == 0xFF && (b[-2] & 0x38) == 0x10) ||
           (b[-6] == 0xFF && (b[-5] & 0x38) == 0x10) || (b[-7] == 0xFF && (b[-6] & 0x38) == 0x10);
}


// ---- frame costs measured on the main thread (GPU timestamps, Present and pacing time) ----
CRITICAL_SECTION g_cs;
bool g_enabled = false;
struct FrameCosts {
    uint32_t gpuN = 0, gpuLost = 0, presN = 0;
    double gpuSum = 0, gpuMax = 0, presSum = 0, presMax = 0, paceSum = 0, paceMax = 0;
} g_costs;

struct GpuTimer {
    IDirect3DDevice9* dev = nullptr;
    IDirect3DQuery9* freq = nullptr;
    UINT64 hz = 0;
    IDirect3DQuery9* ts[8][2] = {};
    bool pending[8] = {};
    int cur = -1;
    bool failed = false;
    void Release() {
        if (freq) freq->Release();
        for (auto& p : ts)
            for (auto*& q : p)
                if (q) { q->Release(); q = nullptr; }
        freq = nullptr;
        dev = nullptr;
        hz = 0;
        cur = -1;
        for (bool& b : pending) b = false;
    }
} g_gpu;

void PollGpu() {
    if (!g_gpu.hz && g_gpu.freq) g_gpu.freq->GetData(&g_gpu.hz, sizeof g_gpu.hz, 0);
    for (int i = 0; i < 8; ++i) {
        if (!g_gpu.pending[i]) continue;
        UINT64 a = 0, b = 0;
        if (g_gpu.ts[i][1]->GetData(&b, sizeof b, 0) != S_OK || g_gpu.ts[i][0]->GetData(&a, sizeof a, 0) != S_OK)
            continue;
        g_gpu.pending[i] = false;
        if (!g_gpu.hz || b < a) continue;
        const double ms = (b - a) * 1000.0 / (double)g_gpu.hz;
        EnterCriticalSection(&g_cs);
        g_costs.gpuSum += ms;
        g_costs.gpuMax = std::max(g_costs.gpuMax, ms);
        ++g_costs.gpuN;
        LeaveCriticalSection(&g_cs);
    }
}

void WriteGpu(FILE* f) {
    EnterCriticalSection(&g_cs);
    FrameCosts c = g_costs;
    g_costs = FrameCosts{};
    LeaveCriticalSection(&g_cs);
    if (!f) return;
    fprintf(f, "-- per-frame costs\n");
    if (c.gpuN)
        fprintf(f, "  GPU work per frame (timestamps)   avg %6.2f ms  max %6.2f ms  (%u frames, %u lost)\n",
                c.gpuSum / c.gpuN, c.gpuMax, c.gpuN, c.gpuLost);
    else
        fprintf(f, "  GPU work per frame: no timestamp results%s\n", g_gpu.failed ? " (queries unsupported)" : "");
    if (c.presN) {
        fprintf(f, "  time inside Present (DXVK/driver) avg %6.2f ms  max %6.2f ms\n", c.presSum / c.presN, c.presMax);
        fprintf(f, "  time in frame pacing/limiter     avg %6.2f ms  max %6.2f ms\n", c.paceSum / c.presN, c.paceMax);
    }
}

template <class Map>
std::vector<std::pair<uint32_t, uint32_t>> Top(const Map& m, size_t n) {
    std::vector<std::pair<uint32_t, uint32_t>> v(m.begin(), m.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
    if (v.size() > n) v.resize(n);
    return v;
}

void Report(const Counts& c, DWORD seconds, LONG frames) {
    FILE* f = _wfopen(g_path.c_str(), L"a");
    if (!f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    const double total = c.samples ? (double)c.samples : 1.0;
    fprintf(f, "\n==== %02d:%02d:%02d  main thread, last %lus: %llu samples (%llu failed), %ld frames (%.1f fps)\n"
               "     back buffer %ldx%ld, %s\n",
            st.wHour, st.wMinute, st.wSecond, seconds, (unsigned long long)c.samples,
            (unsigned long long)c.failed, frames, seconds ? frames / (double)seconds : 0.0, c.w, c.h,
            c.interval == (LONG)D3DPRESENT_INTERVAL_IMMEDIATE ? "VSync off" : "VSync on");

    std::unordered_map<std::string, uint32_t> mods;
    for (auto& [addr, n] : c.exclusive) {
        const Module* m = FindModule(addr);
        mods[m ? m->name : std::string("?")] += n;
    }
    fprintf(f, "-- time by module (exclusive)\n");
    std::vector<std::pair<std::string, uint32_t>> mv(mods.begin(), mods.end());
    std::sort(mv.begin(), mv.end(), [](auto& a, auto& b) { return a.second > b.second; });
    for (auto& [m, n] : mv) fprintf(f, "  %6.2f%%  %s\n", 100.0 * n / total, m.c_str());

    fprintf(f, "-- hottest code (exclusive, 16-byte buckets)\n");
    for (auto& [a, n] : Top(c.exclusive, 40)) fprintf(f, "  %6.2f%%  %s\n", 100.0 * n / total, Describe(a).c_str());
    fprintf(f, "-- who called into Windows/CRT code (first non-system return address on the stack)\n");
    for (auto& [a, n] : Top(c.callers, 40)) fprintf(f, "  %6.2f%%  %s\n", 100.0 * n / total, Describe(a).c_str());
    fprintf(f, "-- Fable.exe call that led out of the game's code (time spent in DXVK/driver/Windows below it)\n");
    for (auto& [a, n] : Top(c.fableEntry, 25)) fprintf(f, "  %6.2f%%  ret 0x%08X\n", 100.0 * n / total, a);
    fprintf(f, "-- Fable.exe functions, inclusive (time inside the function or anything it calls)\n");
    for (auto& [a, n] : Top(c.inclusive, 50)) fprintf(f, "  %6.2f%%  0x%08X\n", 100.0 * n / total, a);
    fprintf(f, "-- Fable.exe call sites on the stack, inclusive\n");
    for (auto& [a, n] : Top(c.sites, 30)) fprintf(f, "  %6.2f%%  ret 0x%08X\n", 100.0 * n / total, a);
    const SpikeStats& sp = c.spikes;
    fprintf(f, "-- frame spikes (frames over 2.5x the running average and at least 4 ms longer)\n");
    if (!sp.count) {
        fprintf(f, "  none\n");
    } else {
        fprintf(f, "  %u spikes, avg %.2f ms; %u mostly waiting on the GPU/Present, %u mostly CPU work\n",
                sp.count, sp.msSum / sp.count, sp.gpuSide, sp.count - sp.gpuSide);
        auto worst = sp.worst;
        std::sort(worst.begin(), worst.end(), [](auto& a, auto& b) { return a.ms > b.ms; });
        if (worst.size() > 12) worst.resize(12);
        for (auto& w : worst)
            fprintf(f, "    %7.2f ms  (Present %5.2f, pacing %5.2f, %u samples)  mostly in %s\n", w.ms, w.presMs,
                    w.paceMs, w.samples, w.top ? Describe(w.top).c_str() : "-");
        const double st = sp.samples ? (double)sp.samples : 1.0;
        fprintf(f, "  where the main thread was during spikes (%u samples):\n", sp.samples);
        for (auto& [a, n] : Top(sp.exclusive, 20)) fprintf(f, "    %6.2f%%  %s\n", 100.0 * n / st, Describe(a).c_str());
        fprintf(f, "  caller of Windows/CRT code during spikes:\n");
        for (auto& [a, n] : Top(sp.callers, 12)) fprintf(f, "    %6.2f%%  %s\n", 100.0 * n / st, Describe(a).c_str());
        fprintf(f, "  Fable.exe call that led out of the game during spikes:\n");
        for (auto& [a, n] : Top(sp.fable, 12)) fprintf(f, "    %6.2f%%  ret 0x%08X\n", 100.0 * n / st, a);
    }
    WriteGpu(f);
    fclose(f);
}

// Attributes finished spikes (all their samples taken) to the samples in the ring.
void ProcessSpikes(SpikeStats& st, LONGLONG latest) {
    std::vector<Spike> ready;
    EnterCriticalSection(&g_cs);
    for (size_t i = 0; i < g_spikeQueue.size();) {
        if (g_spikeQueue[i].t1 <= latest) {
            ready.push_back(g_spikeQueue[i]);
            g_spikeQueue.erase(g_spikeQueue.begin() + i);
        } else {
            ++i;
        }
    }
    LeaveCriticalSection(&g_cs);
    for (const Spike& sp : ready) {
        ++st.count;
        st.msSum += sp.ms;
        if (sp.presMs + sp.paceMs > sp.ms * 0.5f) ++st.gpuSide;
        std::unordered_map<uint32_t, uint32_t> local;
        uint32_t n = 0;
        const uint32_t avail = std::min<uint32_t>(g_ringN, kRing);
        for (uint32_t k = 1; k <= avail; ++k) {
            const Sample& smp = g_ring[(g_ringN - k) % kRing];
            if (smp.qpc < sp.t0) break;
            if (smp.qpc > sp.t1) continue;
            ++n;
            ++local[smp.eip];
            ++st.exclusive[smp.eip];
            if (smp.caller) ++st.callers[smp.caller];
            if (smp.fable) ++st.fable[smp.fable];
        }
        st.samples += n;
        uint32_t top = 0, topN = 0;
        for (auto& [a, k] : local)
            if (k > topN) topN = k, top = a;
        if (st.worst.size() < 256) st.worst.push_back({sp.ms, sp.presMs, sp.paceMs, n, top});
    }
}

DWORD WINAPI SamplerThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    timeBeginPeriod(1);
    static uint32_t stack[kStackWords];
    Counts c;
    std::unordered_set<uint32_t> seenT, seenS;
    DWORD start = GetTickCount();
    LONG startFrames = g_frames;
    LONG serial = g_modeSerial;
    c.w = g_modeW, c.h = g_modeH, c.interval = g_modeInterval;
    for (;;) {
        Sleep(1);
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        int words = 0;
        if (SuspendThread(g_target) == (DWORD)-1) break;
        // Only plain memory copies while the thread is stopped: it may hold the heap lock.
        const bool ok = GetThreadContext(g_target, &ctx) != 0;
        if (ok && ctx.Esp && ctx.Esp < g_stackBase) {
            words = (int)std::min<uintptr_t>((g_stackBase - ctx.Esp) / 4, kStackWords);
            memcpy(stack, reinterpret_cast<const void*>(ctx.Esp), words * 4);
        }
        ResumeThread(g_target);
        LARGE_INTEGER sampleQpc;
        QueryPerformanceCounter(&sampleQpc);
        if (!ok) {
            ++c.failed;
            continue;
        }
        ++c.samples;
        ++c.exclusive[ctx.Eip & ~0xFu];
        uint32_t fableRet = 0, callerRet = 0;
        if (!InText(ctx.Eip)) {
            for (int i = 0; i < words; ++i) {
                uint32_t t;
                if (CallPreceded(stack[i], &t)) {
                    fableRet = stack[i];
                    ++c.fableEntry[stack[i]];
                    break;
                }
            }
        }
        if (const Module* m = FindModule(ctx.Eip); m && m->system) {
            for (int i = 0; i < words; ++i) {
                const Module* cm = FindModule(stack[i]);
                if (cm && !cm->system && CallBefore(*cm, stack[i])) {
                    callerRet = stack[i];
                    ++c.callers[stack[i]];
                    break;
                }
            }
        }
        g_ring[g_ringN % kRing] = Sample{sampleQpc.QuadPart, ctx.Eip & ~0xFu, callerRet, fableRet};
        ++g_ringN;
        ProcessSpikes(c.spikes, sampleQpc.QuadPart);
        seenT.clear();
        seenS.clear();
        for (int i = 0; i < words; ++i) {
            uint32_t target;
            if (!CallPreceded(stack[i], &target)) continue;
            if (seenS.insert(stack[i]).second) ++c.sites[stack[i]];
            if (target && seenT.insert(target).second) ++c.inclusive[target];
        }
        const DWORD now = GetTickCount();
        const bool modeChanged = g_modeSerial != serial;
        if (now - start >= kReportMs || modeChanged) {
            if (now - start >= 3000) {   // shorter windows (loading, mode switches) are dropped
                RefreshModules();
                Report(c, (now - start) / 1000, g_frames - startFrames);
                FVE_LOG("profiler: report written (%llu samples)", (unsigned long long)c.samples);
            } else {
                WriteGpu(nullptr);   // discard the partial frame costs
            }
            c = Counts{};
            serial = g_modeSerial;
            c.w = g_modeW, c.h = g_modeH, c.interval = g_modeInterval;
            start = now;
            startFrames = g_frames;
        }
    }
    FVE_LOG("profiler: stopped (main thread gone)");
    return 0;
}

void Start() {
    HMODULE exe = GetModuleHandleW(nullptr);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(exe);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<uint8_t*>(exe) + dos->e_lfanew);
    g_exeLo = reinterpret_cast<uintptr_t>(exe);
    g_exeHi = g_exeLo + nt->OptionalHeader.SizeOfImage;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            const uintptr_t lo = g_exeLo + sec[i].VirtualAddress;
            if (!g_textLo || lo < g_textLo) g_textLo = lo;
            g_textHi = std::max<uintptr_t>(g_textHi, lo + sec[i].Misc.VirtualSize);
        }
    NT_TIB* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
    g_stackBase = reinterpret_cast<uintptr_t>(tib->StackBase);
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_target,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
        FVE_LOG("profiler: could not open the main thread (%lu)", GetLastError());
        return;
    }
    g_path = GameDir() + L"\\FableVulkanEnhanced.profile.log";
    if (FILE* f = _wfopen(g_path.c_str(), L"w")) {
        fprintf(f, "Albion Reforged - main thread profile. Fable.exe code 0x%08X-0x%08X. Report every %lus.\n",
                (unsigned)g_textLo, (unsigned)g_textHi, kReportMs / 1000);
        fclose(f);
    }
    RefreshModules();
    HANDLE t = CreateThread(nullptr, 0, SamplerThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    FVE_LOG("profiler: sampling thread %lu, reports to FableVulkanEnhanced.profile.log every %lus",
            GetCurrentThreadId(), kReportMs / 1000);
}

}  // namespace

void ProfilerGpuBeforePresent(IDirect3DDevice9* dev) {
    if (!g_enabled || g_gpu.failed || g_gpu.dev != dev || g_gpu.cur < 0) return;
    g_gpu.ts[g_gpu.cur][1]->Issue(D3DISSUE_END);
    g_gpu.pending[g_gpu.cur] = true;
}

void ProfilerGpuAfterPresent(IDirect3DDevice9* dev) {
    if (!g_enabled || g_gpu.failed) return;
    if (g_gpu.dev != dev) {
        g_gpu.Release();
        g_gpu.dev = dev;
        bool ok = SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_gpu.freq));
        for (auto& p : g_gpu.ts)
            for (auto*& q : p) ok = ok && SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q));
        if (!ok) {
            g_gpu.Release();
            g_gpu.failed = true;
            FVE_LOG("profiler: GPU timestamp queries unsupported");
            return;
        }
        g_gpu.freq->Issue(D3DISSUE_END);
    }
    PollGpu();
    g_gpu.cur = (g_gpu.cur + 1) & 7;
    if (g_gpu.pending[g_gpu.cur]) {   // still not finished 8 frames later: drop it
        g_gpu.pending[g_gpu.cur] = false;
        EnterCriticalSection(&g_cs);
        ++g_costs.gpuLost;
        LeaveCriticalSection(&g_cs);
    }
    g_gpu.ts[g_gpu.cur][0]->Issue(D3DISSUE_END);
}

void ProfilerDeviceGone() { g_gpu.Release(); }

void ProfilerSetMode(unsigned w, unsigned h, unsigned interval) {
    g_modeW = (LONG)w;
    g_modeH = (LONG)h;
    g_modeInterval = (LONG)interval;
    InterlockedIncrement(&g_modeSerial);
}

void ProfilerPresentCosts(double paceMs, double presentMs) {
    if (!g_enabled) return;
    EnterCriticalSection(&g_cs);
    g_costs.paceSum += paceMs;
    g_costs.paceMax = std::max(g_costs.paceMax, paceMs);
    g_lastPresMs = (float)presentMs;
    g_lastPaceMs = (float)paceMs;
    g_costs.presSum += presentMs;
    g_costs.presMax = std::max(g_costs.presMax, presentMs);
    ++g_costs.presN;
    LeaveCriticalSection(&g_cs);
}

void ProfilerFrame() {
    static int state = 0;   // 0 unchecked, 1 running, 2 off
    if (state == 0) {
        state = GetPrivateProfileIntW(L"Diagnostics", L"Profiler", 0,
                                      ConfigPath().c_str()) ? 1 : 2;
        if (state == 1) {
            InitializeCriticalSection(&g_cs);
            g_enabled = true;
            Start();
        }
    }
    if (state != 1) return;
    InterlockedIncrement(&g_frames);
    // Spike detection on the frame-to-frame interval.
    static LARGE_INTEGER freq{}, prev{};
    static double avgMs = 0;
    static int warm = 0;
    static LONG serial = -1;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (serial != g_modeSerial) {   // new mode: let the average settle first
        serial = g_modeSerial;
        warm = 0;
        avgMs = 0;
    }
    if (prev.QuadPart) {
        const double ms = (now.QuadPart - prev.QuadPart) * 1000.0 / freq.QuadPart;
        if (warm >= 120 && ms > std::max(avgMs * 2.5, avgMs + 4.0) && ms < 2000.0) {
            EnterCriticalSection(&g_cs);
            if (g_spikeQueue.size() < 64)
                g_spikeQueue.push_back({prev.QuadPart, now.QuadPart, (float)ms, g_lastPresMs, g_lastPaceMs});
            LeaveCriticalSection(&g_cs);
        } else {
            avgMs = warm ? avgMs + (ms - avgMs) * 0.02 : ms;   // spikes do not raise the baseline
        }
        ++warm;
    }
    prev = now;
}

}  // namespace fve

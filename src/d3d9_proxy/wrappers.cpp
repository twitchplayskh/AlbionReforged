#include "camera/fov.h"
#include "menu/xbox_ui.h"
#include "settings/settings.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include "d3d9_proxy/wrappers.h"
#include "timing/profiler.h"
#include "d3d9_proxy/census.h"
#include "common/paths.h"
#include "common/log.h"
#include "engine/engine.h"
#include "renderer/backend.h"
#include "renderer/display_modes.h"
#include "renderer/fullscreen.h"
#include "timing/frame_timing.h"
#include "renderer/ui_scale.h"

namespace fve {
namespace {
FveDevice9* g_current = nullptr;
}

// ---------------------------------------------------------------- IDirect3D9 -----------------
HRESULT FveDirect3D9::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDirect3D9) {
        AddRef();
        *ppv = static_cast<IDirect3D9*>(this);
        return S_OK;
    }
    return m_real->QueryInterface(riid, ppv);
}

ULONG FveDirect3D9::AddRef() { return m_real->AddRef(); }

ULONG FveDirect3D9::Release() {
    ULONG n = m_real->Release();
    if (n == 0) delete this;
    return n;
}

UINT FveDirect3D9::GetAdapterModeCount(UINT adapter, D3DFORMAT fmt) {
    return (UINT)ModesFor(m_real, adapter, fmt).size();
}

HRESULT FveDirect3D9::EnumAdapterModes(UINT adapter, D3DFORMAT fmt, UINT mode, D3DDISPLAYMODE* out) {
    const auto& l = ModesFor(m_real, adapter, fmt);
    if (!out || mode >= l.size()) return D3DERR_INVALIDCALL;
    *out = l[mode];
    return D3D_OK;
}

// True if exclusive fullscreen can actually switch the display to this size.
static bool IsRealDisplayMode(IDirect3D9* real, UINT adapter, const D3DPRESENT_PARAMETERS& pp) {
    const D3DFORMAT fmt = pp.BackBufferFormat == D3DFMT_UNKNOWN ? D3DFMT_X8R8G8B8 : pp.BackBufferFormat;
    const UINT n = real->GetAdapterModeCount(adapter, fmt);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m{};
        if (SUCCEEDED(real->EnumAdapterModes(adapter, fmt, i, &m)) && m.Width == pp.BackBufferWidth &&
            m.Height == pp.BackBufferHeight)
            return true;
    }
    return false;
}

HRESULT FveDirect3D9::CreateDevice(UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                   D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    if (!out || !pp) return D3DERR_INVALIDCALL;
    const D3DPRESENT_PARAMETERS original = *pp;
    FVE_LOG("d3d9: CreateDevice adapter=%u %ux%u fmt=%d windowed=%d refresh=%u interval=%08X flags=%08lX",
            adapter, pp->BackBufferWidth, pp->BackBufferHeight, pp->BackBufferFormat, pp->Windowed,
            pp->FullScreen_RefreshRateInHz, pp->PresentationInterval, flags);
    ProfilerSetMode(pp->BackBufferWidth, pp->BackBufferHeight, pp->PresentationInterval);

    D3DPRESENT_PARAMETERS adjusted = original;
    const bool forceBorderless = !original.Windowed && !IsRealDisplayMode(m_real, adapter, original);
    if (forceBorderless)
        FVE_LOG("d3d9: %ux%u is not a display mode of this monitor - using borderless presentation for it",
                original.BackBufferWidth, original.BackBufferHeight);
    PrepareModernFullscreen(&adjusted, focus, forceBorderless);
    // Single-threaded device: Fable sets D3DCREATE_MULTITHREADED, which makes the runtime take a
    // lock on every call. Off by default; turn on only once the census shows every call and lock
    // on one thread.
    if ((flags & D3DCREATE_MULTITHREADED) &&
        GetPrivateProfileIntW(L"Performance", L"SingleThreadedDevice", 0, ConfigPath().c_str())) {
        flags &= ~(DWORD)D3DCREATE_MULTITHREADED;
        FVE_LOG("d3d9: SingleThreadedDevice=1 - creating the device without D3DCREATE_MULTITHREADED");
    }
    HRESULT hr = m_real->CreateDevice(adapter, type, focus, flags, &adjusted, out);
    if (FAILED(hr) && adjusted.Windowed != original.Windowed) {
        FVE_LOG("d3d9: borderless CreateDevice failed (%08lX), retrying with the original parameters", hr);
        adjusted = original;
        hr = m_real->CreateDevice(adapter, type, focus, flags, &adjusted, out);
    }
    if (FAILED(hr)) {
        FVE_LOG("d3d9: CreateDevice FAILED %08lX", hr);
        return hr;
    }
    // Report back what the game asked for, so its own bookkeeping stays consistent.
    D3DPRESENT_PARAMETERS reported = adjusted;
    reported.Windowed = original.Windowed;
    reported.FullScreen_RefreshRateInHz = original.FullScreen_RefreshRateInHz;
    *pp = reported;

    D3DDISPLAYMODE dm{};
    if (SUCCEEDED(m_real->GetAdapterDisplayMode(adapter, &dm)) && dm.RefreshRate)
        FrameTiming::Get().SetDisplayRefreshHz((int)dm.RefreshRate);

    UiScaleSetBackBuffer((int)adjusted.BackBufferWidth, (int)adjusted.BackBufferHeight);
    VerifyVulkanDevice(*out);
    CensusDeviceCreated();
    auto* wrapped = new FveDevice9(*out, this, focus);
    wrapped->ScheduleWindowUpdate(adjusted);
    *out = wrapped;
    FVE_LOG("d3d9: device created (%s)", EnsureBackend().backend == Backend::Dxvk    ? "DXVK/Vulkan"
                                                        : "system D3D9");
    Engine::Get().OnDeviceCreated();
    return hr;
}

// ---------------------------------------------------------------- IDirect3DDevice9 -----------
FveDevice9::FveDevice9(IDirect3DDevice9* real, FveDirect3D9* parent, HWND focus)
    : FveDevice9Base(real), m_parent(parent), m_focus(focus) {
    g_current = this;
}

FveDevice9* FveDevice9::Current() { return g_current; }

HRESULT FveDevice9::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) {
        AddRef();
        *ppv = static_cast<IDirect3DDevice9*>(this);
        return S_OK;
    }
    return m_real->QueryInterface(riid, ppv);
}

ULONG FveDevice9::AddRef() { return m_real->AddRef(); }

ULONG FveDevice9::Release() {
    ULONG n = m_real->Release();
    if (n == 0) {
        FrameTiming::Get().OnDeviceRelease();
        ProfilerDeviceGone();
        if (g_current == this) g_current = nullptr;
        FVE_LOG("d3d9: device released");
        delete this;
    }
    return n;
}

HRESULT FveDevice9::TestCooperativeLevel() { return m_real->TestCooperativeLevel(); }

HRESULT FveDevice9::GetDirect3D(IDirect3D9** pp) {
    if (!pp) return D3DERR_INVALIDCALL;
    m_parent->AddRef();
    *pp = m_parent;
    return D3D_OK;
}

HRESULT FveDevice9::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pp, IDirect3DSwapChain9** sc) {
    return m_real->CreateAdditionalSwapChain(pp, sc);
}

HRESULT FveDevice9::GetSwapChain(UINT i, IDirect3DSwapChain9** sc) {
    static bool once = false;
    if (!once) { once = true; FVE_LOG("d3d9: note: game requested swap chain %u directly", i); }
    return m_real->GetSwapChain(i, sc);
}

HRESULT FveDevice9::Reset(D3DPRESENT_PARAMETERS* pp) {
    if (!pp) return D3DERR_INVALIDCALL;
    FVE_LOG("d3d9: Reset %ux%u windowed=%d interval=%08X", pp->BackBufferWidth, pp->BackBufferHeight, pp->Windowed,
            pp->PresentationInterval);
    FrameTiming::Get().OnDeviceLost();
    ProfilerDeviceGone();
    ProfilerSetMode(pp->BackBufferWidth, pp->BackBufferHeight, pp->PresentationInterval);
    m_bbAspect = 0;
    const D3DPRESENT_PARAMETERS original = *pp;
    D3DPRESENT_PARAMETERS adjusted = original;
    IDirect3D9* d3d = nullptr;
    bool forceBorderless = false;
    if (!original.Windowed && SUCCEEDED(m_real->GetDirect3D(&d3d)) && d3d) {
        D3DDEVICE_CREATION_PARAMETERS cp{};
        m_real->GetCreationParameters(&cp);
        forceBorderless = !IsRealDisplayMode(d3d, cp.AdapterOrdinal, original);
        d3d->Release();
    }
    PrepareModernFullscreen(&adjusted, m_focus, forceBorderless);
    FVE_CENSUS(16);
    CensusReset();
    HRESULT hr = m_real->Reset(&adjusted);
    if (FAILED(hr) && adjusted.Windowed != original.Windowed) {
        adjusted = original;
        hr = m_real->Reset(&adjusted);
    }
    if (SUCCEEDED(hr)) {
        UiScaleSetBackBuffer((int)adjusted.BackBufferWidth, (int)adjusted.BackBufferHeight);
        ScheduleWindowUpdate(adjusted);
        D3DPRESENT_PARAMETERS reported = adjusted;
        reported.Windowed = original.Windowed;
        reported.FullScreen_RefreshRateInHz = original.FullScreen_RefreshRateInHz;
        *pp = reported;
    } else {
        FVE_LOG("d3d9: Reset FAILED %08lX", hr);
    }
    return hr;
}

// UI Scale: a few 2D paths (movies, loading screens) set a full-screen viewport from the
// interface size. A viewport at the origin that is exactly the interface size of the current
// render target is that full-screen viewport, so it is widened to the real target.
// Diagnostic: the perspective projections the game uses (x/y scale ratio = the image aspect
// the projection assumes), logged when they change. Runs only for the first ~10000 frames or
// until its log budget is spent: it scans every constant upload, which costs real time at
// several hundred frames per second.
static bool g_projDiag = true;
static void NoteProjection(const char* how, float sx, float sy) {
    if (!(sx > 1e-4f && sy > 1e-4f)) return;
    static float last[16][2];
    static int n = 0, lines = 0;
    const float r = sy / sx;
    for (int i = 0; i < n; ++i)
        if (fabsf(sx - last[i][0]) < 0.002f && fabsf(sy - last[i][1]) < 0.002f) return;
    if (n < 16) { last[n][0] = sx; last[n][1] = sy; ++n; }
    if (lines++ < 40) FVE_LOG("projection: %s xscale %.4f yscale %.4f -> aspect %.4f", how, sx, sy, r);
    if (lines >= 40 || n >= 16) g_projDiag = false;
}

HRESULT FveDevice9::SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* m) {
    FVE_CENSUS(44);
    if (!g_projDiag) return m_real->SetTransform(state, m);
    if (m && state == D3DTS_PROJECTION && m->_34 != 0.0f && m->_44 == 0.0f) NoteProjection("fixed", m->_11, m->_22);
    if (m && state == D3DTS_VIEW) {
        // Scale hidden in the view matrix: lengths of its x and y output columns.
        const float lx = sqrtf(m->_11 * m->_11 + m->_21 * m->_21 + m->_31 * m->_31);
        const float ly = sqrtf(m->_12 * m->_12 + m->_22 * m->_22 + m->_32 * m->_32);
        if (lx < 0.999f || lx > 1.001f || ly < 0.999f || ly > 1.001f) NoteProjection("view", lx, ly);
    }
    return m_real->SetTransform(state, m);
}

HRESULT FveDevice9::SetRenderState(D3DRENDERSTATETYPE state, DWORD value) {
    FVE_CENSUS(57);
    if (g_census) CensusRenderState(state, value);
    if (state == D3DRS_SCISSORTESTENABLE) m_scissorOn = value != 0;
    return m_real->SetRenderState(state, value);
}

HRESULT FveDevice9::SetScissorRect(const RECT* rect) {
    FVE_CENSUS(75);
    if (rect) m_scissor = *rect;
    return m_real->SetScissorRect(rect);
}

HRESULT FveDevice9::SetRenderTarget(DWORD index, IDirect3DSurface9* rt) {
    FVE_CENSUS(37);
    if (index == 0) {
        m_rtIsBackBuffer = false;
        IDirect3DSurface9* bb = nullptr;
        if (rt && SUCCEEDED(m_real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            m_rtIsBackBuffer = bb == rt;
            bb->Release();
        }
    }
    return m_real->SetRenderTarget(index, rt);
}

// While a console screen is shown, draws to the back buffer are clipped to its 4:3 frame
// (intersected with any scissor rectangle the game set itself), then the game's state is put back.
bool FveDevice9::BeginClip() {
    float l, r;
    if (!m_rtIsBackBuffer || !XboxUiClip(&l, &r)) return false;
    IDirect3DSurface9* bb = nullptr;
    D3DSURFACE_DESC d{};
    if (FAILED(m_real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    bb->GetDesc(&d);
    bb->Release();
    RECT c{(LONG)(l * d.Width + 0.5f), 0, (LONG)(r * d.Width + 0.5f), (LONG)d.Height};
    if (m_scissorOn) {
        c.left = c.left > m_scissor.left ? c.left : m_scissor.left;
        c.top = c.top > m_scissor.top ? c.top : m_scissor.top;
        c.right = c.right < m_scissor.right ? c.right : m_scissor.right;
        c.bottom = c.bottom < m_scissor.bottom ? c.bottom : m_scissor.bottom;
        if (c.right < c.left) c.right = c.left;
        if (c.bottom < c.top) c.bottom = c.top;
    }
    m_real->SetScissorRect(&c);
    if (!m_scissorOn) m_real->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    return true;
}

void FveDevice9::EndClip() {
    m_real->SetScissorRect(&m_scissor);
    if (!m_scissorOn) m_real->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
}

HRESULT FveDevice9::DrawPrimitive(D3DPRIMITIVETYPE t, UINT start, UINT count) {
    if (g_census) { CensusCall(81); CensusDraw(count, false); }
    const bool c = BeginClip();
    const HRESULT hr = m_real->DrawPrimitive(t, start, count);
    if (c) EndClip();
    return hr;
}

HRESULT FveDevice9::DrawPrimitiveUP(D3DPRIMITIVETYPE t, UINT count, const void* data, UINT stride) {
    if (g_census) { CensusCall(83); CensusDraw(count, true); }
    const bool c = BeginClip();
    const HRESULT hr = m_real->DrawPrimitiveUP(t, count, data, stride);
    if (c) EndClip();
    return hr;
}

HRESULT FveDevice9::DrawIndexedPrimitive(D3DPRIMITIVETYPE t, INT base, UINT minIdx, UINT n, UINT start, UINT count) {
    if (g_census) { CensusCall(82); CensusDraw(count, false); }
    const bool c = BeginClip();
    const HRESULT hr = m_real->DrawIndexedPrimitive(t, base, minIdx, n, start, count);
    if (c) EndClip();
    return hr;
}

HRESULT FveDevice9::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE t, UINT minIdx, UINT n, UINT count, const void* idx,
                                           D3DFORMAT fmt, const void* data, UINT stride) {
    if (g_census) { CensusCall(84); CensusDraw(count, true); }
    const bool c = BeginClip();
    const HRESULT hr = m_real->DrawIndexedPrimitiveUP(t, minIdx, n, count, idx, fmt, data, stride);
    if (c) EndClip();
    return hr;
}

HRESULT FveDevice9::SetVertexShaderConstantF(UINT reg, const float* d, UINT count) {
    FVE_CENSUS(94);
    // A perspective projection (or view-projection) shows up with its rows as constants; look for
    // rows where only x (row 0) and only y (row 1) are set, as in a pure projection matrix.
    if (d && g_projDiag) {
        for (UINT i = 0; i + 4 <= count; ++i) {
            const float* r0 = d + i * 4;
            const float* r1 = r0 + 4;
            const float* r3 = r0 + 12;
            if (r0[0] > 0.1f && r0[1] == 0 && r0[3] == 0 && r1[0] == 0 && r1[1] > 0.1f && r1[3] == 0 &&
                r3[0] == 0 && r3[1] == 0 && (r3[2] == 1.0f || r3[2] == -1.0f)) {
                char how[32];
                snprintf(how, sizeof(how), "vs c%u", reg + i);
                NoteProjection(how, r0[0], r1[1]);
            }
        }
    }
    return m_real->SetVertexShaderConstantF(reg, d, count);
}

HRESULT FveDevice9::SetViewport(const D3DVIEWPORT9* vp) {
    FVE_CENSUS(47);
    if (vp && vp->Height) m_vpAspect = (float)vp->Width / (float)vp->Height;
    if (vp && vp->X == 0 && vp->Y == 0) {
        IDirect3DSurface9* rt = nullptr;
        if (SUCCEEDED(m_real->GetRenderTarget(0, &rt)) && rt) {
            D3DSURFACE_DESC d{};
            rt->GetDesc(&d);
            rt->Release();
            int vw, vh;
            // The game converts inclusive rectangles, so a full interface-sized viewport arrives
            // as (vw + 1) x (vh + 1).
            if (UiScaleVirtualSize((int)d.Width, (int)d.Height, vw, vh) &&
                ((int)vp->Width == vw || (int)vp->Width == vw + 1) &&
                ((int)vp->Height == vh || (int)vp->Height == vh + 1)) {
                D3DVIEWPORT9 full = *vp;
                full.Width = d.Width;
                full.Height = d.Height;
                static int logged = 0;
                if (logged++ < 3) FVE_LOG("ui-scale: widened a %ux%u full-screen viewport to %ux%u", vp->Width, vp->Height, d.Width, d.Height);
                return m_real->SetViewport(&full);
            }
        }
    }
    if (vp && UiScaleFactor() > 1.0f) {
        static struct { int n = 0; DWORD k[32][4]; } seen;
        bool fresh = seen.n < 32;
        for (int i = 0; i < seen.n && fresh; ++i)
            fresh = !(seen.k[i][0] == vp->X && seen.k[i][1] == vp->Y && seen.k[i][2] == vp->Width && seen.k[i][3] == vp->Height);
        if (fresh) {
            seen.k[seen.n][0] = vp->X; seen.k[seen.n][1] = vp->Y; seen.k[seen.n][2] = vp->Width; seen.k[seen.n][3] = vp->Height;
            ++seen.n;
            FVE_LOG("ui-scale: D3D viewport %lu,%lu %lux%lu", vp->X, vp->Y, vp->Width, vp->Height);
        }
    }
    return m_real->SetViewport(vp);
}

HRESULT FveDevice9::Present(const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    FVE_CENSUS(17);
    CensusFrame();
    if (m_windowPending) {
        // Re-style the window only once the game owns a working device: its window
        // procedure reacts to WM_SIZE, which must not happen inside CreateDevice/Reset.
        m_windowPending = false;
        ApplyWindowForMode(m_windowParams, m_focus);
    }
    // Borderless: keep the game's aspect ratio (pillar/letterbox) instead of stretching the
    // back buffer over the whole monitor, matching how a display scales exclusive fullscreen.
    RECT fit;
    if (!dst && !src && GetFullscreenState().borderlessActive && AspectFitRect(m_windowParams, m_focus, &fit))
        dst = &fit;
    // Presenting into a smaller rectangle leaves the rest of each swap-chain image untouched,
    // so after a switch to a narrower shape (e.g. 16:9 -> 4:3) the bars kept showing old
    // frames. On every change of the target rectangle, black frames are presented over the
    // whole window first (one per swap-chain image), and this frame is dropped.
    static RECT lastFit{-1, -1, -1, -1};
    const RECT cur = dst ? *dst : RECT{0, 0, 0, 0};
    if (!src && memcmp(&cur, &lastFit, sizeof(RECT)) != 0) {
        const bool first = lastFit.left == -1 && lastFit.right == -1;
        lastFit = cur;
        IDirect3DSurface9* bb = nullptr;
        if (!first && dst && SUCCEEDED(m_real->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
            bool ok = true;
            for (int i = 0; i < 4 && ok; ++i) {
                ok = SUCCEEDED(m_real->ColorFill(bb, nullptr, D3DCOLOR_XRGB(0, 0, 0))) &&
                     SUCCEEDED(m_real->Present(nullptr, nullptr, wnd, nullptr));
            }
            bb->Release();
            FVE_LOG("fullscreen: cleared the bars after an aspect change (%s)", ok ? "ok" : "failed");
            if (ok) {
                Engine::Get().OnFramePresented();
                return D3D_OK;
            }
        }
    }
    {
        static unsigned presents = 0;
        if (g_projDiag && ++presents > 10000) g_projDiag = false;
    }
    auto& ft = FrameTiming::Get();
    LARGE_INTEGER t0, t1, t2;
    static LARGE_INTEGER qf = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    QueryPerformanceCounter(&t0);
    ft.BeforePresent(m_real);
    ProfilerGpuBeforePresent(m_real);
    QueryPerformanceCounter(&t1);
    HRESULT hr = m_real->Present(src, dst, wnd, dirty);
    QueryPerformanceCounter(&t2);
    ProfilerPresentCosts((t1.QuadPart - t0.QuadPart) * 1000.0 / qf.QuadPart,
                         (t2.QuadPart - t1.QuadPart) * 1000.0 / qf.QuadPart);
    ProfilerGpuAfterPresent(m_real);
    {
        static int logged = 0;
        if ((FAILED(hr) || false) && logged < 20) {
            ++logged;
            FVE_LOG("d3d9: Present -> %08lX (dst %s, window %p)", (unsigned long)hr, dst ? "rect" : "whole", (void*)wnd);
        }
    }
    ft.AfterPresent(m_real);
    Engine::Get().OnFramePresented();
    return hr;
}


// ---- census overrides (state-change repeats, lock timing); plain forwarding when off ----
HRESULT FveDevice9::SetTexture(DWORD stage, IDirect3DBaseTexture9* tex) {
    if (g_census) { CensusCall(65); CensusValue(CensusState::Texture, stage >= D3DDMAPSAMPLER ? 16 + (stage - D3DDMAPSAMPLER) : stage, (uintptr_t)tex); }
    return m_real->SetTexture(stage, tex);
}
HRESULT FveDevice9::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) {
    if (g_census) { CensusCall(67); CensusValue(CensusState::TexStage, stage * 33 + (DWORD)type, value); }
    return m_real->SetTextureStageState(stage, type, value);
}
HRESULT FveDevice9::SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value) {
    if (g_census) {
        CensusCall(69);
        const DWORD s = sampler >= D3DDMAPSAMPLER ? 16 + (sampler - D3DDMAPSAMPLER) : sampler;
        CensusValue(CensusState::Sampler, s * 14 + (DWORD)type, value);
    }
    return m_real->SetSamplerState(sampler, type, value);
}
HRESULT FveDevice9::SetStreamSource(UINT n, IDirect3DVertexBuffer9* vb, UINT offset, UINT stride) {
    if (g_census) {
        CensusCall(100);
        CensusValue(CensusState::Stream, n * 3, (uintptr_t)vb);
        CensusValue(CensusState::Stream, n * 3 + 1, offset);
        CensusValue(CensusState::Stream, n * 3 + 2, stride);
    }
    return m_real->SetStreamSource(n, vb, offset, stride);
}
HRESULT FveDevice9::SetIndices(IDirect3DIndexBuffer9* ib) {
    if (g_census) { CensusCall(104); CensusValue(CensusState::Indices, 0, (uintptr_t)ib); }
    return m_real->SetIndices(ib);
}
HRESULT FveDevice9::SetVertexShader(IDirect3DVertexShader9* vs) {
    if (g_census) { CensusCall(92); CensusValue(CensusState::VShader, 0, (uintptr_t)vs); }
    return m_real->SetVertexShader(vs);
}
HRESULT FveDevice9::SetPixelShader(IDirect3DPixelShader9* ps) {
    if (g_census) { CensusCall(107); CensusValue(CensusState::PShader, 0, (uintptr_t)ps); }
    return m_real->SetPixelShader(ps);
}
HRESULT FveDevice9::SetVertexDeclaration(IDirect3DVertexDeclaration9* decl) {
    if (g_census) { CensusCall(87); CensusValue(CensusState::Decl, 0, (uintptr_t)decl); }
    return m_real->SetVertexDeclaration(decl);
}
HRESULT FveDevice9::SetFVF(DWORD fvf) {
    if (g_census) { CensusCall(89); CensusValue(CensusState::Fvf, 0, fvf); }
    return m_real->SetFVF(fvf);
}
HRESULT FveDevice9::CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                  IDirect3DTexture9** tex, HANDLE* shared) {
    FVE_CENSUS(23);
    const HRESULT hr = m_real->CreateTexture(w, h, levels, usage, fmt, pool, tex, shared);
    if (g_census && SUCCEEDED(hr) && tex) CensusWatchTexture(*tex);
    return hr;
}
HRESULT FveDevice9::CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9** vb,
                                       HANDLE* shared) {
    FVE_CENSUS(26);
    const HRESULT hr = m_real->CreateVertexBuffer(len, usage, fvf, pool, vb, shared);
    if (g_census && SUCCEEDED(hr) && vb) CensusWatchVertexBuffer(*vb);
    return hr;
}
HRESULT FveDevice9::CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DIndexBuffer9** ib,
                                      HANDLE* shared) {
    FVE_CENSUS(27);
    const HRESULT hr = m_real->CreateIndexBuffer(len, usage, fmt, pool, ib, shared);
    if (g_census && SUCCEEDED(hr) && ib) CensusWatchIndexBuffer(*ib);
    return hr;
}

}  // namespace fve

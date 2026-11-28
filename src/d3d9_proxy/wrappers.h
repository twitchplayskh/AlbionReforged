#pragma once
#include "d3d9_proxy/generated/fvedirect3d9_base.h"
#include "d3d9_proxy/generated/fvedevice9_base.h"

namespace fve {

class FveDevice9;

class FveDirect3D9 final : public FveDirect3D9Base {
public:
    explicit FveDirect3D9(IDirect3D9* real) : FveDirect3D9Base(real) {}
    STDMETHOD(QueryInterface)(REFIID riid, void** ppvObject) override;
    STDMETHOD_(ULONG, AddRef)() override;
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD_(UINT, GetAdapterModeCount)(UINT Adapter, D3DFORMAT Format) override;
    STDMETHOD(EnumAdapterModes)(UINT Adapter, D3DFORMAT Format, UINT Mode, D3DDISPLAYMODE* pMode) override;
    STDMETHOD(CreateDevice)(UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags,
                            D3DPRESENT_PARAMETERS* pPresentationParameters,
                            IDirect3DDevice9** ppReturnedDeviceInterface) override;
};

class FveDevice9 final : public FveDevice9Base {
public:
    FveDevice9(IDirect3DDevice9* real, FveDirect3D9* parent, HWND focus);
    STDMETHOD(QueryInterface)(REFIID riid, void** ppvObject) override;
    STDMETHOD_(ULONG, AddRef)() override;
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD(TestCooperativeLevel)() override;
    STDMETHOD(GetDirect3D)(IDirect3D9** ppD3D9) override;
    STDMETHOD(CreateAdditionalSwapChain)(D3DPRESENT_PARAMETERS* pp, IDirect3DSwapChain9** sc) override;
    STDMETHOD(GetSwapChain)(UINT iSwapChain, IDirect3DSwapChain9** sc) override;
    STDMETHOD(Reset)(D3DPRESENT_PARAMETERS* pp) override;
    STDMETHOD(Present)(const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) override;
    STDMETHOD(SetViewport)(const D3DVIEWPORT9* vp) override;
    STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* m) override;
    STDMETHOD(SetVertexShaderConstantF)(UINT reg, const float* data, UINT count) override;
    // Console screens: clip everything drawn to the screen to their 4:3 frame.
    STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE state, DWORD value) override;
    STDMETHOD(SetScissorRect)(const RECT* rect) override;
    STDMETHOD(SetRenderTarget)(DWORD index, IDirect3DSurface9* rt) override;
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE t, UINT start, UINT count) override;
    STDMETHOD(DrawPrimitiveUP)(D3DPRIMITIVETYPE t, UINT count, const void* data, UINT stride) override;
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE t, INT base, UINT minIdx, UINT n, UINT start, UINT count) override;
    STDMETHOD(DrawIndexedPrimitiveUP)(D3DPRIMITIVETYPE t, UINT minIdx, UINT n, UINT count, const void* idx,
                                      D3DFORMAT fmt, const void* data, UINT stride) override;

    // Census (measurement build, [Diagnostics] Census=1): state changes and lockable resources.
    STDMETHOD(SetTexture)(DWORD stage, IDirect3DBaseTexture9* tex) override;
    STDMETHOD(SetTextureStageState)(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) override;
    STDMETHOD(SetSamplerState)(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value) override;
    STDMETHOD(SetStreamSource)(UINT n, IDirect3DVertexBuffer9* vb, UINT offset, UINT stride) override;
    STDMETHOD(SetIndices)(IDirect3DIndexBuffer9* ib) override;
    STDMETHOD(SetVertexShader)(IDirect3DVertexShader9* vs) override;
    STDMETHOD(SetPixelShader)(IDirect3DPixelShader9* ps) override;
    STDMETHOD(SetVertexDeclaration)(IDirect3DVertexDeclaration9* decl) override;
    STDMETHOD(SetFVF)(DWORD fvf) override;
    STDMETHOD(CreateTexture)(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                             IDirect3DTexture9** tex, HANDLE* shared) override;
    STDMETHOD(CreateVertexBuffer)(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9** vb,
                                  HANDLE* shared) override;
    STDMETHOD(CreateIndexBuffer)(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DIndexBuffer9** ib,
                                 HANDLE* shared) override;

    static FveDevice9* Current();
    void ScheduleWindowUpdate(const D3DPRESENT_PARAMETERS& pp) { m_windowParams = pp; m_windowPending = true; }

private:
    FveDirect3D9* m_parent;
    HWND m_focus;
    D3DPRESENT_PARAMETERS m_windowParams{};
    bool m_windowPending = false;
    float m_bbAspect = 0;     // back buffer width / height, 0 = unknown
    float m_vpAspect = 0;     // current viewport width / height
    // Game's scissor state (shadowed so the console clip can intersect and restore it).
    BOOL m_scissorOn = FALSE;
    RECT m_scissor{};
    bool m_rtIsBackBuffer = true;
    bool BeginClip();
    void EndClip();
};

}  // namespace fve

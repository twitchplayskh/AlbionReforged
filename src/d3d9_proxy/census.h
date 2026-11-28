// Direct3D 9 call census: a measurement build that answers, from the game's real behaviour,
// whether three optimisations are safe and worth doing.
//
//  - Thread ownership (single-threaded device fast path): which threads call the device and
//    lock its resources. If only the device's creating thread ever does, D3DCREATE_MULTITHREADED
//    can be dropped and DXVK skips a lock on every call.
//  - Zero-work draws: draws with no primitives, or with colour, depth and stencil writes all off.
//  - Lock stalls: buffer and texture locks by flags (DISCARD / NOOVERWRITE / READONLY / none),
//    how long each took, and which ones blocked.
//  Also: calls, draws and state changes per frame, and how many state changes repeat the value
//  already set.
//
// Enabled with [Diagnostics] Census=1; one summary line in FableVulkanEnhanced.log every 10 s.
// Off, its cost is one predictable branch per device call.
#pragma once
#include <d3d9.h>
#include <cstdint>

namespace fve {

extern bool g_census;
void InitCensus();                         // reads the ini switch (call once, early)
void CensusDeviceCreated();                // on the creating thread
void CensusFrame();                        // once per Present, on the presenting thread
void CensusCall(int method);               // every device call (method = vtable index)

enum class CensusState { Render, TexStage, Sampler, Texture, Stream, Indices, VShader, PShader, Decl, Fvf, Count };
// Records a state change; counts it as a repeat when slot already holds value.
void CensusValue(CensusState kind, unsigned slot, uintptr_t value);
void CensusRenderState(D3DRENDERSTATETYPE s, DWORD v);   // shadow for zero-work detection
void CensusDraw(UINT prims, bool fromUserMemory);
void CensusReset();                                      // device Reset: states back to defaults

// Resources returned by the device: their Lock/Unlock are timed (vtable hooks, census only).
void CensusWatchVertexBuffer(IDirect3DVertexBuffer9* vb);
void CensusWatchIndexBuffer(IDirect3DIndexBuffer9* ib);
void CensusWatchTexture(IDirect3DTexture9* tex);

}  // namespace fve

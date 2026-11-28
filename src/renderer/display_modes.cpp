#include "renderer/display_modes.h"
#include "common/log.h"
#include "settings/settings.h"

#include <algorithm>
#include <map>
#include <tuple>

namespace fve {
namespace {

struct Res { UINT w, h; };
// 4:3 and 16:9 ladders up to 4K height (2160 lines).
const Res kExtra[] = {
    // 4:3
    {640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 960}, {1400, 1050}, {1440, 1080},
    {1600, 1200}, {1920, 1440}, {2048, 1536}, {2560, 1920}, {2880, 2160},
    // 16:9
    {1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160},
};

struct Key {
    UINT adapter; D3DFORMAT fmt; bool synthetic;
    bool operator<(const Key& o) const { return std::tie(adapter, fmt, synthetic) < std::tie(o.adapter, o.fmt, o.synthetic); }
};
std::map<Key, std::vector<D3DDISPLAYMODE>> g_cache;

}  // namespace

const std::vector<D3DDISPLAYMODE>& ModesFor(IDirect3D9* real, UINT adapter, D3DFORMAT fmt) {
    const bool synth = Settings::Get().On(SettingId::ModernFullscreen);
    auto& list = g_cache[{adapter, fmt, synth}];
    if (!list.empty()) return list;

    const UINT n = real->GetAdapterModeCount(adapter, fmt);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m{};
        if (SUCCEEDED(real->EnumAdapterModes(adapter, fmt, i, &m))) list.push_back(m);
    }
    D3DDISPLAYMODE desk{};
    real->GetAdapterDisplayMode(adapter, &desk);
    // Formats the display really supports: the desktop's own (X8R8G8B8) and any the driver lists.
    // The driver can report no modes at all for a while (seen after changing the NVIDIA Vulkan
    // present method); the desktop format still gets the full list then.
    const bool usable = n > 0 || fmt == D3DFMT_X8R8G8B8 || fmt == desk.Format;
    if (synth && usable) {
        size_t added = 0;
        for (const Res& r : kExtra) {
            const bool have = std::any_of(list.begin(), list.end(),
                                          [&](const D3DDISPLAYMODE& m) { return m.Width == r.w && m.Height == r.h; });
            if (have) continue;
            list.push_back({r.w, r.h, desk.RefreshRate ? desk.RefreshRate : 60, fmt});
            ++added;
        }
        // Borderless runs every resolution at the desktop's refresh rate, but the driver lists
        // its old exclusive modes (e.g. 1152x864) only up to what the monitor accepted for them
        // (100 Hz). Offer the desktop rate for every resolution so the menu matches reality.
        if (desk.RefreshRate) {
            const size_t count = list.size();
            for (size_t i = 0; i < count; ++i) {
                const UINT w = list[i].Width, h = list[i].Height;
                const bool have = std::any_of(list.begin(), list.end(), [&](const D3DDISPLAYMODE& m) {
                    return m.Width == w && m.Height == h && m.RefreshRate == desk.RefreshRate;
                });
                if (!have) list.push_back({w, h, desk.RefreshRate, fmt});
            }
        }
        std::sort(list.begin(), list.end(), [](const D3DDISPLAYMODE& a, const D3DDISPLAYMODE& b) {
            return std::tie(a.Width, a.Height, a.RefreshRate) < std::tie(b.Width, b.Height, b.RefreshRate);
        });
        FVE_LOG("modes: adapter %u format %d: %u display modes + %u borderless resolutions (desktop %ux%u)", adapter,
                (int)fmt, n, (unsigned)added, desk.Width, desk.Height);
    }
    return list;
}

}  // namespace fve

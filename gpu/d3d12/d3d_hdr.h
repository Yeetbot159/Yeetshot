// (longshot) HDR10 out on this back end (d3d_hdr.cpp), as the window asks for it (d3d_present.cpp). docs/d3d12.md section 10
#pragma once
#include <functional>

#include "d3d_hdr_rules.h"
#include "d3d_internal.h"

namespace d3d {

/// A picture for the pass: a texture read in `format`, the part shown of it, and how it is brought into a state
struct HdrPicture {
    ID3D12Resource* res;
    DXGI_FORMAT format;
    uint32_t x, y, w, h;
    bool whole;   // (all of res is shown)
    std::function<void(D3D12_RESOURCE_STATES)> state;
};
/// (replay_mu, at each present) Whether a picture of w x h, of that format, goes out as HDR10 now: the row is on, the display shows it, and what the
/// pass takes is made. 0 x 0: no picture, only the display's state
bool hdr_present(IDXGISwapChain3* swap, bool uwp, bool proxy, uint32_t w, uint32_t h, DXGI_FORMAT format);
/// (replay_mu) The swapchain's colours, HDR10's or the usual sRGB, its buffers being of that format. false: HDR10's are refused, and
/// not asked for again until the row was Off
bool hdr_colours(IDXGISwapChain3* swap, bool on);
/// (replay_mu) The picture, with the mods' output effects over it, into an HDR10 buffer of the swapchain, at rest in PRESENT and left so. false: nothing is in it.
/// effects_drew (none for a made frame): called once those effects drew, with the picture they left (SDR, p.w x p.h, in PRESENT)
bool hdr_draw(const HdrPicture& p, ID3D12Resource* buffer, const std::function<void(ID3D12Resource*)>& effects_drew = {});
/// (any thread) The paper white in nits while the swapchain is HDR10, which the overlays' white is then; else 0
float hdr_white();
/// (any thread) Whether the HDR row has a display for it; the status's HDR part
bool hdr_offered();
void hdr_status(LsRendererStatus* out);

}  // namespace d3d

// (longshot) An image of an upscaler's own on this back end (d3d_temporal.cpp's chain, d3d_fsr3.cpp's passes): its state on the
// replay's list, its transitions and its views.
#pragma once

#include <vector>

#include "d3d_internal.h"
#include "d3d_recorder.h"

namespace d3d::pass_image {

/// Made at the size asked for, at rest in UNORDERED_ACCESS
struct Image {
    Ref<ID3D12Resource> res;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0, height = 0, levels = 1;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
};

/// A transition of an image, added to b (none when it is in that state)
inline void to(Image& im, D3D12_RESOURCE_STATES state, std::vector<D3D12_RESOURCE_BARRIER>& b) {
    if (im.state == state) return;
    D3D12_RESOURCE_BARRIER x{};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition.pResource = im.res.get();
    x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    x.Transition.StateBefore = im.state, x.Transition.StateAfter = state;
    b.push_back(x);
    im.state = state;
}
inline void flush_barriers(ID3D12GraphicsCommandList* l, std::vector<D3D12_RESOURCE_BARRIER>& b) {
    if (!b.empty()) l->ResourceBarrier((UINT)b.size(), b.data());
    b.clear();
}

inline void uav(const Image& im, D3D12_CPU_DESCRIPTOR_HANDLE at, uint32_t level = 0) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = im.format;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    d.Texture2D.MipSlice = level;
    view_uav(im.res.get(), nullptr, &d, at);
}
inline void srv(const Image& im, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = im.format;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = im.levels;
    view_srv(im.res.get(), &d, at);
}

}  // namespace d3d::pass_image

// (longshot) An image of an upscaler's own on this back end (d3d_temporal.cpp's chain, d3d_fsr3.cpp's passes): its state on the
// replay's list, its transitions and its views.
#pragma once

#include <algorithm>
#include <cstring>
#include <utility>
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
/// (level: that one alone; every level without it)
inline void srv(const Image& im, D3D12_CPU_DESCRIPTOR_HANDLE at, uint32_t level = ~0u) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = im.format;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MostDetailedMip = level == ~0u ? 0 : level;
    d.Texture2D.MipLevels = level == ~0u ? im.levels : 1;
    view_srv(im.res.get(), &d, at);
}

/// An image made, all zeros (stored: written by a pass; else only read, at rest where a copy fills it). false: not made (logged)
inline bool make(Image& im, DXGI_FORMAT format, uint32_t w, uint32_t h, const char* what, uint32_t levels = 1, bool stored = true) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = (UINT16)levels;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    if (stored) rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    im.state = stored ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, im.state, nullptr, IID_PPV_ARGS(im.res.put())), what)) {
        im.res.reset();
        return false;
    }
    im.format = format, im.width = w, im.height = h, im.levels = levels;
    return true;
}

inline uint32_t texel_bytes(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT: return 1;
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R8G8_UNORM: return 2;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    default: return 4;
    }
}
/// What an image takes, about: a third more with its levels, and no less than a resource's own size
inline uint64_t image_bytes(DXGI_FORMAT f, uint32_t w, uint32_t h, uint32_t levels = 1) {
    const uint64_t n = (uint64_t)w * h * texel_bytes(f);
    return std::max<uint64_t>(levels > 1 ? n * 4 / 3 : n, 65536);
}

inline void stores_seen(ID3D12GraphicsCommandList* l) {   // (what was stored before is seen after)
    D3D12_RESOURCE_BARRIER u{};
    u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    l->ResourceBarrier(1, &u);
}

/// A buffer of zeros of at least this many bytes in video memory, or null
inline ID3D12Resource* zeros(uint64_t bytes) {
    static Ref<ID3D12Resource>& buffer = *new Ref<ID3D12Resource>;   // (never destroyed, as the device)
    static std::vector<std::pair<uint64_t, ID3D12Resource*>>& gone = *new std::vector<std::pair<uint64_t, ID3D12Resource*>>;
    static uint64_t size = 0;
    if (!gone.empty()) {
        const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
        std::erase_if(gone, [done](const auto& x) { return x.first <= done && (x.second->Release(), true); });
    }
    if (buffer && size >= bytes) return buffer.get();
    if (buffer) gone.emplace_back(dev.signaled + 1, std::exchange(buffer.p, nullptr));
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = size = (bytes + 65535) & ~65535ull;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(buffer.put())),
                   "CreateCommittedResource (the zeros images are cleared from)"))
        return nullptr;
    return buffer.get();   // (as Direct3D makes it: zeros; promoted to a copy's source as it is used)
}

/// One level of an image filled with zeros, by a copy: ClearUnorderedAccessView* crashed Microsoft's software device here
inline bool clear(Image& im, uint32_t level = 0) {
    const uint32_t w = std::max(1u, im.width >> level), h = std::max(1u, im.height >> level), pitch = (w * texel_bytes(im.format) + 255) & ~255u;
    ID3D12Resource* const from = zeros((uint64_t)pitch * h);
    ID3D12GraphicsCommandList* l = from ? cmd() : nullptr;
    if (!l) return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    to(im, D3D12_RESOURCE_STATE_COPY_DEST, b), flush_barriers(l, b);
    D3D12_TEXTURE_COPY_LOCATION a{}, d{};
    a.pResource = from, a.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    a.PlacedFootprint.Footprint = {im.format, w, h, 1, pitch};
    d.pResource = im.res.get(), d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, d.SubresourceIndex = level;
    l->CopyTextureRegion(&d, 0, 0, 0, &a, nullptr);
    list_copied();
    pass_step("an image's zeros");
    return true;
}

// ---- a pass tried on a small picture of its own (fsr3_try, fsr3fi_try) ----

/// An image's texels from the CPU: fill(x, y, texel) writes each
template <class F>
bool put_texels(Image& im, F&& fill) {
    ID3D12Resource* from = nullptr;
    uint64_t at = 0;
    const uint32_t texel = texel_bytes(im.format), pitch = (im.width * texel + 255) & ~255u;
    uint8_t* const p = ring_upload((uint64_t)pitch * im.height, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &from, &at);
    ID3D12GraphicsCommandList* l = p ? cmd() : nullptr;
    if (!l) return false;
    for (uint32_t y = 0; y < im.height; y++)
        for (uint32_t x = 0; x < im.width; x++) fill(x, y, p + (size_t)y * pitch + (size_t)x * texel);
    std::vector<D3D12_RESOURCE_BARRIER> b;
    to(im, D3D12_RESOURCE_STATE_COPY_DEST, b), flush_barriers(l, b);
    D3D12_TEXTURE_COPY_LOCATION a{}, d{};
    a.pResource = from, a.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    a.PlacedFootprint.Offset = at, a.PlacedFootprint.Footprint = {im.format, im.width, im.height, 1, pitch};
    d.pResource = im.res.get(), d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    l->CopyTextureRegion(&d, 0, 0, 0, &a, nullptr);
    list_copied();
    pass_step("an image's texels");
    return true;
}

/// An image copied where the CPU reads it once the GPU is done (due: the fence's value then)
struct Answer {
    Ref<ID3D12Resource> buffer;
    uint32_t pitch = 0, height = 0;
    uint64_t due = 0;
    bool there() const { return dev.fence && dev.fence->GetCompletedValue() >= due; }
};
inline bool ask(Answer& r, Image& im) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    r.pitch = (im.width * texel_bytes(im.format) + 255) & ~255u, r.height = im.height;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)r.pitch * r.height;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1, bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l || !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                          IID_PPV_ARGS(r.buffer.put())),
                         "CreateCommittedResource (a trial's readback)"))
        return false;
    std::vector<D3D12_RESOURCE_BARRIER> b;
    to(im, D3D12_RESOURCE_STATE_COPY_SOURCE, b), flush_barriers(l, b);
    D3D12_TEXTURE_COPY_LOCATION a{}, d{};
    a.pResource = im.res.get(), a.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    d.pResource = r.buffer.get(), d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    d.PlacedFootprint.Footprint = {im.format, im.width, im.height, 1, r.pitch};
    l->CopyTextureRegion(&d, 0, 0, 0, &a, nullptr);
    list_copied();
    r.due = dev.signaled + 1;
    return true;
}
/// see(rows, pitch) once it is there. false: not read
template <class F>
bool read(const Answer& r, F&& see) {
    void* p = nullptr;
    const D3D12_RANGE whole{0, (SIZE_T)r.pitch * r.height}, none{0, 0};
    if (FAILED(r.buffer->Map(0, &whole, &p)) || !p) return false;
    see(static_cast<const uint8_t*>(p), r.pitch);
    r.buffer->Unmap(0, &none);
    return true;
}

}  // namespace d3d::pass_image

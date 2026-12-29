// (longshot) What a shader stores as 32-bit integers into a render target of another format, on a device that casts no formats
// (docs/d3d12.md section 8.9; d3d_texture.cpp texture_uav): an R32_UINT image beside the target takes the stores, and a buffer
// carries the bits between the two, since D3D12 copies between textures of one format family only. Integers that are RGB9E5
// texels go into an image of that format as well, which is what samples them. xbox/app/test/test_renderer.cpp runs it on Windows'
// software device.
#pragma once

#include "d3d_internal.h"

namespace d3d {

struct IntImage {
    uint32_t w = 0, h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;   // (the target's resource's)
    Ref<ID3D12Resource> ints, buffer, e5;       // (e5: of R11G11B10F targets only)
    D3D12_RESOURCE_STATES ints_state = D3D12_RESOURCE_STATE_COMMON, buffer_state = D3D12_RESOURCE_STATE_COMMON,
                          e5_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT as_ints{}, as_target{}, as_e5{};   // (the buffer's bytes, as each of them reads them)
    uint64_t bytes = 0;
    SrvCache srvs;           // (e5's)
    uint64_t kept_at = 0;    // (the presents counted when its target went)
};

/// What a w x h one takes of video memory, near enough: two images and a buffer of 4 bytes a texel, a third image with RGB9E5's
inline uint64_t int_image_bytes(uint32_t w, uint32_t h, DXGI_FORMAT format) {
    return (uint64_t)((w + 63) & ~63u) * ((h + 63) & ~63u) * 4 * (format == DXGI_FORMAT_R11G11B10_FLOAT ? 3 : 2);
}

inline HRESULT int_image_make(ID3D12Device* d, uint32_t w, uint32_t h, DXGI_FORMAT format, IntImage& x) {
    x.w = w, x.h = h, x.format = format, x.bytes = int_image_bytes(w, h, format);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = 1, rd.SampleDesc.Count = 1;
    rd.Format = DXGI_FORMAT_R32_UINT, rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    HRESULT hr = d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, x.ints_state, nullptr, IID_PPV_ARGS(x.ints.put()));
    if (FAILED(hr)) return hr;
    UINT64 size = 0;
    d->GetCopyableFootprints(&rd, 0, 1, 0, &x.as_ints, nullptr, nullptr, &size);
    x.as_target = x.as_e5 = x.as_ints;   // (4 bytes a texel in each: the same rows)
    x.as_target.Footprint.Format = format, x.as_e5.Footprint.Format = DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
    if (format == DXGI_FORMAT_R11G11B10_FLOAT) {
        rd.Format = DXGI_FORMAT_R9G9B9E5_SHAREDEXP, rd.Flags = D3D12_RESOURCE_FLAG_NONE;
        hr = d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, x.e5_state, nullptr, IID_PPV_ARGS(x.e5.put()));
        if (FAILED(hr)) return hr;
    }
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = size, bd.Height = 1, bd.DepthOrArraySize = 1, bd.MipLevels = 1, bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, x.buffer_state, nullptr, IID_PPV_ARGS(x.buffer.put()));
}

inline void int_image_state(ID3D12GraphicsCommandList* c, ID3D12Resource* r, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES to) {
    if (state == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r, b.Transition.Subresource = 0;
    b.Transition.StateBefore = state, b.Transition.StateAfter = to;
    c->ResourceBarrier(1, &b);
    state = to;
}

/// An image's first level into the buffer (in: true) or out of it, its bytes read as f
inline void int_image_copy(ID3D12GraphicsCommandList* c, IntImage& x, ID3D12Resource* image, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& f,
                           bool in) {
    int_image_state(c, x.buffer.get(), x.buffer_state, in ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION tex{}, buf{};
    tex.pResource = image, tex.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    buf.pResource = x.buffer.get(), buf.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, buf.PlacedFootprint = f;
    c->CopyTextureRegion(in ? &buf : &tex, 0, 0, 0, in ? &tex : &buf, nullptr);
}

/// The target's texels as integers (its first level in COPY_SOURCE): what a shader reads, and what its stores leave alone
inline void int_image_take(ID3D12GraphicsCommandList* c, IntImage& x, ID3D12Resource* target) {
    int_image_copy(c, x, target, x.as_target, true);
    int_image_state(c, x.ints.get(), x.ints_state, D3D12_RESOURCE_STATE_COPY_DEST);
    int_image_copy(c, x, x.ints.get(), x.as_ints, false);
}

/// The integers into the target (its first level in COPY_DEST), and as RGB9E5 where that is what they are
inline void int_image_give(ID3D12GraphicsCommandList* c, IntImage& x, ID3D12Resource* target, bool e5) {
    int_image_state(c, x.ints.get(), x.ints_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    int_image_copy(c, x, x.ints.get(), x.as_ints, true);
    int_image_copy(c, x, target, x.as_target, false);
    if (!e5 || !x.e5) return;
    int_image_state(c, x.e5.get(), x.e5_state, D3D12_RESOURCE_STATE_COPY_DEST);
    int_image_copy(c, x, x.e5.get(), x.as_e5, false);
}

}  // namespace d3d

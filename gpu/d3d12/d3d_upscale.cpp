// (longshot) The gameplay upscale's passes beside the stand-in's (d3d_draw.cpp upscale_stub), both the Vulkan back end's shaders:
//
//  - easu_upscale: AMD's FSR 1 EASU (shaders/fixed_share_upscale.comp), for a fixed Render resolution of 50 to 67 %, whose input
//    the game has smoothed already. It follows the edges; the stand-in's plain linear stretch blurs them, and its FXAA the textures
//  - sharpen_upscale: the Sharpness row, AMD's RCAS (shaders/sharpen.comp) over the scene before the HUD, whichever pass drew it.
//    It takes a copy of the picture to read from, 4 bytes a pixel. The depth's part (less on what is far) is not in it here
//
// Both draw nothing when they cannot: the caller has another way, or the picture stays as it was. docs/d3d12.md section 8.10;
// xbox/app/test/test_renderer.cpp draws both on Windows' software device
#include <algorithm>
#include <utility>
#include <vector>

#include "../vk/shaders/fixed_share_upscale_comp_spv.h"
#include "../vk/shaders/sharpen_comp_spv.h"
#include "d3d_internal.h"
#include "d3d_recorder.h"   // (view_srv)
#include "d3d_settings.h"
#include "d3d_temporal.h"   // (temporal_kept)
#include "d3d_upscale.h"

namespace d3d {
namespace {

D3D12_SAMPLER_DESC clamped(D3D12_FILTER filter) {
    D3D12_SAMPLER_DESC d{};
    d.Filter = filter;
    d.AddressU = d.AddressV = d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    d.MaxAnisotropy = 1;
    d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    return d;
}

ImageUse packed_store() {
    ImageUse u;
    u.as = DXGI_FORMAT_R11G11B10_FLOAT;
    u.written = true;
    return u;
}

/// The copy RCAS reads the picture's neighbours from
struct Copy {
    Ref<ID3D12Resource> res;
    uint32_t w = 0, h = 0;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    std::vector<std::pair<uint64_t, ID3D12Resource*>> gone;   // (those of other sizes: held until the GPU is past the value)
};
Copy& copy_of() {
    static Copy& c = *new Copy;   // (never destroyed, as the device)
    return c;
}

void copy_state(ID3D12GraphicsCommandList* l, Copy& c, D3D12_RESOURCE_STATES to) {
    if (c.state == to) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = c.res.get(), b.Transition.Subresource = 0;
    b.Transition.StateBefore = c.state, b.Transition.StateAfter = to;
    l->ResourceBarrier(1, &b);
    c.state = to;
}

/// The copy, let go once the GPU is past the lists that may read it
void copy_drop(Copy& c) {
    if (c.res) c.gone.emplace_back(dev.signaled + 1, std::exchange(c.res.p, nullptr));
    c.w = c.h = 0, c.state = D3D12_RESOURCE_STATE_COPY_DEST;
}

bool copy_make(Copy& c, uint32_t w, uint32_t h) {
    if (!c.gone.empty()) {
        const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
        std::erase_if(c.gone, [done](const auto& x) { return x.first <= done && (x.second->Release(), true); });
    }
    if (c.res && c.w == w && c.h == h) return true;
    copy_drop(c);
    if (!memory_room((uint64_t)w * h * 4, "the sharpening's copy")) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = 1, rd.MipLevels = 1, rd.SampleDesc.Count = 1;
    rd.Format = DXGI_FORMAT_R11G11B10_FLOAT;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, c.state, nullptr, IID_PPV_ARGS(c.res.put())),
                   "CreateCommittedResource (the sharpening's copy)")) {
        c.res.reset();
        return false;
    }
    c.w = w, c.h = h;
    return true;
}

/// Why the picture is not sharpened, or null when it was
const char* sharpen(const nvn_tex& out, const nvn_view* view, int row) {
    static BuiltinPass* const pass =
        builtin_pass("the Sharpness row's pass (sharpen.comp)", SHARPEN_COMP_SPV, sizeof SHARPEN_COMP_SPV / 4, 2, 1);
    if (!pass) return "its shader does not translate";
    const uint32_t w = std::max(1u, (uint32_t)out.d.width), h = std::max(1u, (uint32_t)out.d.height);
    Copy& c = copy_of();
    if (!copy_make(c, w, h)) return "no room for its copy";
    Target* const t = target_for(&out);
    if (!t || !t->res) return "its picture is no render target";
    const D3D12_RESOURCE_DESC rd = desc_of(t->res.get());
    if (rd.Width != w || rd.Height != h || rd.Format != DXGI_FORMAT_R11G11B10_FLOAT || rd.SampleDesc.Count != 1)
        return "its picture is held in another shape";
    target_level_state(t, 0, 1, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return "no command list";
    copy_state(l, c, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION from{}, to{};
    from.pResource = t->res.get(), from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.pResource = c.res.get(), to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    l->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr), list_copied();
    copy_state(l, c, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    struct Push {   // (sharpen.comp's P)
        float model[4], jitter[2];
        int32_t size[2];
        float amount, far_;
        int32_t deep;
    } push{};
    push.size[0] = (int32_t)w, push.size[1] = (int32_t)h, push.amount = (float)row / 100.0f;
    const D3D12_SAMPLER_DESC samplers[2] = {clamped(D3D12_FILTER_MIN_MAG_MIP_POINT), clamped(D3D12_FILTER_MIN_MAG_MIP_POINT)};
    const bool drawn = builtin_dispatch(
        pass,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_R11G11B10_FLOAT;
            d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Texture2D.MipLevels = 1;
            view_srv(c.res.get(), &d, at[0]);
            view_srv(c.res.get(), &d, at[1]);   // (the depth's place, which it does not read with deep 0)
            return texture_uav(&out, view, packed_store(), at[2]);
        },
        samplers, &push, sizeof push, (w + 7) / 8, (h + 7) / 8);
    return drawn ? nullptr : "its picture was refused as a storage image";
}

}  // namespace

bool easu_upscale(const nvn_tex& in, const nvn_view* in_view, const nvn_tex& out, const nvn_view* out_view) {
    const uint32_t iw = std::max(1u, (uint32_t)in.d.width), ih = std::max(1u, (uint32_t)in.d.height);
    const uint32_t ow = std::max(1u, (uint32_t)out.d.width), oh = std::max(1u, (uint32_t)out.d.height);
    if (!easu_takes(iw, ih, ow, oh) || in.d.format != NVN_FORMAT_RGB9E5F || out.d.format != NVN_FORMAT_R11G11B10F) return false;
    static BuiltinPass* const pass = builtin_pass("the edge-following upscale (fixed_share_upscale.comp)", FIXED_SHARE_UPSCALE_COMP_SPV,
                                                  sizeof FIXED_SHARE_UPSCALE_COMP_SPV / 4, 1, 1);
    if (!pass) return false;
    const EasuPush push = easu_push(iw, ih, ow, oh);
    static_assert(sizeof push == 80, "fixed_share_upscale.comp's push constants");
    const D3D12_SAMPLER_DESC sampler = clamped(D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT);
    const bool drawn = builtin_dispatch(
        pass,
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            return texture_srv(&in, in_view, D3D12_SRV_DIMENSION_TEXTURE2D, at[0]) && texture_uav(&out, out_view, packed_store(), at[1]);
        },
        &sampler, &push, sizeof push, (ow + 7) / 8, (oh + 7) / 8);
    static uint64_t told = 0;
    if (const uint64_t size = (uint64_t)iw << 48 | (uint64_t)ih << 32 | ow << 16 | oh; drawn && told != size) {
        told = size;
        logf("d3d12: the gameplay upscale: AMD FSR 1's edge-following pass, %ux%u to %ux%u", iw, ih, ow, oh);
    }
    return drawn;
}

void sharpen_upscale(const nvn_tex& out, const nvn_view* view) {
    const LsSettings* s = settings_now();
    const int row = s ? std::clamp((int)s->sharpness, 0, 100) : 0;
    static int told = 0;
    static const char* told_why = nullptr;
    if (!row || out.d.format != NVN_FORMAT_R11G11B10F) {
        if (copy_of().res) copy_drop(copy_of());
        told = 0;
        return;
    }
    if (temporal_kept()) return;   // (a later pass of the frame, its picture not drawn again: sharpened at the first)
    const char* why = sharpen(out, view, row);
    if (why && why != told_why) logf("d3d12: sharpness: not drawn now: %s", why);
    if (!why && row != told) logf("d3d12: sharpness: %d%% on the 3D scene before the HUD, %ux%u", row, (unsigned)out.d.width, (unsigned)out.d.height);
    told_why = why;
    if (!why) told = row;
}

}  // namespace d3d

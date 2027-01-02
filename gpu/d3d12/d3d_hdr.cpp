// (longshot) HDR10 out on this back end: the HDR row's Expanded, the Vulkan back end's pass (gpu/vk/shaders/hdr_encode.comp) over the
// game's SDR picture, into an HDR10 swapchain. The paper white, peak brightness and contrast rows are its push constants. Native (the
// game's own HDR) is not here: the row's Native is shown as Expanded, and the game is told of no HDR display (hdr_native stays 0).
//
// It takes an image of the picture's size, 4 bytes a texel (14 MB at 2560x1440), and one small pipeline, both made when the row is
// first on and the display shows HDR10, and asked for under the limit as everything in play is. Off, which the row starts at, it
// takes nothing and the swapchain is as it was. With a mod's output effect on (d3d_effects.h) it takes a second image of that size:
// the effects draw the SDR picture into it, as on Vulkan, and the pass reads that; with no room for it, the picture goes without them. Whatever is refused leaves the picture SDR, and the log says what.
//
// On the console the app asks the TV for its HDR10 mode (LongshotDisplayHdr, xbox/app/dcomp_shim.h); until it is there the picture
// stays SDR. On a PC the display is HDR10 when Windows' "Use HDR" is on for it. docs/d3d12.md section 10
#include "d3d_hdr.h"

#include <atomic>
#include <cstdlib>
#include <utility>
#include <vector>

#include "../vk/shaders/hdr_encode_comp_spv.h"
#include "d3d_effects.h"
#include "d3d_pass_image.h"
#include "d3d_retry.h"   // (memory_there)
#include "d3d_settings.h"

namespace d3d {
namespace {

HdrRow row;   // (replay_mu, as the rest)
pass_image::Image image;
struct {
    pass_image::Image im;   // (the picture with the output effects over it)
    D3D12_CPU_DESCRIPTOR_HANDLE view{};
    int wait = 0;           // (presents until it is asked for again)
} under;
std::atomic<bool> offered{false};
std::atomic<uint8_t> why{kHdrFine};
std::atomic<bool> colours{false};   // (the swapchain is HDR10)

void broken(const char* what) {
    logf("d3d12: HDR: the picture stays SDR: %s (the HDR row Off and on again tries once more)", what);
    row.broken();
    why = row.why();
}

/// The app's answer on the console: gpu/d3d12's and the app's are one package, and an app without it has no HDR
HdrScreen console_screen(bool want) {
    using Ask = int(WINAPI*)(int);
    static const Ask ask = [] {
        HMODULE m = LoadLibraryA("dcomp.dll");
        return m ? reinterpret_cast<Ask>(reinterpret_cast<void*>(GetProcAddress(m, "LongshotDisplayHdr"))) : nullptr;
    }();
    return ask ? (HdrScreen)std::clamp(ask(want), 0, (int)HdrScreen::refused) : HdrScreen::none;
}

/// A PC's: whether Windows shows HDR on the display the window is on, looked at once a second while it is wanted
HdrScreen pc_screen(IDXGISwapChain3* swap, bool want) {
    static HdrScreen last = HdrScreen::offered;
    static int64_t at = 0;
    const int64_t now = work_clock();
    if (!want || !swap || (at && now - at < 1'000'000'000)) return want ? last : HdrScreen::offered;
    at = now;
    Ref<IDXGIOutput> o;
    Ref<IDXGIOutput6> o6;
    DXGI_OUTPUT_DESC1 d{};
    const bool on = SUCCEEDED(swap->GetContainingOutput(o.put())) && o && SUCCEEDED(o->QueryInterface(IID_PPV_ARGS(o6.put()))) &&
                    SUCCEEDED(o6->GetDesc1(&d)) && d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    return last = on ? HdrScreen::on : HdrScreen::offered;
}

BuiltinPass* encode_pass() {
    static BuiltinPass* const pass =
        builtin_pass("the HDR10 pass (hdr_encode.comp)", HDR_ENCODE_COMP_SPV, sizeof HDR_ENCODE_COMP_SPV / 4, 1, 1);
    return pass;
}

/// The image the pass writes, of the picture's size
bool image_ready(uint32_t w, uint32_t h) {
    if (image.res && image.width == w && image.height == h) return true;
    if (image.res) gpu_wait(cmd_flush()), image.res.reset();   // (of another size: the swapchain's buffers are made again with it)
    return memory_room(pass_image::image_bytes(DXGI_FORMAT_R10G10B10A2_UNORM, w, h), "the HDR10 picture") &&
           pass_image::make(image, DXGI_FORMAT_R10G10B10A2_UNORM, w, h, "CreateCommittedResource (the HDR10 picture)");
}

void under_to(D3D12_RESOURCE_STATES to) {
    std::vector<D3D12_RESOURCE_BARRIER> b;
    if (ID3D12GraphicsCommandList* l = cmd()) pass_image::to(under.im, to, b), pass_image::flush_barriers(l, b);
}
void under_gone() {
    if (under.im.res) gpu_wait(cmd_flush()), under.im.res.reset();
}
/// The image the output effects draw into, made while one is on
void under_ready(uint32_t w, uint32_t h, DXGI_FORMAT format) {
    if (!effects_on()) return under.wait = 0, under_gone();
    pass_image::Image& im = under.im;
    if (im.res && im.width == w && im.height == h && im.format == format) return;
    under_gone();
    if (under.wait > 0 && under.wait--) return;
    under.wait = 120;
    if (!memory_room(pass_image::image_bytes(format, w, h), "the picture under HDR10") || (!under.view.ptr && !rtv_heap.alloc(&under.view))) return;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w, rd.Height = h, rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.Format = format, rd.SampleDesc.Count = 1, rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    // (at rest in PRESENT, as the swapchain's buffer the effects draw into otherwise)
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(im.res.put())),
                   "CreateCommittedResource (the picture under HDR10)"))
        return;
    name_object(im.res.get(), "the picture under HDR10");
    view_rtv(im.res.get(), nullptr, under.view);
    im.format = format, im.width = w, im.height = h, im.state = D3D12_RESOURCE_STATE_PRESENT;
    under.wait = 0;
}

}  // namespace

bool hdr_present(IDXGISwapChain3* swap, bool uwp, bool proxy, uint32_t w, uint32_t h, DXGI_FORMAT format) {
    const LsSettings* const s = settings_now();
    const int mode = s ? (int)s->hdr : 0;
    static int told = -1;
    // (XeSS Frame Generation's swapchain takes the picture as it is: no HDR10 with it)
    const bool on = row.present(mode > 0 && !proxy, uwp ? kHdrFine : kHdrOsOff,
                                [&](bool want) { return uwp ? console_screen(want) : pc_screen(swap, want); });
    offered = row.offered(), why = row.why();
    if (mode != told && (mode > 0 || told > 0))
        logf("d3d12: HDR: the row is %s", mode <= 0 ? "Off" : mode == 1 ? "Expanded" : "Native, which is not here: Expanded is shown");
    told = mode;
    if (!on) {
        // (kept while the swapchain is HDR10 still: d3d_present.cpp makes it SDR in this present)
        if (image.res && !colours) gpu_wait(cmd_flush()), image.res.reset();
        under_gone();
        return false;
    }
    if (!w || !h) return colours;
    static const size_t dxil = sizeof HDR_ENCODE_COMP_SPV;
    static bool made = false;
    if (!made && !memory_there(pipeline_bytes(dxil), 0)) return broken("no memory for its pass"), false;
    if (!encode_pass()) return broken("its pass was not made"), false;
    made = true;
    if (!image_ready(w, h)) return broken("no room for its picture"), false;
    under_ready(w, h, format);
    return true;
}

bool hdr_colours(IDXGISwapChain3* swap, bool on) {
    const DXGI_COLOR_SPACE_TYPE space = on ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (!on && !colours) return true;   // (as it was made)
    UINT support = 0;
    const HRESULT asked = swap->CheckColorSpaceSupport(space, &support), set = swap->SetColorSpace1(space);
    if (on != colours || FAILED(set))
        logf("d3d12: HDR: the swapchain's colours are %s (CheckColorSpaceSupport %#lx, %#x; SetColorSpace1 %#lx)",
             on ? "HDR10's" : "sRGB's again", (unsigned long)asked, support, (unsigned long)set);
    if (on && FAILED(set)) return colours = false, broken("the swapchain does not take HDR10's colours"), false;
    colours = on;
    return true;
}

bool hdr_draw(const HdrPicture& game, ID3D12Resource* buffer, const std::function<void(ID3D12Resource*)>& effects_drew) {
    const LsSettings* const s = settings_now();
    HdrPicture p = game;
    if (under.im.res && under.im.width == p.w && under.im.height == p.h && under.im.format == p.format && effects_on()) {
        under_to(D3D12_RESOURCE_STATE_PRESENT);
        if (effects_draw({p.res, p.format, p.x, p.y, p.w, p.h, p.whole, p.state}, under.im.res.get(), under.view, p.format)) {
            if (effects_drew) effects_drew(under.im.res.get());
            p = {under.im.res.get(), p.format, 0, 0, p.w, p.h, true, under_to};
        }
    }
    if (!s || !image.res || !buffer) return false;
    const D3D12_RESOURCE_DESC rd = desc_of(p.res);
    const HdrPush push = hdr_push(*s, p.x, p.y, p.w, p.h, (uint32_t)rd.Width, rd.Height);
    static_assert(sizeof push == 48, "hdr_encode.comp's push constants");
    p.state(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    std::vector<D3D12_RESOURCE_BARRIER> b;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    pass_image::to(image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, b), pass_image::flush_barriers(l, b);
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;   // (texel for texel)
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1, sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    const bool drawn = builtin_dispatch(
        encode_pass(),
        [&](const D3D12_CPU_DESCRIPTOR_HANDLE* at) {
            D3D12_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = p.format;
            d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            d.Texture2D.MipLevels = 1;
            view_srv(p.res, &d, at[0]);
            pass_image::uav(image, at[1]);
            return true;
        },
        &sampler, &push, sizeof push, (image.width + 7) / 8, (image.height + 7) / 8);
    l = cmd();   // (the views may have sent the list on)
    if (!drawn || !l) return false;
    const auto buffer_to = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER x{};
        x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        x.Transition.pResource = buffer, x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        x.Transition.StateBefore = from, x.Transition.StateAfter = to;
        b.push_back(x);
    };
    pass_image::to(image, D3D12_RESOURCE_STATE_COPY_SOURCE, b);
    buffer_to(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    pass_image::flush_barriers(l, b);
    l->CopyResource(buffer, image.res.get()), list_copied();
    buffer_to(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    pass_image::flush_barriers(l, b);
    return true;
}

float hdr_white() {
    const LsSettings* const s = colours ? settings_now() : nullptr;
    return s ? (float)std::clamp((int)s->hdr_paper_white, 80, 400) : 0.0f;
}

bool hdr_offered() { return offered; }
void hdr_status(LsRendererStatus* out) {
    out->hdr_sdr_why = why;
    if (colours) out->render_state |= HOS_RENDER_HDR;
}

}  // namespace d3d

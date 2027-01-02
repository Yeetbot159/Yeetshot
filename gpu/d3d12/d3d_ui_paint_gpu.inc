// (longshot) The Direct3D 12 side of the game side's UI painter (d3d_ui_paint.cpp): the pipeline, the textures, the
// upload ring and the present's draw. It is the counterpart of gpu/vk/vk_paint.cpp's GPU half, enough for the Insert
// menu and the mods' UI the game side now owns. The CPU geometry (paint::List and Font) is in d3d_ui_paint.cpp.
namespace mkwvk::ui {

using namespace paint;

namespace {

constexpr UINT kSlots = 512;

Fonts fonts_;
List frame;
bool fonts_done = false;
std::vector<std::vector<unsigned char>> font_data;

// ---- the game's own menu font, read in memory from its files (vk_game_font.h) ----
bool open_game_files(game_font::Reader& reader) {
    const MkwVkHost* h = d3d::host;
    if (!h || !h->romfs_read) return false;
    return reader.open([](const std::string& rel, std::vector<unsigned char>& out) {
        const MkwVkHost* h = d3d::host;
        size_t n = 0;
        uint8_t* b = h->romfs_read(rel.c_str(), &n, 256u << 20);
        if (!b) return false;
        out.assign(b, b + n);
        h->romfs_free(b);
        return !out.empty();
    });
}
const std::vector<unsigned char>* keep_font(std::vector<unsigned char> bytes) {
    if (bytes.size() < 12) return nullptr;
    font_data.push_back(std::move(bytes));
    return &font_data.back();
}
Font* read_font(game_font::Reader& reader, const char* name) {
    const std::vector<unsigned char>* b = keep_font(reader.read(name));
    if (!b) return nullptr;
    Font* f = new Font(b->data(), b->size());
    if (f->ok()) return f;
    delete f;
    return nullptr;
}
void load_fonts() {
    font_data.reserve(64);
    Font* body = nullptr;
    Font* strong = nullptr;
    Font* heading = nullptr;
    const char* off = getenv("RX_VK_UI_GAME_FONT");
    if (!(off && *off == '0')) {
        static game_font::Reader reader;
        if (open_game_files(reader)) {
            body = read_font(reader, "ClarimoUDPE-Regular");
            strong = body ? read_font(reader, "ClarimoUDPE-DemiBold") : nullptr;
            heading = strong ? read_font(reader, "CetraDisplayPro-Medium") : nullptr;
        }
    }
    if (body && strong && heading) {
        d3d::logf("d3d12: ui: the game's own menu font, from its files");
    } else {
        delete body;
        delete strong;
        delete heading;
        body = new Font(longshot_font_body, longshot_font_body_size);
        strong = new Font(longshot_font_strong, longshot_font_strong_size);
        heading = new Font(longshot_font_heading, longshot_font_heading_size);
        d3d::logf("d3d12: ui: the bundled font (Libertinus): the game's files have no menu font");
    }
    fonts_ = {body, strong, heading};
}

// ---- the GPU's side: pipeline, textures, upload ring ----
bool gpu_tried = false, gpu_ready = false;
ID3D12RootSignature* root = nullptr;
ID3D12DescriptorHeap* heap = nullptr;
UINT heap_step = 0;
std::vector<UINT> free_slots;
std::vector<uint8_t> vs_code, ps_code, gps_code;

struct Pso {
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D12PipelineState* normal = nullptr;
    ID3D12PipelineState* gradient = nullptr;
};
Pso psos[8];

struct Dead {
    Texture* tex = nullptr;
    uint64_t value = 0;
};
std::vector<Dead> dead;

struct GradientValues {
    float v[12];
};

void release_texture(Texture* t) {
    if (!t) return;
    if (t->res) t->res->Release(), t->res = nullptr;
    if (t->slot != ~0u) {
        free_slots.push_back(t->slot);
        t->slot = ~0u;
    }
    delete t;
}

void reap() {
    if (!d3d::dev.fence) return;
    const uint64_t done = d3d::dev.fence->GetCompletedValue();
    for (size_t i = 0; i < dead.size();) {
        if (!dead[i].value || dead[i].value > done) {
            i++;
            continue;
        }
        release_texture(dead[i].tex);
        dead[i] = dead.back();
        dead.pop_back();
    }
}

bool compile_shader(const char* src, const char* entry, const char* target, std::vector<uint8_t>& out) {
    using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, void*, LPCSTR, LPCSTR, UINT,
                                          UINT, ID3DBlob**, ID3DBlob**);
    HMODULE m = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto compile = m ? reinterpret_cast<D3DCompileFn>(reinterpret_cast<void*>(GetProcAddress(m, "D3DCompile")))
                           : nullptr;
    if (!compile) {
        d3d::logf("d3d12: ui: no d3dcompiler_47.dll in System32: no Insert menu or UI overlays");
        return false;
    }
    constexpr UINT kOptimize3 = 1u << 15;
    d3d::Ref<ID3DBlob> code, errors;
    const HRESULT hr = compile(src, (SIZE_T)strlen(src), "d3d_ui", nullptr, nullptr, entry, target, kOptimize3, 0,
                               code.put(), errors.put());
    if (FAILED(hr) || !code) {
        d3d::logf("d3d12: ui: the UI %s shader did not compile (%#lx): %s", entry, (unsigned long)hr,
                  errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
        return false;
    }
    const uint8_t* p = static_cast<const uint8_t*>(code->GetBufferPointer());
    out.assign(p, p + code->GetBufferSize());
    return true;
}

// (an HDR10 swapchain: an sRGB colour as HDR10 shows it at the paper white `white` in nits, as gpu/vk/vk_paint.cpp hdr10_of: Rec. 709's
// colours to Rec. 2020's, then ST 2084. Before the other two, which use it)
#define KHDR10_OF R"(
float3 linear_of(float3 c) { return lerp(c / 12.92, pow((max(c, 0.0) + 0.055) / 1.055, 2.4), step(0.04045, c)); }
float3 hdr10_of(float3 c, float white) {
    const float3 l = linear_of(saturate(c)) * (white / 10000.0);
    const float3 wide = float3(dot(l, float3(0.6274, 0.3293, 0.0433)), dot(l, float3(0.0691, 0.9195, 0.0114)), dot(l, float3(0.0164, 0.0880, 0.8956)));
    const float3 p = pow(saturate(wide), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375);
}
)"

constexpr char kUiShaders[] = KHDR10_OF R"(cbuffer Xform : register(b0) { float4 xform; };
struct VsIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct PsIn { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
PsIn vs(VsIn i) { PsIn o; o.pos = float4(i.pos * xform.xy + xform.zw, 0.0, 1.0); o.col = i.col; o.uv = i.uv; return o; }
Texture2D tex : register(t0);
SamplerState smp : register(s0);
cbuffer Out : register(b1) { float4 unused[3]; float4 to; };   // (to.x: as hdr10_of)
float4 ps(PsIn i) : SV_Target {
    const float4 c = i.col * tex.Sample(smp, i.uv);
    return to.x > 0.0 ? float4(hdr10_of(c.rgb, to.x), c.a) : c;
}
)";

constexpr char kGradientPs[] = KHDR10_OF R"(cbuffer Grad : register(b1) {
    float4 centre;
    float4 outside;
    float4 target;
    float4 to;   // (to.x: as hdr10_of)
};
struct PsIn { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
float2 erf2(float2 x) {
    float2 s = sign(x), a = abs(x);
    float2 t = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    t *= t;
    return s - s / (t * t);
}
float shadow_x(float x, float y, float sigma, float corner, float2 half_size) {
    const float delta = min(half_size.y - corner - abs(y), 0.0);
    const float curved = half_size.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
    const float2 integral = 0.5 + 0.5 * erf2((x + float2(-curved, curved)) * (sqrt(0.5) / sigma));
    return integral.y - integral.x;
}
float shadow(float2 p, float2 half_size, float corner, float sigma) {
    const float low = p.y - half_size.y, high = p.y + half_size.y;
    const float start = clamp(-3.0 * sigma, low, high), end = clamp(3.0 * sigma, low, high);
    const float step = (end - start) / 4.0;
    float y = start + step * 0.5, value = 0.0;
    for (int i = 0; i < 4; i++) {
        value += shadow_x(p.x, p.y - y, sigma, corner, half_size) * exp(-(y * y) / (2.0 * sigma * sigma)) * step;
        y += step;
    }
    return value / (sqrt(6.2831853) * sigma);
}
float4 ps(PsIn i) : SV_Target {
    const float noise = frac(52.982918 * frac(dot(floor(i.pos.xy), float2(0.06711056, 0.00583715)))) - 0.5;
    if (target.w > 0.5) {
        const float2 half_size = outside.xy;
        const float sigma = max(outside.z, 0.25);
        const float r = i.uv.x < 0.0 ? (i.uv.y < 0.0 ? outside.w : target.w - 1.0)
                                     : (i.uv.y < 0.0 ? target.x : target.y);
        const float corner = min(r, min(half_size.x, half_size.y));
        const float a = clamp(centre.a * shadow(i.uv, half_size, corner, sigma) + noise * target.z, 0.0, 1.0);
        return float4(to.x > 0.0 ? hdr10_of(centre.rgb, to.x) : centre.rgb, a * i.col.a);
    }
    const float u = max(1.0 - dot(i.uv, i.uv), 0.0);
    const float4 m = lerp(float4(outside.rgb * outside.a, outside.a), float4(centre.rgb * centre.a, centre.a), u * u);
    float3 c = m.a > 0.0 ? m.rgb / m.a : float3(0.0, 0.0, 0.0);
    if (to.x > 0.0) c = hdr10_of(c, to.x);
    c = clamp(c + noise * target.z, 0.0, 1.0);
    if (target.x > 0.5 && target.x < 1.5) c = linear_of(c);
    return float4(c, m.a * i.col.a);
}
)";

bool compile_shaders() {
    if (!compile_shader(kUiShaders, "vs", "vs_5_0", vs_code)) return false;
    if (!compile_shader(kUiShaders, "ps", "ps_5_0", ps_code)) return false;
    if (!compile_shader(kGradientPs, "ps", "ps_5_0", gps_code)) return false;
    return true;
}

bool make_root() {
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.Num32BitValues = 4;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants.ShaderRegister = 1;
    params[1].Constants.Num32BitValues = 16;   // (the gradient's 12, then the HDR10 paper white)
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1;
    params[2].DescriptorTable.pDescriptorRanges = &range;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC s{};
    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    s.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC d{};
    d.NumParameters = 3;
    d.pParameters = params;
    d.NumStaticSamplers = 1;
    d.pStaticSamplers = &s;
    d.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
              D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
              D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
              D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    d3d::Ref<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, blob.put(), err.put()))) {
        d3d::logf("d3d12: ui: the UI root signature: %s",
                  err ? static_cast<const char*>(err->GetBufferPointer()) : "");
        return false;
    }
    if (!d3d::device_ok(d3d::dev.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                          IID_PPV_ARGS(&root)),
                        "CreateRootSignature (the UI's)"))
        return false;
    d3d::name_object(root, "the UI's root signature");
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kSlots;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!d3d::device_ok(d3d::dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)),
                        "CreateDescriptorHeap (the UI's textures)"))
        return false;
    d3d::name_object(heap, "the UI's textures");
    heap_step = d3d::dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (UINT i = kSlots; i-- > 0;) free_slots.push_back(i);
    return true;
}

Pso* pso_for(DXGI_FORMAT f) {
    Pso* slot = nullptr;
    for (Pso& p : psos) {
        if (p.format == f) return &p;
        if (p.format == DXGI_FORMAT_UNKNOWN && !slot) slot = &p;
    }
    if (!slot) return nullptr;
    const D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(Vertex, pos), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(Vertex, uv), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (UINT)offsetof(Vertex, col), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root;
    d.VS = {vs_code.data(), vs_code.size()};
    d.PS = {ps_code.data(), ps_code.size()};
    D3D12_RENDER_TARGET_BLEND_DESC& b = d.BlendState.RenderTarget[0];
    b.BlendEnable = TRUE;
    b.SrcBlend = D3D12_BLEND_SRC_ALPHA, b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA, b.BlendOp = D3D12_BLEND_OP_ADD;
    b.SrcBlendAlpha = D3D12_BLEND_ONE, b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA, b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    b.LogicOp = D3D12_LOGIC_OP_NOOP;
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.InputLayout = {layout, (UINT)(sizeof layout / sizeof *layout)};
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = f;
    d.SampleDesc.Count = 1;
    if (!d3d::device_ok(d3d::dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&slot->normal)),
                        "CreateGraphicsPipelineState (the UI's)"))
        return nullptr;
    d3d::name_object(slot->normal, "the UI's pipeline (DXGI format %d)", (int)f);
    d.PS = {gps_code.data(), gps_code.size()};
    if (FAILED(d3d::dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&slot->gradient)))) {
        d3d::logf("d3d12: ui: the gradient pipeline could not be made");
        slot->gradient = nullptr;
    } else {
        d3d::name_object(slot->gradient, "the UI's gradient pipeline (DXGI format %d)", (int)f);
    }
    slot->format = f;
    return slot;
}

bool gpu_init() {
    if (gpu_tried) return gpu_ready;
    gpu_tried = true;
    if (!compile_shaders() || !make_root()) return false;
    gpu_ready = true;
    d3d::logf("d3d12: ui: the game side's UI painter (the Insert menu, the mods' overlays) is up");
    return true;
}

bool ensure_resource(Texture& t) {
    if (t.res) return true;
    if (free_slots.empty()) {
        d3d::logf("d3d12: ui: no room for another UI texture (%u at most)", kSlots);
        return false;
    }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = (UINT64)t.w;
    rd.Height = (UINT)t.h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.SampleDesc.Count = 1;
    if (!d3d::device_ok(d3d::dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                              IID_PPV_ARGS(&t.res)),
                        "CreateCommittedResource (a UI texture)"))
        return false;
    d3d::name_object(t.res, "a UI texture (%dx%d)", t.w, t.h);
    t.slot = free_slots.back();
    free_slots.pop_back();
    D3D12_CPU_DESCRIPTOR_HANDLE at = d3d::cpu_start(heap);
    at.ptr += (SIZE_T)t.slot * heap_step;
    d3d::view_srv(t.res, nullptr, at);
    return true;
}

/// The pixels of tex's rect as RGBA8 bytes (coverage gets white RGB with its coverage as alpha)
void to_rgba(const Texture& t, int x, int y, int w, int h, unsigned char* dst, uint32_t pitch) {
    for (int row = 0; row < h; row++) {
        const unsigned char* src = t.pixels.data() + ((size_t)(y + row) * t.w + x) * t.bpp();
        unsigned char* o = dst + (size_t)row * pitch;
        if (t.format == Format::kAlpha8) {
            for (int i = 0; i < w; i++) o[i * 4] = o[i * 4 + 1] = o[i * 4 + 2] = 255, o[i * 4 + 3] = src[i];
        } else {
            memcpy(o, src, (size_t)w * 4);
        }
    }
}

bool upload_texture(Texture& t) {
    if (t.w <= 0 || t.h <= 0) {
        if (&t == atlas_texture()) atlas_ensure();
        if (t.w <= 0 || t.h <= 0) {
            static bool told;
            if (!told) told = true, d3d::logf("d3d12: ui: a UI texture has no size (%dx%d)", t.w, t.h);
            return false;
        }
    }
    if (!ensure_resource(t)) return false;
    const bool create = !t.up;
    if (!create && t.updates.empty()) return true;
    std::vector<Texture::Rect> rects;
    if (create) rects.push_back({0, 0, t.w, t.h});
    else rects.swap(t.updates);
    struct Copy {
        Texture::Rect r;
        ID3D12Resource* buf;
        uint64_t offset;
        uint32_t pitch;
    };
    std::vector<Copy> copies;
    for (const Texture::Rect& r : rects) {
        if (r.w <= 0 || r.h <= 0) continue;
        const uint32_t pitch = ((uint32_t)r.w * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
                               ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        Copy c{r, nullptr, 0, pitch};
        uint8_t* p = d3d::ring_upload((uint64_t)pitch * (uint64_t)r.h, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &c.buf,
                                      &c.offset);
        if (!p) {
            if (!create) t.updates.insert(t.updates.end(), rects.begin(), rects.end());
            return false;
        }
        to_rgba(t, r.x, r.y, r.w, r.h, p, pitch);
        copies.push_back(c);
    }
    ID3D12GraphicsCommandList* l = d3d::cmd();
    if (!l) return false;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    if (!create) {
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        l->ResourceBarrier(1, &b);
    }
    for (const Copy& c : copies) {
        D3D12_TEXTURE_COPY_LOCATION to{}, from{};
        to.pResource = t.res;
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.pResource = c.buf;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint.Offset = c.offset;
        from.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, (UINT)c.r.w, (UINT)c.r.h, 1, c.pitch};
        l->CopyTextureRegion(&to, c.r.x, c.r.y, 0, &from, nullptr);
    }
    d3d::list_copied();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    l->ResourceBarrier(1, &b);
    t.up = true;
    return true;
}

/// The gradient's and shadow's twelve fragment constants (the Vulkan painter's Colours::gradient), step the target's to dither by
void gradient_values(const Gradient& g, float p[12], float step) {
    memset(p, 0, 12 * sizeof(float));
    if (g.shadow) {
        p[0] = g.centre[0], p[1] = g.centre[1], p[2] = g.centre[2], p[3] = g.centre[3];
        p[4] = g.outer[0], p[5] = g.outer[1], p[6] = g.outer[2], p[7] = g.radii[0];
        p[8] = g.radii[1], p[9] = g.radii[2], p[10] = step, p[11] = 1.0f + g.radii[3];
    } else {
        p[0] = g.centre[0], p[1] = g.centre[1], p[2] = g.centre[2], p[3] = g.centre[3];
        p[4] = g.outer[0], p[5] = g.outer[1], p[6] = g.outer[2], p[7] = g.outer[3];
        p[8] = 0.0f, p[9] = 200.0f, p[10] = step, p[11] = 0.0f;
    }
}

} // namespace

bool begin(uint32_t w, uint32_t h) {
    if (!fonts_done) {
        load_fonts();
        fonts_done = true;
    }
    atlas_ensure();
    frame.reset((float)w, (float)h);
    return true;
}

paint::List* frame_list() { return &frame; }
const Fonts& fonts() { return fonts_; }

Texture* user_texture(int w, int h, const unsigned char* rgba) {
    if (w <= 0 || h <= 0 || !rgba) return nullptr;
    Texture* t = new Texture;
    t->w = w, t->h = h, t->format = Format::kRgba8, t->kept = false;
    t->pixels.assign(rgba, rgba + (size_t)w * (size_t)h * 4);
    return t;
}

Texture* user_texture_kept(int w, int h, Format format) {
    if (w <= 0 || h <= 0) return nullptr;
    Texture* t = new Texture;
    t->w = w, t->h = h, t->format = format, t->kept = true;
    t->pixels.assign((size_t)w * (size_t)h * (size_t)t->bpp(), 0);
    return t;
}

void user_texture_update(Texture* t, int x, int y, int w, int h, const unsigned char* bytes) {
    if (!t || !bytes || w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > t->w || y + h > t->h) return;
    const size_t bpp = (size_t)t->bpp();
    for (int row = 0; row < h; row++) {
        memcpy(t->pixels.data() + ((size_t)(y + row) * t->w + x) * bpp, bytes + (size_t)row * w * bpp,
               (size_t)w * bpp);
    }
    if (t->up) t->updates.push_back({x, y, w, h});
}

void user_texture_release(Texture* t) {
    if (!t) return;
    dead.push_back({t, 0});
}

void sent(uint64_t gpu) {
    for (Dead& d : dead)
        if (!d.value) d.value = gpu;
    reap();
}

void idle() {
    reap();
}

void record(ID3D12Resource* buffer, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format, uint32_t w, uint32_t h) {
    if (!buffer) {
        idle();
        return;
    }
    if (!gpu_ready && !gpu_init()) return;
    if (!frame.VtxBuffer.Size || !frame.IdxBuffer.Size) return;

    // (textures first: uploading them may send the open list, so the draw's vertex buffer is taken after)
    for (int i = 0; i < frame.CmdBuffer.Size; i++) {
        const Cmd& c = frame.CmdBuffer[i];
        if (!c.ElemCount || c.gradient >= 0) continue;
        Texture* tex = c.tex ? c.tex : atlas_texture();
        if (!tex) continue;
        if (!upload_texture(*tex)) {
            static bool told;
            if (!told) told = true, d3d::logf("d3d12: ui: a UI texture could not be uploaded: its draws wait");
            return;
        }
    }

    ID3D12GraphicsCommandList* l = d3d::cmd();
    if (!l) return;
    const uint64_t vb_bytes = (uint64_t)frame.VtxBuffer.Size * sizeof(Vertex);
    const uint64_t ib_bytes = (uint64_t)frame.IdxBuffer.Size * 4;
    ID3D12Resource* vb = nullptr;
    ID3D12Resource* ib = nullptr;
    uint64_t vb_at = 0, ib_at = 0;
    uint8_t* vp = d3d::ring_upload(vb_bytes, 256, &vb, &vb_at);
    uint8_t* ip = vp ? d3d::ring_upload(ib_bytes, 256, &ib, &ib_at) : nullptr;
    if (!vp || !ip) {
        static bool told;
        if (!told) told = true, d3d::logf("d3d12: ui: no room in the upload ring for the UI's vertices");
        return;
    }
    memcpy(vp, frame.VtxBuffer.v.data(), (size_t)vb_bytes);
    memcpy(ip, frame.IdxBuffer.v.data(), (size_t)ib_bytes);
    l = d3d::cmd();
    if (!l) return;

    Pso* pso = pso_for(format);
    if (!pso || !pso->normal) return;

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = buffer;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    l->ResourceBarrier(1, &b);

    l->SetDescriptorHeaps(1, &heap);
    l->SetGraphicsRootSignature(root);
    l->OMSetRenderTargets(1, &view, FALSE, nullptr);
    const D3D12_VIEWPORT vpt{0, 0, (float)w, (float)h, 0, 1};
    l->RSSetViewports(1, &vpt);
    const D3D12_VERTEX_BUFFER_VIEW vbv{vb->GetGPUVirtualAddress() + vb_at, (UINT)vb_bytes, (UINT)sizeof(Vertex)};
    const D3D12_INDEX_BUFFER_VIEW ibv{ib->GetGPUVirtualAddress() + ib_at, (UINT)ib_bytes, DXGI_FORMAT_R32_UINT};
    l->IASetVertexBuffers(0, 1, &vbv);
    l->IASetIndexBuffer(&ibv);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const float xform[4] = {2.0f / (float)w, -2.0f / (float)h, -1.0f, 1.0f};
    l->SetGraphicsRoot32BitConstants(0, 4, xform, 0);
    const float white = d3d::hdr_white();   // (0: an SDR swapchain, the colours as they are)
    const float to[4] = {white, 0, 0, 0};
    l->SetGraphicsRoot32BitConstants(1, 4, to, 12);
    l->SetPipelineState(pso->normal);

    const D3D12_GPU_DESCRIPTOR_HANDLE first = d3d::gpu_start(heap);
    for (int i = 0; i < frame.CmdBuffer.Size; i++) {
        const Cmd& c = frame.CmdBuffer[i];
        if (!c.ElemCount) continue;
        const float x0 = std::max(c.ClipRect.x, 0.0f), y0 = std::max(c.ClipRect.y, 0.0f);
        const float x1 = std::min(c.ClipRect.z, (float)w), y1 = std::min(c.ClipRect.w, (float)h);
        if (x1 <= x0 || y1 <= y0) continue;
        const D3D12_RECT sc{(LONG)x0, (LONG)y0, (LONG)x1, (LONG)y1};
        l->RSSetScissorRects(1, &sc);
        if (c.gradient >= 0) {
            if (!pso->gradient) continue;
            l->SetPipelineState(pso->gradient);
            float p[12];
            gradient_values(frame.Gradients[c.gradient], p, white > 0 ? 1.0f / 1023.0f : 1.0f / 255.0f);
            l->SetGraphicsRoot32BitConstants(1, 12, p, 0);
            l->DrawIndexedInstanced(c.ElemCount, 1, c.IdxOffset, 0, 0);
            l->SetPipelineState(pso->normal);
            continue;
        }
        Texture* tex = c.tex ? c.tex : atlas_texture();
        if (!tex || tex->slot == ~0u) continue;
        D3D12_GPU_DESCRIPTOR_HANDLE at = first;
        at.ptr += (UINT64)tex->slot * heap_step;
        l->SetGraphicsRootDescriptorTable(2, at);
        l->DrawIndexedInstanced(c.ElemCount, 1, c.IdxOffset, 0, 0);
    }

    b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    l->ResourceBarrier(1, &b);
    d3d::list_state_lost();
}

} // namespace mkwvk::ui

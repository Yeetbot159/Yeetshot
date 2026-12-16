#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "spirv_to_dxil.h"

using Microsoft::WRL::ComPtr;

static constexpr UINT kSize = 64;
static constexpr UINT kPixels = kSize * kSize;
static constexpr UINT kTriangles = 3;
static constexpr UINT kRecordBytes = 64;
static constexpr UINT kColorBytes = 16;

static bool warp = false;
static HMODULE mesa;
using Convert = bool (*)(const uint32_t*, size_t, struct dxil_spirv_specialization*, unsigned, dxil_spirv_shader_stage,
                         const char*, enum dxil_validator_version, const struct dxil_spirv_debug_options*,
                         const struct dxil_spirv_runtime_conf*, const struct dxil_spirv_logger*, struct dxil_spirv_object*);
using FreeObject = void (*)(struct dxil_spirv_object*);
static Convert convert_fn;
static FreeObject free_fn;

static void fail(const char* what, HRESULT hr) {
    std::printf("%s failed: 0x%08lx\n", what, (unsigned long)hr);
    std::exit(1);
}

static std::vector<uint8_t> make_dxil(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        std::printf("cannot read %s\n", path);
        std::exit(1);
    }
    f.seekg(0, std::ios::end);
    const size_t n = (size_t)f.tellg();
    f.seekg(0, std::ios::beg);
    std::vector<uint32_t> words(n / 4);
    f.read((char*)words.data(), (std::streamsize)words.size() * 4);
    dxil_spirv_runtime_conf conf{};
    conf.runtime_data_cbv = {30, 0};
    conf.push_constant_cbv = {30, 0};
    conf.workgroup_id_mode = DXIL_SPIRV_SYSVAL_TYPE_NATIVE;
    conf.shader_model_max = SHADER_MODEL_6_6;
    std::string log;
    dxil_spirv_logger logger{&log, [](void* p, const char* s) { *(std::string*)p += s; }};
    dxil_spirv_debug_options dbg{};
    dxil_spirv_object obj{};
    if (!convert_fn(words.data(), words.size(), nullptr, 0, DXIL_SPIRV_SHADER_COMPUTE, "main", NO_DXIL_VALIDATION, &dbg,
                    &conf, &logger, &obj)) {
        std::printf("spirv_to_dxil(%s) failed: %s\n", path, log.c_str());
        std::exit(1);
    }
    std::vector<uint8_t> out((uint8_t*)obj.binary.buffer, (uint8_t*)obj.binary.buffer + obj.binary.size);
    free_fn(&obj);
    if (out.size() >= 20) std::memset(out.data() + 4, 1, 16);
    return out;
}

static ComPtr<ID3D12PipelineState> make_pipeline(ID3D12Device* device, ID3D12RootSignature* root,
                                                 const std::vector<uint8_t>& dxil) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root;
    pso.CS = {dxil.data(), dxil.size()};
    ComPtr<ID3D12PipelineState> out;
    if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&out)))) fail("CreateComputePipelineState", E_FAIL);
    return out;
}

struct Vertex {
    float x, y, z, w;
    float r, g, b, a;
    float u, v, pad0, pad1;
};

static const Vertex kBaseVertices[3][3] = {
    {{-1.8f, -1.6f, 0.4f, 2.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f},
     {0.0375f, -0.6f, 0.3f, 0.75f, 0.0f, 1.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f},
     {-0.9f, 1.6f, 0.6f, 2.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0.0f}},
    {{0.0f, -1.275f, 0.75f, 1.5f, 0.25f, 0.5f, 0.75f, 0.75f, 0.0f, 1.0f, 0.0f, 0.0f},
     {1.9f, -1.7f, 0.2f, 2.0f, 0.75f, 0.25f, 0.5f, 0.75f, 1.0f, 0.0f, 0.0f, 0.0f},
     {0.9f, 1.7f, 1.2f, 2.0f, 0.5f, 0.75f, 0.25f, 0.75f, 1.0f, 1.0f, 0.0f, 0.0f}},
    {{-1.5f, -1.2f, -0.5f, 2.0f, 0.9f, 0.9f, 0.2f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f},
     {0.5f, -1.0f, 0.4f, 1.0f, 0.2f, 0.9f, 0.9f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f},
     {0.0f, 1.0f, 0.5f, 1.0f, 0.9f, 0.2f, 0.9f, 0.5f, 0.0f, 1.0f, 0.0f, 0.0f}},
};

static void edge_weights(float ax, float ay, float bx, float by, float cx, float cy, float px, float py, float& w0,
                         float& w1, float& w2, float& area) {
    auto edge = [](float x0, float y0, float x1, float y1, float x2, float y2) {
        return (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    };
    area = edge(ax, ay, bx, by, cx, cy);
    w0 = edge(bx, by, cx, cy, px, py);
    w1 = edge(cx, cy, ax, ay, px, py);
    w2 = edge(ax, ay, bx, by, px, py);
}

struct ClipTri {
    Vertex v[3];
};

static std::vector<ClipTri> clip_triangles(const Vertex tri[3]) {
    const float planes[6][4] = {{1, 0, 0, 1}, {-1, 0, 0, 1}, {0, 1, 0, 1},
                                {0, -1, 0, 1}, {0, 0, 1, 0}, {0, 0, -1, 1}};
    Vertex poly[16], next[16];
    for (int i = 0; i < 3; ++i) poly[i] = tri[i];
    int n = 3;
    for (const auto& pl : planes) {
        int m = 0;
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            const float di = pl[0] * poly[i].x + pl[1] * poly[i].y + pl[2] * poly[i].z + pl[3] * poly[i].w;
            const float dj = pl[0] * poly[j].x + pl[1] * poly[j].y + pl[2] * poly[j].z + pl[3] * poly[j].w;
            const bool in_i = di >= 0.0f;
            const bool in_j = dj >= 0.0f;
            if (in_i) next[m++] = poly[i];
            if (in_i != in_j) {
                const float t = di / (di - dj);
                const Vertex& a = poly[i];
                const Vertex& b = poly[j];
                Vertex v{};
                v.x = a.x + (b.x - a.x) * t;
                v.y = a.y + (b.y - a.y) * t;
                v.z = a.z + (b.z - a.z) * t;
                v.w = a.w + (b.w - a.w) * t;
                v.r = a.r + (b.r - a.r) * t;
                v.g = a.g + (b.g - a.g) * t;
                v.b = a.b + (b.b - a.b) * t;
                v.a = a.a + (b.a - a.a) * t;
                v.u = a.u + (b.u - a.u) * t;
                v.v = a.v + (b.v - a.v) * t;
                next[m++] = v;
            }
        }
        n = m;
        for (int i = 0; i < n; ++i) poly[i] = next[i];
        if (n == 0) break;
    }
    std::vector<ClipTri> out;
    for (int k = 1; k + 1 < n; ++k) {
        ClipTri t{};
        t.v[0] = poly[0];
        t.v[1] = poly[k];
        t.v[2] = poly[k + 1];
        out.push_back(t);
    }
    return out;
}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--warp")) warp = true;

    mesa = LoadLibraryA("spirv_to_dxil.dll");
    if (!mesa) fail("LoadLibrary(spirv_to_dxil.dll)", HRESULT_FROM_WIN32(GetLastError()));
    convert_fn = (Convert)(void*)GetProcAddress(mesa, "spirv_to_dxil");
    free_fn = (FreeObject)(void*)GetProcAddress(mesa, "spirv_to_dxil_free");
    if (!convert_fn || !free_fn) fail("GetProcAddress(spirv_to_dxil)", E_FAIL);
    const std::vector<uint8_t> raster_dxil = make_dxil("raster.spv");
    const std::vector<uint8_t> shade_dxil = make_dxil("shade.spv");
    const std::vector<uint8_t> resolve_dxil = make_dxil("resolve.spv");
    const std::vector<uint8_t> vertex_dxil = make_dxil("vertex.spv");

    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) fail("CreateDXGIFactory1", E_FAIL);
    ComPtr<IDXGIAdapter1> adapter;
    if (warp && FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) fail("EnumWarpAdapter", E_FAIL);
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
        fail("D3D12CreateDevice", E_FAIL);
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
    D3D12_FEATURE_DATA_SHADER_MODEL sm{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof o1);
    sm.HighestShaderModel = D3D_SHADER_MODEL_6_6;
    device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm);
    std::printf("device: wave %u..%u, shader model 6.%u, warp %d\n", o1.WaveLaneCountMin, o1.WaveLaneCountMax,
                (unsigned)sm.HighestShaderModel - (unsigned)D3D_SHADER_MODEL_6_0, (int)warp);

    D3D12_DESCRIPTOR_RANGE1 range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 5;
    range.BaseShaderRegister = 0;
    range.RegisterSpace = 2;
    range.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    D3D12_ROOT_PARAMETER1 runtime{};
    runtime.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    runtime.Constants.ShaderRegister = 0;
    runtime.Constants.RegisterSpace = 30;
    runtime.Constants.Num32BitValues = 12;
    runtime.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_PARAMETER1 table{};
    table.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    table.DescriptorTable.NumDescriptorRanges = 1;
    table.DescriptorTable.pDescriptorRanges = &range;
    table.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_DESCRIPTOR_RANGE1 srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 1;
    srv_range.BaseShaderRegister = 0;
    srv_range.RegisterSpace = 1;
    srv_range.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    D3D12_ROOT_PARAMETER1 srv_table{};
    srv_table.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    srv_table.DescriptorTable.NumDescriptorRanges = 1;
    srv_table.DescriptorTable.pDescriptorRanges = &srv_range;
    srv_table.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_PARAMETER1 params[] = {runtime, table, srv_table};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    sampler.MinLOD = 0.0f;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.RegisterSpace = 1;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs{};
    rs.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    rs.Desc_1_1.NumParameters = 3;
    rs.Desc_1_1.pParameters = params;
    rs.Desc_1_1.NumStaticSamplers = 1;
    rs.Desc_1_1.pStaticSamplers = &sampler;
    rs.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
    ComPtr<ID3DBlob> rs_blob, rs_error;
    if (FAILED(D3D12SerializeVersionedRootSignature(&rs, &rs_blob, &rs_error))) {
        if (rs_error) std::printf("root signature: %s\n", (const char*)rs_error->GetBufferPointer());
        fail("D3D12SerializeVersionedRootSignature", E_FAIL);
    }
    ComPtr<ID3D12RootSignature> root;
    if (FAILED(device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(),
                                           IID_PPV_ARGS(&root))))
        fail("CreateRootSignature", E_FAIL);
    const ComPtr<ID3D12PipelineState> raster = make_pipeline(device.Get(), root.Get(), raster_dxil);
    const ComPtr<ID3D12PipelineState> shade = make_pipeline(device.Get(), root.Get(), shade_dxil);
    const ComPtr<ID3D12PipelineState> resolve = make_pipeline(device.Get(), root.Get(), resolve_dxil);
    const ComPtr<ID3D12PipelineState> vertex = make_pipeline(device.Get(), root.Get(), vertex_dxil);

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) fail("CreateCommandQueue", E_FAIL);
    ComPtr<ID3D12CommandAllocator> allocator;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
        fail("CreateCommandAllocator", E_FAIL);
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), raster.Get(),
                                         IID_PPV_ARGS(&list))))
        fail("CreateCommandList", E_FAIL);

    const UINT64 record_bytes = (UINT64)kTriangles * kPixels * kRecordBytes;
    const UINT64 color_bytes = (UINT64)kTriangles * kPixels * kColorBytes;
    const UINT64 final_bytes = (UINT64)kPixels * kColorBytes;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto make_buffer = [&](UINT64 bytes, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = bytes;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        d.Flags = flags;
        ComPtr<ID3D12Resource> r;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r))))
            fail("CreateCommittedResource", E_FAIL);
        return r;
    };
    ComPtr<ID3D12Resource> records =
        make_buffer(record_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ComPtr<ID3D12Resource> colors =
        make_buffer(color_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ComPtr<ID3D12Resource> final_color =
        make_buffer(final_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const UINT64 vertex_bytes = (UINT64)9 * sizeof(Vertex);
    ComPtr<ID3D12Resource> vertices_in =
        make_buffer(vertex_bytes, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ComPtr<ID3D12Resource> vertices_out =
        make_buffer(vertex_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC vertex_upload_desc{};
    vertex_upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    vertex_upload_desc.Width = vertex_bytes;
    vertex_upload_desc.Height = 1;
    vertex_upload_desc.DepthOrArraySize = 1;
    vertex_upload_desc.MipLevels = 1;
    vertex_upload_desc.SampleDesc.Count = 1;
    vertex_upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> vertex_upload;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &vertex_upload_desc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&vertex_upload))))
        fail("CreateCommittedResource(vertex upload)", E_FAIL);
    Vertex* vertex_upload_bytes = nullptr;
    if (FAILED(vertex_upload->Map(0, nullptr, (void**)&vertex_upload_bytes))) fail("Map(vertex upload)", E_FAIL);
    std::memcpy(vertex_upload_bytes, kBaseVertices, vertex_bytes);
    vertex_upload->Unmap(0, nullptr);
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    auto make_readback = [&](UINT64 bytes) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = bytes;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> r;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST,
                                                   nullptr, IID_PPV_ARGS(&r))))
            fail("CreateCommittedResource(readback)", E_FAIL);
        return r;
    };
    ComPtr<ID3D12Resource> final_readback = make_readback(final_bytes);

    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 2;
    texture_desc.Height = 2;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    ComPtr<ID3D12Resource> texture;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture))))
        fail("CreateCommittedResource(texture)", E_FAIL);
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upload_desc{};
    upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload_desc.Width = 512;
    upload_desc.Height = 1;
    upload_desc.DepthOrArraySize = 1;
    upload_desc.MipLevels = 1;
    upload_desc.SampleDesc.Count = 1;
    upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> texture_upload;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &upload_desc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&texture_upload))))
        fail("CreateCommittedResource(texture upload)", E_FAIL);
    uint8_t* upload_bytes = nullptr;
    if (FAILED(texture_upload->Map(0, nullptr, (void**)&upload_bytes))) fail("Map(texture upload)", E_FAIL);
    std::memset(upload_bytes, 0, 512);
    const uint8_t texels[2][2][4] = {
        {{255, 0, 0, 255}, {0, 255, 0, 255}},
        {{0, 0, 255, 255}, {255, 255, 0, 255}},
    };
    for (UINT y = 0; y < 2; ++y)
        for (UINT x = 0; x < 2; ++x)
            std::memcpy(upload_bytes + y * 256 + x * 4, texels[y][x], 4);
    texture_upload->Unmap(0, nullptr);

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 6;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) fail("CreateDescriptorHeap", E_FAIL);
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < 5; ++i) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        ID3D12Resource* target = i == 0   ? records.Get()
                                 : i == 1 ? colors.Get()
                                 : i == 2 ? final_color.Get()
                                 : i == 3 ? vertices_out.Get()
                                          : vertices_in.Get();
        const UINT64 bytes = i == 0 ? record_bytes : i == 1 ? color_bytes : i == 2 ? final_bytes : vertex_bytes;
        u.Buffer.NumElements = (UINT)(bytes / 4);
        device->CreateUnorderedAccessView(target, nullptr, &u, cpu);
        cpu.ptr += step;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(texture.Get(), &sv, cpu);

    D3D12_TEXTURE_COPY_LOCATION copy_dst{};
    copy_dst.pResource = texture.Get();
    copy_dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    copy_dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION copy_src{};
    copy_src.pResource = texture_upload.Get();
    copy_src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    copy_src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    copy_src.PlacedFootprint.Footprint.Width = 2;
    copy_src.PlacedFootprint.Footprint.Height = 2;
    copy_src.PlacedFootprint.Footprint.Depth = 1;
    copy_src.PlacedFootprint.Footprint.RowPitch = 256;
    list->CopyTextureRegion(&copy_dst, 0, 0, 0, &copy_src, nullptr);
    D3D12_RESOURCE_BARRIER texture_barrier{};
    texture_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    texture_barrier.Transition.pResource = texture.Get();
    texture_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    texture_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    texture_barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &texture_barrier);

    list->CopyBufferRegion(vertices_in.Get(), 0, vertex_upload.Get(), 0, vertex_bytes);
    D3D12_RESOURCE_BARRIER vertex_in_barrier{};
    vertex_in_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    vertex_in_barrier.Transition.pResource = vertices_in.Get();
    vertex_in_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    vertex_in_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    vertex_in_barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &vertex_in_barrier);

    list->SetComputeRootSignature(root.Get());
    list->SetDescriptorHeaps(1, heap.GetAddressOf());
    dxil_spirv_compute_runtime_data rt{};
    rt.group_count_x = kSize / 8;
    rt.group_count_y = kSize / 4;
    rt.group_count_z = kTriangles;
    uint32_t runtime_words[12]{};
    std::memcpy(runtime_words, &rt, sizeof rt);
    list->SetComputeRoot32BitConstants(0, 12, runtime_words, 0);
    list->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    D3D12_GPU_DESCRIPTOR_HANDLE srv_table_gpu = heap->GetGPUDescriptorHandleForHeapStart();
    srv_table_gpu.ptr += 5 * step;
    list->SetComputeRootDescriptorTable(2, srv_table_gpu);
    list->SetPipelineState(vertex.Get());
    list->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER vertex_barrier{};
    vertex_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    vertex_barrier.UAV.pResource = vertices_out.Get();
    list->ResourceBarrier(1, &vertex_barrier);
    list->SetPipelineState(raster.Get());
    list->Dispatch(kSize / 8, kSize / 4, kTriangles);
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uav.UAV.pResource = records.Get();
    list->ResourceBarrier(1, &uav);
    list->SetPipelineState(shade.Get());
    list->Dispatch(kSize / 8, kSize / 4, kTriangles);
    D3D12_RESOURCE_BARRIER uav_shaded{};
    uav_shaded.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uav_shaded.UAV.pResource = colors.Get();
    list->ResourceBarrier(1, &uav_shaded);
    rt.group_count_z = 1;
    std::memcpy(runtime_words, &rt, sizeof rt);
    list->SetComputeRoot32BitConstants(0, 12, runtime_words, 0);
    list->SetPipelineState(resolve.Get());
    list->Dispatch(kSize / 8, kSize / 4, 1);
    D3D12_RESOURCE_BARRIER to_copy{};
    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_copy.Transition.pResource = final_color.Get();
    to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &to_copy);
    list->CopyBufferRegion(final_readback.Get(), 0, final_color.Get(), 0, final_bytes);
    list->Close();

    ComPtr<ID3D12Fence> fence;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) fail("CreateFence", E_FAIL);
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    HANDLE event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1);
    fence->SetEventOnCompletion(1, event);
    if (WaitForSingleObject(event, 10000) != WAIT_OBJECT_0) {
        std::printf("fence wait failed\n");
        return 1;
    }
    CloseHandle(event);
    const HRESULT removed = device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        std::printf("device removed: 0x%08lx\n", (unsigned long)removed);
        return 1;
    }

    float* got = nullptr;
    const D3D12_RANGE read_range{0, final_bytes};
    if (FAILED(final_readback->Map(0, &read_range, (void**)&got))) fail("Map(readback)", E_FAIL);

    Vertex vertices[kTriangles][3];
    for (UINT tri = 0; tri < kTriangles; ++tri)
        for (UINT i = 0; i < 3; ++i) {
            vertices[tri][i] = kBaseVertices[tri][i];
            vertices[tri][i].x *= 0.75f;
            vertices[tri][i].y *= 0.75f;
        }
    std::vector<ClipTri> clipped[kTriangles];
    for (UINT tri = 0; tri < kTriangles; ++tri) clipped[tri] = clip_triangles(vertices[tri]);
    float shaded[kTriangles][kPixels][4]{};
    float uvs[kTriangles][kPixels][2]{};
    float duvdxs[kTriangles][kPixels][2]{};
    float duvdys[kTriangles][kPixels][2]{};
    float depths[kTriangles][kPixels]{};
    bool valids[kTriangles][kPixels]{};
    for (UINT tri = 0; tri < kTriangles; ++tri) {
        for (UINT tile_y = 0; tile_y < kSize / 4; ++tile_y) {
            for (UINT tile_x = 0; tile_x < kSize / 8; ++tile_x) {
                uint32_t mask = 0;
                bool tile_valid[32]{};
                for (UINT lane = 0; lane < 32; ++lane) {
                    const UINT px = tile_x * 8 + (lane & 7);
                    const UINT py = tile_y * 4 + (lane >> 3);
                    const float p[2] = {((float)px + 0.5f) / 64.0f * 2.0f - 1.0f,
                                        ((float)py + 0.5f) / 64.0f * 2.0f - 1.0f};
                    bool inside = false;
                    float depth = 1.0f;
                    float color[4] = {0, 0, 0, 0};
                    float uvout[2] = {0, 0};
                    float duvdxout[2] = {0, 0};
                    float duvdyout[2] = {0, 0};
                    for (const ClipTri& ct : clipped[tri]) {
                        float nx[3], ny[3], nz[3], invw[3];
                        for (int v = 0; v < 3; ++v) {
                            nx[v] = ct.v[v].x / ct.v[v].w;
                            ny[v] = ct.v[v].y / ct.v[v].w;
                            nz[v] = ct.v[v].z / ct.v[v].w;
                            invw[v] = 1.0f / ct.v[v].w;
                        }
                        float w0, w1, w2, area;
                        edge_weights(nx[0], ny[0], nx[1], ny[1], nx[2], ny[2], p[0], p[1], w0, w1, w2, area);
                        if (area == 0.0f) continue;
                        const bool in = area > 0.0f ? w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f
                                                    : w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f;
                        if (!in) continue;
                        inside = true;
                        const float b0 = w0 / area, b1 = w1 / area, b2 = w2 / area;
                        const float invsum = b0 * invw[0] + b1 * invw[1] + b2 * invw[2];
                        color[0] = (b0 * ct.v[0].r * invw[0] + b1 * ct.v[1].r * invw[1] + b2 * ct.v[2].r * invw[2]) / invsum;
                        color[1] = (b0 * ct.v[0].g * invw[0] + b1 * ct.v[1].g * invw[1] + b2 * ct.v[2].g * invw[2]) / invsum;
                        color[2] = (b0 * ct.v[0].b * invw[0] + b1 * ct.v[1].b * invw[1] + b2 * ct.v[2].b * invw[2]) / invsum;
                        color[3] = (b0 * ct.v[0].a * invw[0] + b1 * ct.v[1].a * invw[1] + b2 * ct.v[2].a * invw[2]) / invsum;
                        const float uv_n0 = b0 * ct.v[0].u * invw[0] + b1 * ct.v[1].u * invw[1] + b2 * ct.v[2].u * invw[2];
                        const float uv_n1 = b0 * ct.v[0].v * invw[0] + b1 * ct.v[1].v * invw[1] + b2 * ct.v[2].v * invw[2];
                        uvout[0] = uv_n0 / invsum;
                        uvout[1] = uv_n1 / invsum;
                        const float db0dx = (ny[1] - ny[2]) / area, db1dx = (ny[2] - ny[0]) / area;
                        const float db2dx = (ny[0] - ny[1]) / area;
                        const float db0dy = (nx[2] - nx[1]) / area, db1dy = (nx[0] - nx[2]) / area;
                        const float db2dy = (nx[1] - nx[0]) / area;
                        const float d_ddx = db0dx * invw[0] + db1dx * invw[1] + db2dx * invw[2];
                        const float d_ddy = db0dy * invw[0] + db1dy * invw[1] + db2dy * invw[2];
                        const float d_nx0 = db0dx * ct.v[0].u * invw[0] + db1dx * ct.v[1].u * invw[1] +
                                            db2dx * ct.v[2].u * invw[2];
                        const float d_nx1 = db0dx * ct.v[0].v * invw[0] + db1dx * ct.v[1].v * invw[1] +
                                            db2dx * ct.v[2].v * invw[2];
                        const float d_ny0 = db0dy * ct.v[0].u * invw[0] + db1dy * ct.v[1].u * invw[1] +
                                            db2dy * ct.v[2].u * invw[2];
                        const float d_ny1 = db0dy * ct.v[0].v * invw[0] + db1dy * ct.v[1].v * invw[1] +
                                            db2dy * ct.v[2].v * invw[2];
                        duvdxout[0] = (d_nx0 * invsum - uv_n0 * d_ddx) / (invsum * invsum);
                        duvdxout[1] = (d_nx1 * invsum - uv_n1 * d_ddx) / (invsum * invsum);
                        duvdyout[0] = (d_ny0 * invsum - uv_n0 * d_ddy) / (invsum * invsum);
                        duvdyout[1] = (d_ny1 * invsum - uv_n1 * d_ddy) / (invsum * invsum);
                        depth = b0 * nz[0] + b1 * nz[1] + b2 * nz[2];
                    }
                    tile_valid[lane] = inside;
                    if (inside) mask |= 1u << lane;
                    const UINT index = tri * kPixels + py * kSize + px;
                    valids[tri][py * kSize + px] = inside;
                    depths[tri][py * kSize + px] = inside ? depth : 1.0f;
                    for (int c = 0; c < 4; ++c) shaded[tri][py * kSize + px][c] = inside ? color[c] : 0.0f;
                    uvs[tri][py * kSize + px][0] = inside ? uvout[0] : 0.0f;
                    uvs[tri][py * kSize + px][1] = inside ? uvout[1] : 0.0f;
                    duvdxs[tri][py * kSize + px][0] = inside ? duvdxout[0] : 0.0f;
                    duvdxs[tri][py * kSize + px][1] = inside ? duvdxout[1] : 0.0f;
                    duvdys[tri][py * kSize + px][0] = inside ? duvdyout[0] : 0.0f;
                    duvdys[tri][py * kSize + px][1] = inside ? duvdyout[1] : 0.0f;
                }
                for (UINT lane = 0; lane < 32; ++lane) {
                    if (!tile_valid[lane]) continue;
                    const UINT px = tile_x * 8 + (lane & 7);
                    const UINT py = tile_y * 4 + (lane >> 3);
                    const UINT src = (lane + 17u) & 31u;
                    const uint32_t shuffled = src * 7u + (tile_valid[src] ? 3u : 0u);
                    shaded[tri][py * kSize + px][0] += (float)(mask & 0xffu) / 255.0f;
                    shaded[tri][py * kSize + px][1] += (float)((mask >> 8u) & 0xffu) / 255.0f;
                    shaded[tri][py * kSize + px][2] += (float)(shuffled & 0xffu) / 255.0f;
                    const float u = uvs[tri][py * kSize + px][0];
                    const float v = uvs[tri][py * kSize + px][1];
                    const UINT tx = u < 0.5f ? 0u : 1u;
                    const UINT ty = v < 0.5f ? 0u : 1u;
                    shaded[tri][py * kSize + px][0] += (float)texels[ty][tx][0] / 255.0f * 0.25f;
                    shaded[tri][py * kSize + px][1] += (float)texels[ty][tx][1] / 255.0f * 0.25f;
                    shaded[tri][py * kSize + px][2] += (float)texels[ty][tx][2] / 255.0f * 0.25f;
                    shaded[tri][py * kSize + px][0] += duvdxs[tri][py * kSize + px][0] * 0.1f;
                    shaded[tri][py * kSize + px][1] += duvdxs[tri][py * kSize + px][1] * 0.1f;
                    shaded[tri][py * kSize + px][2] += duvdys[tri][py * kSize + px][0] * 0.1f;
                }
            }
        }
    }
    int bad = 0;
    for (UINT py = 0; py < kSize; ++py) {
        for (UINT px = 0; px < kSize; ++px) {
            float out[4] = {0.1f, 0.2f, 0.3f, 1.0f};
            float depth = 1.0f;
            for (UINT tri = 0; tri < kTriangles; ++tri) {
                if (!valids[tri][py * kSize + px] || !(depths[tri][py * kSize + px] < depth)) continue;
                const float c[4] = {shaded[tri][py * kSize + px][0], shaded[tri][py * kSize + px][1],
                                    shaded[tri][py * kSize + px][2], shaded[tri][py * kSize + px][3]};
                for (int k = 0; k < 3; ++k) out[k] = c[k] * c[3] + out[k] * (1.0f - c[3]);
                out[3] = c[3] + out[3] * (1.0f - c[3]);
                depth = depths[tri][py * kSize + px];
            }
            for (int k = 0; k < 4; ++k) {
                const float have = got[((size_t)py * kSize + px) * 4 + k];
                if (std::fabs(have - out[k]) > 1e-4f) {
                    if (bad++ < 8)
                        std::printf("mismatch at %u,%u c%d: got %.6f want %.6f\n", px, py, k, have, out[k]);
                }
            }
        }
    }
    final_readback->Unmap(0, nullptr);
    std::printf("%s: %d differences\n", bad ? "FAIL" : "OK", bad);
    return bad ? 1 : 0;
}

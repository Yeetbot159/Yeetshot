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

static void fail(const char* what, HRESULT hr) {
    std::printf("%s failed: 0x%08lx\n", what, (unsigned long)hr);
    std::exit(1);
}

static std::vector<uint32_t> read_words(const char* path) {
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
    return words;
}

static bool warp = false;

static void dump_debug(ID3D12Device* device) {
    ComPtr<ID3D12InfoQueue> queue;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&queue)))) return;
    const UINT64 count = queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        if (FAILED(queue->GetMessage(i, nullptr, &size)) || !size) continue;
        std::vector<uint8_t> bytes(size);
        auto* message = (D3D12_MESSAGE*)bytes.data();
        if (FAILED(queue->GetMessage(i, message, &size))) continue;
        std::printf("d3d12 debug: %s\n", message->pDescription ? message->pDescription : "");
    }
}

static const uint8_t* dxil_part(const std::vector<uint8_t>& c, const char fourcc[4], uint32_t* size) {
    if (c.size() < 32 || std::memcmp(c.data(), "DXBC", 4)) return nullptr;
    uint32_t parts;
    std::memcpy(&parts, c.data() + 28, 4);
    for (uint32_t i = 0; i < parts && 32 + 4 * (i + 1) <= c.size(); i++) {
        uint32_t at;
        std::memcpy(&at, c.data() + 32 + 4 * i, 4);
        if ((uint64_t)at + 8 > c.size()) continue;
        uint32_t n;
        std::memcpy(&n, c.data() + at + 4, 4);
        if ((uint64_t)at + 8 + n > c.size()) continue;
        if (!std::memcmp(c.data() + at, fourcc, 4)) return *size = n, c.data() + at + 8;
    }
    return nullptr;
}

static void print_resources(const std::vector<uint8_t>& c) {
    uint32_t n = 0;
    const uint8_t* p = dxil_part(c, "PSV0", &n);
    if (!p || n < 4) {
        std::puts("no PSV0");
        return;
    }
    uint32_t info_size, at = 0;
    std::memcpy(&info_size, p, 4);
    at = 4 + info_size;
    if (at + 4 > n) return;
    uint32_t count;
    std::memcpy(&count, p + at, 4);
    at += 4;
    if (count && at + 4 <= n) {
        uint32_t stride;
        std::memcpy(&stride, p + at, 4);
        at += 4;
        for (uint32_t i = 0; i < count && stride >= 16 && at + stride <= n; i++, at += stride) {
            uint32_t f[4];
            std::memcpy(f, p + at, 16);
            std::printf("  resource type %u space %u reg %u..%u\n", f[0], f[1], f[2], f[3]);
        }
    }
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::puts("compute raster test: start");
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--warp")) warp = true;
    const std::vector<uint32_t> spv = read_words("shader.spv");

    HMODULE mesa = LoadLibraryA("spirv_to_dxil.dll");
    if (!mesa) fail("LoadLibrary(spirv_to_dxil.dll)", HRESULT_FROM_WIN32(GetLastError()));
    using Convert = bool (*)(const uint32_t*, size_t, struct dxil_spirv_specialization*, unsigned, dxil_spirv_shader_stage,
                             const char*, enum dxil_validator_version, const struct dxil_spirv_debug_options*,
                             const struct dxil_spirv_runtime_conf*, const struct dxil_spirv_logger*, struct dxil_spirv_object*);
    using Free = void (*)(struct dxil_spirv_object*);
    const auto convert = (Convert)(void*)GetProcAddress(mesa, "spirv_to_dxil");
    const auto free_object = (Free)(void*)GetProcAddress(mesa, "spirv_to_dxil_free");
    if (!convert || !free_object) fail("GetProcAddress(spirv_to_dxil)", E_FAIL);

    dxil_spirv_runtime_conf conf{};
    conf.runtime_data_cbv = {30, 0};
    conf.push_constant_cbv = {30, 0};
    conf.workgroup_id_mode = DXIL_SPIRV_SYSVAL_TYPE_NATIVE;
    conf.shader_model_max = SHADER_MODEL_6_6;
    std::string log;
    dxil_spirv_logger logger{&log, [](void* p, const char* s) { *(std::string*)p += s; }};
    dxil_spirv_object obj{};
    dxil_spirv_debug_options dbg{};
    if (!convert(spv.data(), spv.size(), nullptr, 0, DXIL_SPIRV_SHADER_COMPUTE, "main", NO_DXIL_VALIDATION, &dbg, &conf,
                 &logger, &obj)) {
        std::printf("spirv_to_dxil failed: %s\n", log.c_str());
        return 1;
    }
    std::vector<uint8_t> dxil((uint8_t*)obj.binary.buffer, (uint8_t*)obj.binary.buffer + obj.binary.size);
    const bool runtime_data = obj.metadata.requires_runtime_data;
    free_object(&obj);
    std::printf("converted %zu bytes, runtime data %d\n", dxil.size(), (int)runtime_data);
    print_resources(dxil);
    // (the OS runtime's unvalidated-shader bypass value, the one D3D12's no-validation DXIL takes)
    if (dxil.size() >= 20) std::memset(dxil.data() + 4, 1, 16);

    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) fail("CreateDXGIFactory1", E_FAIL);
    ComPtr<ID3D12Debug> debug;
    const HRESULT debug_hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
    std::printf("debug layer: %s (0x%08lx)\n", SUCCEEDED(debug_hr) ? "available" : "not available", (unsigned long)debug_hr);
    if (SUCCEEDED(debug_hr)) debug->EnableDebugLayer();
    ComPtr<IDXGIAdapter1> adapter;
    if (warp) {
        HRESULT hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
        if (FAILED(hr)) fail("EnumWarpAdapter", hr);
    }
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
        fail("D3D12CreateDevice", E_FAIL);
    ComPtr<ID3D12Fence> early_fence;
    const HRESULT early_fence_hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&early_fence));
    std::printf("early CreateFence: 0x%08lx, removed reason 0x%08lx\n", (unsigned long)early_fence_hr,
                (unsigned long)device->GetDeviceRemovedReason());
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof o1);
    D3D12_FEATURE_DATA_SHADER_MODEL sm{};
    sm.HighestShaderModel = D3D_SHADER_MODEL_6_6;
    device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm);
    std::printf("device: wave %u..%u, shader model 6.%u, warp %d\n", o1.WaveLaneCountMin, o1.WaveLaneCountMax,
                (unsigned)sm.HighestShaderModel - (unsigned)D3D_SHADER_MODEL_6_0, (int)warp);

    D3D12_DESCRIPTOR_RANGE1 range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    range.BaseShaderRegister = 0;
    range.RegisterSpace = 2;
    range.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    D3D12_ROOT_PARAMETER1 runtime_param{};
    runtime_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    runtime_param.Constants.ShaderRegister = 0;
    runtime_param.Constants.RegisterSpace = 30;
    runtime_param.Constants.Num32BitValues = 12;
    runtime_param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_PARAMETER1 param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable.NumDescriptorRanges = 1;
    param.DescriptorTable.pDescriptorRanges = &range;
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_PARAMETER1 params[] = {runtime_param, param};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs{};
    rs.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    rs.Desc_1_1.NumParameters = 2;
    rs.Desc_1_1.pParameters = params;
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
    std::printf("after root signature object: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root.Get();
    pso.CS = {dxil.data(), dxil.size()};
    ComPtr<ID3D12PipelineState> pipeline;
    const HRESULT pso_hr = device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline));
    std::printf("after pipeline object: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    if (FAILED(pso_hr)) {
        dump_debug(device.Get());
        fail("CreateComputePipelineState", E_FAIL);
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) fail("CreateCommandQueue", E_FAIL);
    std::printf("after queue: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    ComPtr<ID3D12CommandAllocator> allocator;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
        fail("CreateCommandAllocator", E_FAIL);
    std::printf("after allocator: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(),
                                         IID_PPV_ARGS(&list))))
        fail("CreateCommandList", E_FAIL);
    std::printf("after command list: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = kPixels * 4;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ComPtr<ID3D12Resource> buffer;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                               nullptr, IID_PPV_ARGS(&buffer))))
        fail("CreateCommittedResource(buffer)", E_FAIL);
    std::printf("after buffer: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    bd.Flags = D3D12_RESOURCE_FLAG_NONE;
    ComPtr<ID3D12Resource> readback;
    if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&readback))))
        fail("CreateCommittedResource(readback)", E_FAIL);
    std::printf("after readback: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 1;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) fail("CreateDescriptorHeap", E_FAIL);
    std::printf("after heap: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = DXGI_FORMAT_R32_TYPELESS;
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = kPixels;
    uav.Buffer.StructureByteStride = 0;
    uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device->CreateUnorderedAccessView(buffer.Get(), nullptr, &uav, heap->GetCPUDescriptorHandleForHeapStart());
    std::printf("after UAV: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());

    D3D12_VIEWPORT vp{};
    list->SetComputeRootSignature(root.Get());
    std::printf("after root signature: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    list->SetDescriptorHeaps(1, heap.GetAddressOf());
    std::printf("after heaps: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    dxil_spirv_compute_runtime_data rt{};
    rt.group_count_x = kSize / 8;
    rt.group_count_y = kSize / 4;
    rt.group_count_z = 1;
    uint32_t runtime_words[12]{};
    std::memcpy(runtime_words, &rt, sizeof rt);
    list->SetComputeRoot32BitConstants(0, 12, runtime_words, 0);
    std::printf("after runtime constants: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    list->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    std::printf("after UAV table: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    list->SetPipelineState(pipeline.Get());
    std::printf("after pipeline: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    list->Dispatch(kSize / 8, kSize / 4, 1);
    std::printf("after dispatch: removed 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = buffer.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &barrier);
    list->CopyBufferRegion(readback.Get(), 0, buffer.Get(), 0, kPixels * 4);
    list->Close();
    ComPtr<ID3D12Fence> fence;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
        std::printf("device removed reason at fence: 0x%08lx\n", (unsigned long)device->GetDeviceRemovedReason());
        fail("CreateFence", E_FAIL);
    }
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);

    HANDLE event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1);
    fence->SetEventOnCompletion(1, event);
    const DWORD waited = WaitForSingleObject(event, 10000);
    CloseHandle(event);
    if (waited != WAIT_OBJECT_0) {
        std::printf("fence wait: %lu\n", (unsigned long)waited);
        return 1;
    }
    const HRESULT removed = device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        std::printf("device removed: 0x%08lx\n", (unsigned long)removed);
        return 1;
    }

    uint32_t* got = nullptr;
    const D3D12_RANGE range_read{0, kPixels * 4};
    if (FAILED(readback->Map(0, &range_read, (void**)&got))) fail("Map(readback)", E_FAIL);

    auto edge = [](float px, float py, float qx, float qy, float rx, float ry) {
        return (qx - px) * (ry - py) - (qy - py) * (rx - px);
    };
    int bad = 0;
    for (UINT gy = 0; gy < kSize; ++gy) {
        for (UINT gx = 0; gx < kSize; ++gx) {
            const UINT tile_x = gx / 8, tile_y = gy / 4;
            uint32_t mask = 0;
            for (UINT lane = 0; lane < 32; ++lane) {
                const float px = ((float)(tile_x * 8 + (lane & 7)) + 0.5f) / 64.0f * 2.0f - 1.0f;
                const float py = ((float)(tile_y * 4 + (lane >> 3)) + 0.5f) / 64.0f * 2.0f - 1.0f;
                const float w0 = edge(0.9f, -0.9f, 0.0f, 0.9f, px, py);
                const float w1 = edge(0.0f, 0.9f, -0.9f, -0.9f, px, py);
                const float w2 = edge(-0.9f, -0.9f, 0.9f, -0.9f, px, py);
                if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) mask |= 1u << lane;
            }
            const UINT lane = (gx & 7u) | ((gy & 3u) << 3u);
            const float px = ((float)gx + 0.5f) / 64.0f * 2.0f - 1.0f;
            const float py = ((float)gy + 0.5f) / 64.0f * 2.0f - 1.0f;
            const float w0 = edge(0.9f, -0.9f, 0.0f, 0.9f, px, py);
            const float w1 = edge(0.0f, 0.9f, -0.9f, -0.9f, px, py);
            const float w2 = edge(-0.9f, -0.9f, 0.9f, -0.9f, px, py);
            const bool inside = w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f;
            const uint32_t want = inside ? (mask | ((((lane + 17u) & 31u) * 3u + 1u) << 1)) : 0u;
            const uint32_t have = got[gy * kSize + gx];
            if (have != want) {
                if (bad++ < 8)
                    std::printf("mismatch at %u,%u: got %08x want %08x\n", gx, gy, have, want);
            }
        }
    }
    readback->Unmap(0, nullptr);
    std::printf("%s: %d of %u pixels differ\n", bad ? "FAIL" : "OK", bad, kPixels);
    return bad ? 1 : 0;
}

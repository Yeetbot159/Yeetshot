"""What the Direct3D 12 back end does where a console gives it less than a PC, run for real on Windows' own software device (WARP:
no GPU, game file or window). The renderer's code is cut from its sources: the root signatures (d3d_draw.cpp make_root), the memory
the CPU and the GPU share (shared_heap, without a GPU upload heap; d3d_memory.cpp copy_buffer), the guest pointers' table
(d3d_pointer_table.h), the shaders' hash (d3d_dxil_hash.h), Mesa's converter held to shader model 6.4, and the composition
swapchain's flags (d3d_present.cpp swap_flags). And Precompile's one trial of memory shared by a file mapping (d3d_share_trial.cpp), whose
lines are shown: what opens has to hold what both wrote. A compute shader follows guest pointers into three buffers; each word it wrote is
looked at. The device is asked for at feature level 11_0.

python -I -B tests/test_d3d12_warp.py --mingw <llvm-mingw> --directx <DirectX-Headers> --glslang <glslang.exe>   (Windows;
--compile-only elsewhere, or --wine <command> --d3d12 <vkd3d-proton's folder>: all but the trial and the swapchain, on Mesa's
software GPU)
"""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_SKIP = {"linux": "runs Windows' software Direct3D 12 device", "windows": "needs llvm-mingw, the DirectX headers and "
                "glslang: the Xbox release workflow runs it"}
ROOT = Path(__file__).resolve().parents[1]
MESA = ROOT / "third_party" / "mesa-spirv-to-dxil"

SHADER = """#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(local_size_x = 64) in;
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Word { uint v; };
layout(push_constant) uniform Push { uint64_t from, to, count; };
layout(set = 2, binding = 0, std430) buffer Bound { uint bound[]; };
void main() {
    const uint i = gl_GlobalInvocationID.x;
    const uint x = Word(from + i * 4).v;
    Word(to + i * 4).v = x * 3 + bound[i];
    bound[i] = x ^ 0xFFFFu;
    atomicAdd(Word(count).v, 1);
}
"""

PROGRAM = r"""
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#define NOMINMAX
#include <windows.h>
#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <dxguids/dxguids.h>   // (the interfaces' IDs for MinGW)
#include "d3d_block_target.h"
#include "d3d_pointer_table.h"
#include "d3d_dxil_hash.h"
#include "d3d_storetrial.h"
#include "spirv_to_dxil.h"
using namespace d3d;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define OK(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) { printf("line %d: %s: %#lx\n", __LINE__, #x, (unsigned long)hr_); exit(1); } } while (0)
template <class T> struct Ref {
    T* p = nullptr;
    T** put() { return &p; }
    T* get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};
struct Caps { bool heap_indexed = false; };
struct { Ref<ID3D12Device> dev; Caps caps; bool tearing = true; uint32_t vendor = 0x1414, device_id = 0x8c; std::string driver, name = "WARP"; } dev;
struct Host { void (*log_flush)(); } * host = nullptr;
bool device_there() { return SUCCEEDED(dev.dev->GetDeviceRemovedReason()); }
std::string cache_file(const char* name) { return name; }
bool uwp = true;
uint64_t root_hashes[2];
void logf(const char* f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); }
bool env_on(const char* n) { const char* e = getenv(n); return e && *e && strcmp(e, "0"); }
bool device_ok(HRESULT hr, const char* what) { if (FAILED(hr)) logf("%s: %#lx", what, (unsigned long)hr); return SUCCEEDED(hr); }
void name_object(ID3D12Object*, const char*, ...) {}
uint64_t hash_bytes(const void*, size_t) { return 0; }
bool memory_room(uint64_t, const char*) { return true; }   // (tests/test_d3d12_pressure.py looks at the real one)
@CONSTANTS@
@CUT@
static std::vector<uint32_t> file(const char* path) {
    FILE* f = fopen(path, "rb");
    CHECK(f);
    std::vector<uint32_t> w(1 << 18);
    w.resize(fread(w.data(), 4, w.size(), f));
    fclose(f);
    return w;
}
static void said(void*, const char* m) { printf("mesa: %s\n", m); }
int main(int c, char** v) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    CHECK(c == 3);
    _putenv("RX_D3D12_NO_GPU_UPLOAD=1");
    IDXGIFactory4* factory;
    IDXGIAdapter1* warp;
    OK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    // (Wine: vkd3d-proton on the card there is, Mesa's software one; it has no swapchain for composition, and crashes in the trial
    // of shared memory)
    const bool wine = getenv("LONGSHOT_TEST_WINE") != nullptr;
    if (wine) OK(factory->EnumAdapters1(0, &warp));
    else OK(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    OK(D3D12CreateDevice(warp, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(dev.dev.put())));
    ID3D12Device* const d = dev.dev.get();
    D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
    OK(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o));
    OK(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof o1));
    printf("WARP: binding tier %d, waves of %u to %u lanes\n", (int)o.ResourceBindingTier, o1.WaveLaneCountMin, o1.WaveLaneCountMax);
    CHECK(o.ResourceBindingTier == D3D12_RESOURCE_BINDING_TIER_3);

    if (!wine) {
    _putenv("RX_D3D12_SHARE_TRIAL=1");
    CHECK(share_trial());
    FILE* const said_once = fopen("longshot_d3d12_share_trial.bin", "rb");
    uint32_t came[2] = {};
    CHECK(said_once && fread(came, 4, 2, said_once) == 2 && (came[1] == StoreTrial::kWorks || came[1] == StoreTrial::kOff));
    fclose(said_once);
    puts("shared memory: asked again, it says nothing");
    CHECK(share_trial());
    }

    ID3D12RootSignature *root = make_root(true), *graphics = make_root(false);
    CHECK(root && graphics);

    // the shader, as d3d_shader.cpp to_dxil makes it below shader model 6.6
    std::vector<uint32_t> spirv = file(v[1]);
    const size_t before = spirv.size();
    std::string why;
    if (!pointers_to_table(spirv, why)) { printf("pointers_to_table: %s\n", why.c_str()); return 1; }
    CHECK(spirv.size() > before);
    const HMODULE mesa = LoadLibraryA(v[2]);
    CHECK(mesa);
    const auto convert = (decltype(&spirv_to_dxil))(void*)GetProcAddress(mesa, "spirv_to_dxil");
    CHECK(convert);
    dxil_spirv_runtime_conf conf{};
    conf.runtime_data_cbv = {kRuntimeSpace, 0};
    conf.push_constant_cbv = {kPushSpace, 0};
    conf.first_vertex_and_base_instance_mode = DXIL_SPIRV_SYSVAL_TYPE_RUNTIME_DATA;
    conf.workgroup_id_mode = DXIL_SPIRV_SYSVAL_TYPE_NATIVE;
    conf.shader_model_max = SHADER_MODEL_6_4;
    dxil_spirv_logger logger{nullptr, said};
    dxil_spirv_debug_options dbg{};
    dxil_spirv_object obj{};
    CHECK(convert(spirv.data(), spirv.size(), nullptr, 0, DXIL_SPIRV_SHADER_COMPUTE, "main", NO_DXIL_VALIDATION, &dbg, &conf, &logger, &obj));
    std::vector<uint8_t> dxil((uint8_t*)obj.binary.buffer, (uint8_t*)obj.binary.buffer + obj.binary.size);
    CHECK(dxil_hash(dxil.data(), dxil.size()));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = root;
    pd.CS = {dxil.data(), dxil.size()};
    ID3D12PipelineState* pso = nullptr;
    OK(d->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso)));
    dxil[4] ^= 1;   // (does this runtime look at the hash at all)
    ID3D12PipelineState* wrong = nullptr;
    const HRESULT refused = d->CreateComputePipelineState(&pd, IID_PPV_ARGS(&wrong));
    printf("a shader with a wrong hash: %s\n", FAILED(refused) ? "refused, so the right one was checked" : "taken too");

    // the memory: the pools' copies (written back by the CPU), and the storage ring's kind without a GPU upload heap
    constexpr uint32_t N = 1024;
    ID3D12Resource *from, *to, *ring;
    uint8_t *from_cpu = nullptr, *to_cpu = nullptr, *ring_cpu = nullptr;
    OK(copy_buffer(65536, &from, &from_cpu));
    OK(copy_buffer(65536, &to, &to_cpu));
    const D3D12_HEAP_PROPERTIES hp = shared_heap();
    CHECK(hp.Type == D3D12_HEAP_TYPE_CUSTOM);
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, rd.Width = 65536, rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1, rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    OK(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&ring)));
    OK(ring->Map(0, nullptr, (void**)&ring_cpu));
    memset(to_cpu, 0, 65536);
    for (uint32_t i = 0; i < N; i++) ((uint32_t*)(from_cpu + 256))[i] = i * 7 + 1, ((uint32_t*)ring_cpu)[i] = i;

    // the views: the whole heap is the pointers' table; the bound buffer's own table starts at its slot
    constexpr UINT kFrom = 70001, kTo = 999999, kBound = 5;
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kPointerViews, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ID3D12DescriptorHeap* heap;
    OK(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)));
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    heap->GetCPUDescriptorHandleForHeapStart(&cpu), heap->GetGPUDescriptorHandleForHeapStart(&gpu);
    const UINT step = d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const auto view = [&](ID3D12Resource* r, UINT slot) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS, u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = 65536 / 4, u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        d->CreateUnorderedAccessView(r, nullptr, &u, {cpu.ptr + (SIZE_T)slot * step});
    };
    view(from, kFrom), view(to, kTo), view(ring, kBound);

    ID3D12CommandQueue* queue;
    D3D12_COMMAND_QUEUE_DESC qd{};
    OK(d->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* alloc;
    ID3D12GraphicsCommandList* l;
    ID3D12Fence* fence;
    OK(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
    OK(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, pso, IID_PPV_ARGS(&l)));
    OK(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    l->SetDescriptorHeaps(1, &heap);
    l->SetComputeRootSignature(root);
    const uint64_t push[3] = {(uint64_t)kFrom << 32 | 256, (uint64_t)kTo << 32 | 512, (uint64_t)kTo << 32 | 0};
    l->SetComputeRoot32BitConstants(0, 6, push, 0);
    l->SetComputeRootDescriptorTable(2 + 2, {gpu.ptr + (UINT64)kBound * step});   // (the stage's third table: its storage buffers)
    l->SetComputeRootDescriptorTable(2 + kTables, gpu);
    l->Dispatch(N / 64, 1, 1);
    OK(l->Close());
    ID3D12CommandList* lists[] = {l};
    queue->ExecuteCommandLists(1, lists);
    OK(queue->Signal(fence, 1));
    const HANDLE done = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    OK(fence->SetEventOnCompletion(1, done));
    CHECK(WaitForSingleObject(done, 60000) == WAIT_OBJECT_0);
    OK(d->GetDeviceRemovedReason());
    CHECK(*(uint32_t*)to_cpu == N);
    for (uint32_t i = 0; i < N; i++) {
        const uint32_t x = i * 7 + 1;
        CHECK(((uint32_t*)(to_cpu + 512))[i] == x * 3 + i);
        CHECK(((uint32_t*)ring_cpu)[i] == (x ^ 0xFFFF));
    }

    // the farthest depth, which a shadow map with no picture reads as (d3d_texture.cpp): 1 in each layer, viewed in each shape
    D3D12_DESCRIPTOR_HEAP_DESC rh{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ID3D12DescriptorHeap* rtvs;
    OK(d->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&rtvs)));
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    rtvs->GetCPUDescriptorHandleForHeapStart(&rtv);
    ID3D12Resource* far_one = nullptr;
    OK(ones_texture(d, rtv, DXGI_FORMAT_R32_FLOAT, 1, 1, 6, &far_one));
    for (const D3D12_SRV_DIMENSION dim : {D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURECUBE,
                                          D3D12_SRV_DIMENSION_TEXTURECUBEARRAY}) {
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = DXGI_FORMAT_R32_FLOAT, s.ViewDimension = dim, s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        s.Texture2D.MipLevels = 1;   // (each shape's MipLevels is its second word)
        if (dim == D3D12_SRV_DIMENSION_TEXTURE2DARRAY) s.Texture2DArray.ArraySize = 6;
        if (dim == D3D12_SRV_DIMENSION_TEXTURECUBEARRAY) s.TextureCubeArray.NumCubes = 1;
        d->CreateShaderResourceView(far_one, &s, cpu);
        OK(d->GetDeviceRemovedReason());
    }
    OK(l->Reset(alloc, nullptr));
    const float ones[4] = {1, 1, 1, 1};
    l->ClearRenderTargetView(rtv, ones, 0, nullptr);
    D3D12_RESOURCE_BARRIER rb{};
    rb.Transition = {far_one, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    l->ResourceBarrier(1, &rb);
    memset(to_cpu, 0, 65536);
    for (UINT i = 0; i < 6; i++) {
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = far_one, src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, src.SubresourceIndex = i;
        dst.pResource = to, dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = {i * 512ull, {DXGI_FORMAT_R32_FLOAT, 1, 1, 1, 256}};
        l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    OK(l->Close());
    queue->ExecuteCommandLists(1, lists);
    OK(queue->Signal(fence, 2));
    OK(fence->SetEventOnCompletion(2, done));
    CHECK(WaitForSingleObject(done, 60000) == WAIT_OBJECT_0);
    OK(d->GetDeviceRemovedReason());
    for (UINT i = 0; i < 6; i++) CHECK(*(float*)(to_cpu + i * 512) == 1.0f);
    puts("the farthest depth: 1 in all six layers");

    // the blocks of a compressed volume, drawn as raw integers and copied into it (d3d_texture.cpp): the levels drawn, whole
    D3D12_RESOURCE_DESC vd{};
    vd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D, vd.Width = vd.Height = 16, vd.DepthOrArraySize = 64, vd.MipLevels = 2;
    vd.Format = DXGI_FORMAT_R16G16B16A16_TYPELESS, vd.SampleDesc.Count = 1, vd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES vh{};
    vh.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Resource *raw, *bc;
    OK(d->CreateCommittedResource(&vh, D3D12_HEAP_FLAG_NONE, &vd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&raw)));
    vd.Width = vd.Height = 64, vd.Format = DXGI_FORMAT_BC4_TYPELESS, vd.Flags = D3D12_RESOURCE_FLAG_NONE;
    OK(d->CreateCommittedResource(&vh, D3D12_HEAP_FLAG_NONE, &vd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&bc)));
    OK(l->Reset(alloc, nullptr));
    for (UINT m = 0; m < 2; m++) {
        D3D12_RENDER_TARGET_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R16G16B16A16_UINT, v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
        v.Texture3D.MipSlice = m, v.Texture3D.WSize = 64 >> m;
        d->CreateRenderTargetView(raw, &v, rtv);
        const float of[4] = {1.0f + m, 2, 3, 4};
        l->ClearRenderTargetView(rtv, of, 0, nullptr);
    }
    rb.Transition = {raw, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    l->ResourceBarrier(1, &rb);
    copy_blocks(l, raw, 2, bc, 2, 3, 64, 64, 64, 1);
    rb.Transition = {bc, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE};
    l->ResourceBarrier(1, &rb);
    memset(to_cpu, 0, 65536);
    for (UINT m = 0; m < 2; m++) {   // (the last slice of each level)
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = bc, src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, src.SubresourceIndex = m;
        dst.pResource = to, dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = {m * 8192ull, {DXGI_FORMAT_BC4_TYPELESS, 64u >> m, 64u >> m, 1, 256}};
        const D3D12_BOX last{0, 0, (64u >> m) - 1, 64u >> m, 64u >> m, 64u >> m};
        l->CopyTextureRegion(&dst, 0, 0, 0, &src, &last);
    }
    OK(l->Close());
    queue->ExecuteCommandLists(1, lists);
    OK(queue->Signal(fence, 3));
    OK(fence->SetEventOnCompletion(3, done));
    CHECK(WaitForSingleObject(done, 60000) == WAIT_OBJECT_0);
    OK(d->GetDeviceRemovedReason());
    for (UINT m = 0; m < 2; m++)
        for (UINT y = 0; y < (16u >> m); y++)
            for (UINT x = 0; x < (16u >> m); x++) {
                const uint16_t* b = (const uint16_t*)(to_cpu + m * 8192 + y * 256 + x * 8);
                CHECK(b[0] == 1 + m && b[1] == 2 && b[2] == 3 && b[3] == 4);
            }
    puts("a compressed volume's blocks: drawn and copied into it");

    if (wine) {
        puts("ok");
        fflush(stdout);
        _exit(0);
    }
    // the picture's swapchain, resized with the flags it was made with
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 1280, sd.Height = 720, sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM, sd.SampleDesc.Count = 1, sd.BufferCount = 3;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, sd.Scaling = DXGI_SCALING_STRETCH, sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE, sd.Flags = swap_flags(true);
    IDXGISwapChain1* swap;
    OK(factory->CreateSwapChainForComposition(queue, &sd, nullptr, &swap));
    OK(swap->Present(0, 0));
    OK(queue->Signal(fence, 4));
    OK(fence->SetEventOnCompletion(4, done));
    CHECK(WaitForSingleObject(done, 60000) == WAIT_OBJECT_0);
    OK(swap->ResizeBuffers(3, 1920, 1080, DXGI_FORMAT_R10G10B10A2_UNORM, swap_flags(false)));
    OK(swap->Present(0, 0));
    puts("ok");
    fflush(stdout);
    _exit(0);
}
"""

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--mingw", required=True, type=Path)
p.add_argument("--directx", required=True, type=Path)
p.add_argument("--glslang", required=True)
p.add_argument("--compile-only", action="store_true")
p.add_argument("--wine", help="run by this command, without the trial of shared memory and the swapchain")
p.add_argument("--d3d12", type=Path, help="with --wine: the folder with vkd3d-proton's d3d12.dll and d3d12core.dll")
a = p.parse_args()


def read(name):
    return (ROOT / "gpu" / "d3d12" / name).read_text(encoding="utf-8")


def line(text, start):
    found = [x for x in text.splitlines() if x.startswith(start)]
    if len(found) != 1:
        raise SystemExit("%s: %d lines start so" % (start, len(found)))
    return found[0]


draw, shader, memory, present = read("d3d_draw.cpp"), read("d3d_shader.h"), read("d3d_memory.cpp"), read("d3d_present.cpp")
constants = [line(shader, s) for s in ("constexpr uint32_t kPushSpace", "enum RegClass", "constexpr uint32_t kClassSpace[",
                                       "constexpr uint32_t kPushWords")]
constants += [line(draw, s) for s in ("constexpr uint32_t kRuntimeWords", "constexpr UINT kTables")]
cut = [block(draw, "ID3D12RootSignature* make_root(bool compute) {"), block(draw, "D3D12_HEAP_PROPERTIES shared_heap() {"),
       block(memory, "HRESULT copy_buffer(uint64_t n, ID3D12Resource** buf, uint8_t** cpu) {"),
       block(present, "UINT swap_flags(bool proxy) {"),
       block(read("d3d_texture.cpp"), "HRESULT ones_texture(ID3D12Device* d, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format, UINT w, UINT h, UINT16 layers, ID3D12Resource** out) {"),
       block(read("d3d_texture.cpp"), "void copy_blocks(ID3D12GraphicsCommandList* c, ID3D12Resource* from, uint32_t from_levels, ID3D12Resource* to, uint32_t to_levels, uint32_t drawn,")]
share = read("d3d_share_trial.cpp")
cut.append(share[share.index("namespace d3d {") + len("namespace d3d {"):share.rindex("}  // namespace d3d")])
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
    d = Path(d)
    (d / "t.cpp").write_text(PROGRAM.replace("@CONSTANTS@", "\n".join(constants)).replace("@CUT@", "\n".join(cut)), encoding="utf-8")
    (d / "t.comp").write_text(SHADER, encoding="utf-8")
    subprocess.run([a.glslang, "-V", "--target-env", "vulkan1.2", "-o", str(d / "t.spv"), str(d / "t.comp")], check=True)
    cxx = shutil.which("clang++", path=str(a.mingw / "bin"))
    if not cxx:
        raise SystemExit("no clang++ in %s" % (a.mingw / "bin"))
    subprocess.run([cxx, "--target=x86_64-w64-mingw32", "-std=c++20", "-O1", "-static", "-fms-extensions", "-isystem", str(a.directx / "include"),
                    "-I", str(ROOT / "gpu/d3d12"), "-I", str(MESA / "include"), str(d / "t.cpp"), "-o", str(d / "t.exe"), "-ld3d12",
                    "-ldxgi", "-ldxguid"], check=True)
    if a.compile_only:
        print("compiled, not run")
        raise SystemExit(0)
    for f in ("d3d12.dll", "d3d12core.dll") if a.d3d12 else ():
        shutil.copy(a.d3d12 / f, d)
    shutil.copy(MESA / "bin" / "spirv_to_dxil.dll", d)
    r = subprocess.run([*(shlex.split(a.wine) + ["t.exe"] if a.wine else [str(d / "t.exe")]), "t.spv", "spirv_to_dxil.dll"],
                       capture_output=True, text=True, timeout=300, cwd=d,
                       env={**os.environ, **({"LONGSHOT_TEST_WINE": "1"} if a.wine else {})})
    print(r.stdout.strip())
    if a.wine:
        pass
    elif "are not what was written" in r.stdout or r.stdout.count("d3d12: shared memory:") < 2 or "d3d12:" in r.stdout.split("it says nothing")[-1]:
        raise SystemExit("the trial of shared memory is not right")
    if r.returncode or not r.stdout.strip().endswith("ok"):
        raise SystemExit("the console's path does not run on WARP (exit code %#x) %s" % (r.returncode & 0xFFFFFFFF, r.stderr.strip()))
print("the Direct3D 12 back end's console path runs: feature level 11_0, shader model 6.4, no GPU upload heap")

// The renderer the package carries (longshot_d3d12.dll), started and presenting the way the app and the game module do it on a
// console, with no game file: mapped by the app's own loader (xbox/loader, modules.cpp), its imports answered by it, given the
// console's settings (modules.h renderer_memory_env) and its window bridge (gpu/vk/vk_api.h MkwVkWindow, as
// host/uwp/display_uwp.c fills it), its swapchain handed over through dcomp_shim.cpp. A made-up game then clears a picture to
// a colour a frame and presents it. Each buffer that reaches IDXGISwapChain::Present is read back: the frame's colour is in it.
//
//     test_renderer.exe <folder with longshot_d3d12.dll and spirv_to_dxil.dll> [--own-swapchain]
//     test_renderer.exe --settings      (needs no renderer: whether a setting reaches what a module's getenv answers,
//                                        and a controller the app reads what a module's XInput does)
//
// On Windows it runs on the software device (WARP). The renderer takes no software adapter: here it is shown as a card.
// --own-swapchain: a swapchain of this file's own in place of DXGI's, where there is none for composition (Wine).
// tests/test_xbox_renderer_start.py builds and runs it.
#include <windows.h>
#include <directx/d3d12.h>
#include <dxgi1_6.h>
#include <dxguids/dxguids.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../../../gpu/d3d12/d3d_prepare_api.h"
#include "../../../game/game.h"
#include "../../../gpu/vk/texture_pack.h"
#include "../../../gpu/vk/vk_api.h"
#include "../dcomp_shim.h"
#include "../modules.h"

namespace lx = longshot_xbox;

namespace {

int failures = 0;
std::mutex said_mu;
std::vector<std::string> said;   // (the renderer's log)

void out(const char* s) { printf("%s\n", s), fflush(stdout); }
[[noreturn]] void stop(int code) {
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), UINT(code));
    for (;;) Sleep(1000);
}
/// Where the process stopped, and what called it, each as a module and the place in it: a crash on the build machine says no more
LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    const auto place = [](const char* what, DWORD64 at) {
        MEMORY_BASIC_INFORMATION m{};
        VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof m);
        char name[MAX_PATH]{};
        if (m.Type == MEM_IMAGE) GetModuleFileNameA(static_cast<HMODULE>(m.AllocationBase), name, MAX_PATH);
        const char* end = strrchr(name, '\\');
        printf("%s %s+%#llx\n", what, end ? end + 1 : name[0] ? name : m.Protect & 0xF0 ? "code made at run time" : "no code",
               (unsigned long long)(at - reinterpret_cast<DWORD64>(m.AllocationBase)));
    };
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    printf("CRASHED: %#lx, thread %lu", r.ExceptionCode, GetCurrentThreadId());
    if (r.NumberParameters >= 2) printf(", %s %#llx", r.ExceptionInformation[0] ? "writing" : "reading", (unsigned long long)r.ExceptionInformation[1]);
    printf("\n");
    CONTEXT c = *e->ContextRecord;
    for (int i = 0; i < 24 && c.Rip; i++) {
        place(i ? "  from" : "  at", c.Rip);
        DWORD64 base = 0, frame = 0;
        void* data = nullptr;
        if (RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
            RtlVirtualUnwind(0, base, c.Rip, f, &c, &data, &frame, nullptr);
        } else {   // (a function that keeps no frame: its return address is at the stack's top)
            MEMORY_BASIC_INFORMATION m{};
            if (!VirtualQuery(reinterpret_cast<void*>(c.Rsp), &m, sizeof m) || m.State != MEM_COMMIT) break;
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp), c.Rsp += 8;
        }
    }
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), r.ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); failures++; } } while (0)
#define NEED(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); stop(1); } } while (0)

// ---- the made-up game's memory: a 4 GB window with one pool committed ----
constexpr uint64_t kWindow = 1ull << 32, kPool = 0x10000000, kPoolSize = 64ull << 20;
uint8_t* guest;
uint8_t* guest_base() { return guest; }
uint64_t guest_size() { return kWindow; }
uint8_t* gpu_ptr(uint64_t at, uint64_t* avail) {
    const bool in = at >= kPool && at < kPool + kPoolSize;
    if (avail) *avail = in ? kPool + kPoolSize - at : 0;
    return in ? guest + at : nullptr;
}
uint64_t gpu_guest(uint64_t at) { return at < kWindow ? at : 0; }
int gpu_read(uint64_t at, void* to, uint64_t n) {
    uint64_t avail;
    const uint8_t* p = gpu_ptr(at, &avail);
    if (!p || avail < n) return memset(to, 0, size_t(n)), 0;
    return memcpy(to, p, size_t(n)), 1;
}
int gpu_write(uint64_t at, const void* from, uint64_t n) {
    uint64_t avail;
    uint8_t* p = gpu_ptr(at, &avail);
    if (!p || avail < n) return 0;
    return memcpy(p, from, size_t(n)), 1;
}
std::vector<uint32_t> touched;   // (the pages the game's CPU wrote since the last collection, where a check says so)
int64_t collect_written(uint32_t** pages) {
    *pages = nullptr;
    if (touched.empty()) return 0;
    const size_t n = touched.size();
    *pages = static_cast<uint32_t*>(malloc(n * 4));
    memcpy(*pages, touched.data(), n * 4), touched.clear();
    return int64_t(n);
}
int64_t collect_written_in(const uint64_t (*)[2], int, uint32_t** pages) { return *pages = nullptr, 0; }
int gpu_pools(uint64_t (*to)[2], int max) {
    if (max > 0) to[0][0] = kPool, to[0][1] = kPoolSize;
    return 1;
}
int64_t now_ns() {
    LARGE_INTEGER a, f;
    QueryPerformanceCounter(&a), QueryPerformanceFrequency(&f);
    return int64_t(double(a.QuadPart) / double(f.QuadPart) * 1e9);
}

// ---- texture packs, as the game side gives them (game.h game_texture_replacement): made-up images for made-up textures ----
struct PackRow {
    uint64_t hash, signature, size;
    uint32_t id;
};
struct PackPicture {
    uint32_t w, h;
    std::vector<uint32_t> px;
};
std::mutex packs_mu;
std::vector<PackRow> pack_rows;
std::map<uint32_t, PackPicture> pack_pictures;
std::atomic<uint64_t> pack_generation{0};
std::atomic<int> pack_decodes{0}, pack_given{0};

MkwVkHost make_host() {
    MkwVkHost h{};   // (what is not here is null: the renderer asks before it calls)
    h.version = MKWVK_API_VERSION;
    h.log = [](const char* s) {
        std::lock_guard g(said_mu);
        said.push_back(s), printf("| %s\n", s), fflush(stdout);
    };
    h.guest_base = guest_base, h.guest_size = guest_size, h.gpu_ptr = gpu_ptr, h.gpu_guest = gpu_guest;
    h.gpu_read = gpu_read, h.gpu_write = gpu_write;
    h.collect_written = collect_written, h.collect_written_in = collect_written_in;
    h.free_pages = [](uint32_t* p) { free(p); };
    h.mark_written = [](const void*, uint64_t) {};
    h.ticks = [] { return uint64_t(now_ns() / 32); };
    h.now_ns = now_ns;
    h.tex_level_offset = nvn_tex_level_offset, h.fmt_bpb = nvn_fmt_bpb, h.tex_level_tiles = nvn_tex_level_tiles;
    h.tex_linear_stride = nvn_tex_linear_stride;
    h.depth_minus_w = [] { return 0; };
    h.gpu_pools = gpu_pools;
    h.maps_generation = h.vmap_generation = [] { return uint32_t(1); };
    h.options_path = [] { return ""; };
    h.game_texture_replacements_generation = [] { return pack_generation.load(); };
    h.game_texture_replacement = [](int i, GameTextureReplacement* out) {
        std::lock_guard g(packs_mu);
        if (size_t(i) >= pack_rows.size()) return 0;
        const PackRow& r = pack_rows[size_t(i)];
        *out = {}, out->hash = r.hash, out->signature = r.signature, out->size = r.size, out->id = r.id, out->name = "Tex/Made:Up", out->mod_id = "a/pack";
        return 1;
    };
    h.game_texture_replacement_image = [](uint32_t id, uint32_t most, uint32_t* w, uint32_t* hi) -> void* {
        std::lock_guard g(packs_mu);
        pack_decodes++;
        const auto it = pack_pictures.find(id);
        if (it == pack_pictures.end() || it->second.w > most || it->second.h > most) return nullptr;
        *w = it->second.w, *hi = it->second.h, pack_given++;
        void* const p = malloc(it->second.px.size() * 4);
        return memcpy(p, it->second.px.data(), it->second.px.size() * 4);
    };
    h.game_texture_replacement_free = [](void* p) { free(p), pack_given--; };
    return h;
}

// ---- DXGI: the software adapter shown as a card, and each present's buffer read ----
bool own_swapchain = false;
ID3D12CommandQueue* queue;       // (the renderer's, as it makes its swapchain with it)
std::atomic<int> presents{0}, handed{0};
uint32_t last_pixel[2];          // (the last present's: at its middle and in its last corner)
uint32_t before_pixel[2];        // (the present's before it)
D3D12_RESOURCE_DESC last_desc;

template <class F>
void patch(void* object, int slot, F now, F* was) {
    void** vtable = *static_cast<void***>(object);
    if (vtable[slot] == reinterpret_cast<void*>(now)) return;
    DWORD old;
    NEED(VirtualProtect(vtable + slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old));
    *was = reinterpret_cast<F>(vtable[slot]);
    vtable[slot] = reinterpret_cast<void*>(now);
    VirtualProtect(vtable + slot, sizeof(void*), old, &old);
}

void buffer_read(IDXGISwapChain3* s) {
    static ID3D12Device* d;
    static ID3D12CommandAllocator* alloc;
    static ID3D12GraphicsCommandList* list;
    static ID3D12Fence* fence;
    static uint64_t value;
    ID3D12Resource* b = nullptr;
    NEED(SUCCEEDED(s->GetBuffer(s->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&b))));
#ifdef _MSC_VER
    const D3D12_RESOURCE_DESC bd = b->GetDesc();
#else   // (the headers' other way of the same call, for MinGW)
    D3D12_RESOURCE_DESC bd;
    b->GetDesc(&bd);
#endif
    if (!d) {
        NEED(queue && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&d))));
        NEED(SUCCEEDED(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))));
        NEED(SUCCEEDED(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&list))));
        NEED(SUCCEEDED(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))));
        list->Close();
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot{};
    UINT64 bytes = 0;
    d->GetCopyableFootprints(&bd, 0, 1, 0, &foot, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, rd.Width = bytes, rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1, rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* rb = nullptr;
    NEED(SUCCEEDED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))));
    alloc->Reset(), list->Reset(alloc, nullptr);
    D3D12_RESOURCE_BARRIER br{};
    br.Transition = {b, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &br);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = rb, to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, to.PlacedFootprint = foot;
    from.pResource = b, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    std::swap(br.Transition.StateBefore, br.Transition.StateAfter);
    list->ResourceBarrier(1, &br);
    NEED(SUCCEEDED(list->Close()));
    ID3D12CommandList* l = list;
    queue->ExecuteCommandLists(1, &l);
    queue->Signal(fence, ++value);
    for (int i = 0; fence->GetCompletedValue() < value; i++) {
        Sleep(1);
        NEED(i < 20000);
    }
    const uint8_t* p = nullptr;
    NEED(SUCCEEDED(rb->Map(0, nullptr, (void**)&p)));
    memcpy(before_pixel, last_pixel, sizeof last_pixel);
    memcpy(&last_pixel[0], p + (bd.Height / 2) * foot.Footprint.RowPitch + bd.Width / 2 * 4, 4);
    memcpy(&last_pixel[1], p + (bd.Height - 1) * foot.Footprint.RowPitch + (bd.Width - 1) * 4, 4);
    last_desc = bd;
    rb->Unmap(0, nullptr), rb->Release(), b->Release();
}

HRESULT(STDMETHODCALLTYPE* real_present)(IDXGISwapChain3*, UINT, UINT);
HRESULT STDMETHODCALLTYPE my_present(IDXGISwapChain3* s, UINT sync, UINT flags) {
    buffer_read(s);
    const HRESULT hr = real_present(s, sync, flags);
    if (FAILED(hr)) printf("Present(%u, %#x) failed: %#lx\n", sync, flags, (unsigned long)hr), failures++;
    else presents++;
    return hr;
}

// (--own-swapchain: what the renderer asks of a composition swapchain and nothing else; the buffers are textures)
struct OwnSwapchain final : IDXGISwapChain3 {
    LONG refs = 1;
    ID3D12Device* d = nullptr;
    std::vector<ID3D12Resource*> buffers;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    UINT at = 0, shown = 0;
    HRESULT make() {
        for (auto*& b : buffers) {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, rd.Width = desc.Width, rd.Height = desc.Height;
            rd.DepthOrArraySize = rd.MipLevels = 1, rd.Format = desc.Format, rd.SampleDesc.Count = 1;
            rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            if (const HRESULT hr = d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PRESENT, nullptr,
                                                              IID_PPV_ARGS(&b)); FAILED(hr))
                return hr;
        }
        at = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** p) override { return AddRef(), *p = this, S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override { return ULONG(InterlockedDecrement(&refs)); }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID i, void** p) override { return d->QueryInterface(i, p); }
    HRESULT STDMETHODCALLTYPE Present(UINT, UINT flags) override {
        if (flags & DXGI_PRESENT_ALLOW_TEARING) return DXGI_ERROR_INVALID_CALL;   // (it was made without tearing, as DXGI's)
        return shown++, at = (at + 1) % UINT(buffers.size()), S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT i, REFIID id, void** p) override { return buffers[i]->QueryInterface(id, p); }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags) override {
        if (flags != desc.Flags) return DXGI_ERROR_INVALID_CALL;
        for (auto* b : buffers) {
            b->AddRef();
            if (b->Release() != 1) return DXGI_ERROR_INVALID_CALL;   // (one the renderer still holds, as DXGI's)
            b->Release();
        }
        buffers.assign(n ? n : buffers.size(), nullptr);
        desc.Width = w, desc.Height = h, desc.Format = f;
        return make();
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* n) override { return *n = shown, S_OK; }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* p) override { return *p = desc, S_OK; }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND*) override { return DXGI_ERROR_INVALID_CALL; }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void**) override { return DXGI_ERROR_INVALID_CALL; }
    HRESULT STDMETHODCALLTYPE Present1(UINT s, UINT f, const DXGI_PRESENT_PARAMETERS*) override { return Present(s, f); }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT*, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override { return DXGI_ERROR_INVALID_CALL; }   // (no waitable object)
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT*) override { return DXGI_ERROR_INVALID_CALL; }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return nullptr; }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return at; }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*) override { return E_NOTIMPL; }
};

HRESULT(STDMETHODCALLTYPE* real_composition)(IDXGIFactory6*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
HRESULT STDMETHODCALLTYPE my_composition(IDXGIFactory6* f, IUnknown* q, const DXGI_SWAP_CHAIN_DESC1* d, IDXGIOutput* o, IDXGISwapChain1** to) {
    NEED(SUCCEEDED(q->QueryInterface(IID_PPV_ARGS(&queue))));
    HRESULT hr;
    if (own_swapchain) {
        auto* s = new OwnSwapchain;
        s->desc = *d, s->buffers.resize(d->BufferCount);
        NEED(SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&s->d))));
        hr = s->make(), *to = s;
    } else {
        hr = real_composition(f, q, d, o, to);
    }
    printf("CreateSwapChainForComposition: %ux%u, format %d, %u buffers, flags %#x: %#lx\n", d->Width, d->Height, int(d->Format),
           d->BufferCount, d->Flags, (unsigned long)hr);
    if (SUCCEEDED(hr)) {
        IDXGISwapChain3* s3 = nullptr;
        NEED(SUCCEEDED((*to)->QueryInterface(IID_PPV_ARGS(&s3))));
        patch(s3, 8, my_present, &real_present);
        s3->Release();
    }
    return hr;
}
HRESULT(STDMETHODCALLTYPE* real_by_preference)(IDXGIFactory6*, UINT, DXGI_GPU_PREFERENCE, REFIID, void**);
HRESULT STDMETHODCALLTYPE my_by_preference(IDXGIFactory6* f, UINT i, DXGI_GPU_PREFERENCE p, REFIID id, void** to) {
    if (own_swapchain) return real_by_preference(f, i, p, id, to);
    return i ? DXGI_ERROR_NOT_FOUND : f->EnumWarpAdapter(id, to);
}
HRESULT(STDMETHODCALLTYPE* real_desc1)(IDXGIAdapter1*, DXGI_ADAPTER_DESC1*);
HRESULT STDMETHODCALLTYPE my_desc1(IDXGIAdapter1* a, DXGI_ADAPTER_DESC1* d) {
    const HRESULT hr = real_desc1(a, d);
    if (SUCCEEDED(hr)) d->Flags &= ~UINT(DXGI_ADAPTER_FLAG_SOFTWARE);
    return hr;
}

void dxgi_hook() {
    IDXGIFactory6* f = nullptr;
    NEED(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f))));
    patch(f, 24, my_composition, &real_composition);
    patch(f, 29, my_by_preference, &real_by_preference);
    IDXGIAdapter1* a = nullptr;
    NEED(SUCCEEDED(f->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a))));
    patch(a, 10, my_desc1, &real_desc1);
}

// ---- the made-up game's frame ----
nvn_tex texture(uint64_t at, uint32_t w, uint32_t h, int format, uint64_t serial) {
    nvn_tex t{};
    t.magic = 1, t.serial = serial, t.gpu = at;
    t.d.target = NVN_TEXTURE_TARGET_2D, t.d.format = format, t.d.width = w, t.d.height = h, t.d.depth = t.d.levels = 1;
    t.d.swizzle_r = NVN_TEXTURE_SWIZZLE_R, t.d.swizzle_g = NVN_TEXTURE_SWIZZLE_G, t.d.swizzle_b = NVN_TEXTURE_SWIZZLE_B,
    t.d.swizzle_a = NVN_TEXTURE_SWIZZLE_A;
    nvn_tex_layout(&t.d, &t.L);
    NEED(at + t.L.size <= kPool + kPoolSize);
    return t;
}
struct Commands {
    std::vector<uint8_t> bytes;
    template <class P>
    void add(uint32_t op, const P& p) {
        const nvn_op_hdr h{op, uint32_t((sizeof(nvn_op_hdr) + sizeof p + 7) & ~size_t(7))};
        const size_t at = bytes.size();
        bytes.resize(at + h.size);
        memcpy(&bytes[at], &h, sizeof h), memcpy(&bytes[at + sizeof h], &p, sizeof p);
    }
    void end() {
        const nvn_op_hdr h{NOP_END, sizeof(nvn_op_hdr)};
        const size_t at = bytes.size();
        bytes.resize(at + sizeof h), memcpy(&bytes[at], &h, sizeof h);
    }
};

IUnknown* shown_chain;
void show(IUnknown* swapchain) {   // (present.cpp's: the picture put in the window)
    if (swapchain) handed++;
    shown_chain = swapchain;
}
void* no_desktop(const char* name) {   // (host/uwp/win32_uwp.c's: no window is a desktop's)
    if (!strcmp(name, "IsWindow")) return reinterpret_cast<void*>(+[](HWND) -> BOOL { return FALSE; });
    if (!strcmp(name, "XInputGetState"))   // (the app's reader: a controller with A held)
        return reinterpret_cast<void*>(+[](DWORD i, uint16_t* state) -> DWORD {
            if (i) return ERROR_DEVICE_NOT_CONNECTED;
            return memset(state, 0, 16), state[2] = 0x1000, ERROR_SUCCESS;
        });
    return nullptr;
}

int window_w = 1920, window_h = 1080;
MkwVkWindow window{MKWVK_WINDOW_VERSION, [](void*, void*, void*) { return 0; },
                   [](void*, int* w, int* h) { *w = window_w, *h = window_h; }, nullptr, [](void*) { return 60000; },
                   [](void*, int* w, int* h) { *w = window_w, *h = window_h; }};

void set_env(const char* name, const char* value) {
    lx::modules::set_env(std::wstring(name, name + strlen(name)).c_str(), std::wstring(value, value + strlen(value)).c_str());
}

struct Start {
    const MkwVkRenderer* r = nullptr;
    int up = 0;
    HANDLE done = CreateEventA(nullptr, TRUE, FALSE, nullptr);
};
DWORD WINAPI display_main(void* p) {   // (host/uwp/display_uwp.c's thread: host/rx_backend.c rx_start)
    static MkwVkHost host = make_host();
    auto* s = static_cast<Start*>(p);
    void* m = lx::modules::load_library("longshot_d3d12.dll");
    auto init = m ? reinterpret_cast<mkwvk_init_fn>(lx::modules::proc_address(m, "mkwvk_init")) : nullptr;
    s->r = init ? init(&host) : nullptr;
    s->up = s->r && s->r->version == MKWVK_API_VERSION && s->r->start(&window);
    // (the launcher finds the renderer the game loaded, to give it the console's memory count: Windows' own list has it not)
    if (!m || lx::modules::loaded("longshot_d3d12.dll") != m || lx::modules::loaded("no_such.dll") || GetModuleHandleW(L"longshot_d3d12.dll") ||
        !lx::modules::proc_address(m, "longshot_d3d12_memory_asks"))
        printf("FAIL: the renderer the game loaded is not found\n"), s->up = false;
    SetEvent(s->done);
    return 0;
}

// ---- the launcher's Precompile, before the game: made-up compute shaders, each of a workgroup size of its own ----
constexpr uint32_t kShaders = 40;
struct MadeUp {
    uint8_t control[0xd8]{};
    uint32_t code[12]{0x00077802, 7, 0x00000f00, 0x000fe200,             // MOV R7, 7
                      0xff000986, 0x00003007, 0x0c10e906, 0x000fee00,   // STG [UR6+0x30], R7
                      0x0000794d, 0, 0x03800000, 0x000fea00};           // EXIT
    explicit MadeUp(uint32_t number) {
        const uint32_t magic = 0x98761234, bytes = sizeof code, one = 1;
        const uint16_t compute = 5;
        memcpy(control, &magic, 4), memcpy(control + 0x56, &compute, 2);
        for (const int at : {0x38, 0x40, 0x44}) memcpy(control + at, &bytes, 4);
        const uint32_t threads = 1 + number;
        memcpy(control + 0x58, &threads, 4);
        for (const int at : {0x5c, 0x60}) memcpy(control + at, &one, 4);
    }
};
void list_write(const std::string& path) {   // (nx2/shader_census.py's file; the last program's stage is cut short)
    std::vector<uint8_t> b;
    const auto put = [&b](const void* p, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    const auto word = [&put](uint32_t v) { put(&v, 4); };
    put("HKSEED01", 8), word(kShaders + 1), word(kShaders + 1);
    for (uint32_t i = 0; i <= kShaders; i++) {
        const MadeUp m(i);
        const uint64_t key = 0x1000 + i;
        const uint32_t code = i < kShaders ? sizeof m.code : 16;
        put(&key, 8), word(5), word(sizeof m.control), word(code);
        put(m.control, sizeof m.control), put(m.code, code);
    }
    for (uint32_t i = 0; i <= kShaders; i++) word(1), word(i);
    FILE* f = fopen(path.c_str(), "wb");
    NEED(f && fwrite(b.data(), 1, b.size(), f) == b.size() && !fclose(f));
}
void prepare(const std::string& list) {
    void* m = lx::modules::load_library("longshot_d3d12.dll");
    auto fn = m ? reinterpret_cast<longshot_d3d12_prepare_fn>(lx::modules::proc_address(m, "longshot_d3d12_prepare")) : nullptr;
    NEED(fn);
    struct Seen {
        LongshotPrepareAt last{};
        int calls = 0, stop_at = -1;
        bool back = false, both = false;
    } seen;
    LongshotPrepareAsk ask{LONGSHOT_PREPARE_VERSION, 6, list.c_str(), &seen, [](const char* s) {
                               std::lock_guard g(said_mu);
                               said.push_back(s), printf("| %s\n", s), fflush(stdout);
                           },
                           [](void* ctx, const LongshotPrepareAt* at) {
                               auto* s = static_cast<Seen*>(ctx);
                               s->back |= at->step < s->last.step || at->done > at->total || at->work_done > at->work_total ||
                                          (at->step == s->last.step && (at->done < s->last.done || at->work_done < s->last.work_done));
                               s->both |= at->step == LONGSHOT_PREPARE_PIPELINES;
                               s->last = *at;
                               return int(s->calls++ == s->stop_at);
                           }};
    LongshotPrepareGot got{};
    const auto said_so = [&got](const char* what) {
        printf("%s: result %d, %u shaders, %u kept, %u left to play, %u pipelines, %u MB\n", what, got.result, got.shaders, got.shaders_kept,
               got.shaders_left, got.pipelines, got.memory_mb);
        printf("  its pipelines: %u kept from before, %s\n", got.pipelines_kept, got.pipelines_saved ? "on the disk" : "in memory");
    };
    ask.version = 99, fn(&ask, &got), ask.version = LONGSHOT_PREPARE_VERSION;
    CHECK(got.result == LONGSHOT_PREPARE_NO_RENDERER);
    ask.list = "no list here", fn(&ask, &got), ask.list = list.c_str();
    CHECK(got.result == LONGSHOT_PREPARE_NO_LIST);
    seen = {}, seen.stop_at = 0, fn(&ask, &got), said_so("stopped at once");
    CHECK(got.result == LONGSHOT_PREPARE_STOPPED && !got.pipelines);
    const uint32_t before = got.shaders;
    seen = {}, fn(&ask, &got), said_so("the first whole one");
    CHECK(got.result == LONGSHOT_PREPARE_DONE && before + got.shaders + got.shaders_kept == kShaders && got.shaders_left == 1);
    CHECK(got.pipelines + got.pipelines_kept == kShaders && !seen.back && seen.both && seen.last.done == seen.last.total);
    seen = {}, fn(&ask, &got), said_so("another");
    CHECK(got.result == LONGSHOT_PREPARE_DONE && !got.shaders && got.shaders_kept == kShaders && !got.pipelines);   // (all there: nothing made twice)
    CHECK(got.pipelines_saved ? got.pipelines_kept == kShaders : !got.pipelines_kept);
}

// The controller, as host/nn_hid.c xinput_poll asks for it: the console's own XInput may not be there, the app's reader is
void controller() {
    lx::modules::set_win32(no_desktop);
    void* dll = lx::modules::load_library("xinput1_4.dll");
    auto get = dll ? reinterpret_cast<DWORD(WINAPI*)(DWORD, uint16_t*)>(lx::modules::proc_address(dll, "XInputGetState")) : nullptr;
    uint16_t state[8]{};
    const bool a = get && get(0, state) == ERROR_SUCCESS && state[2] == 0x1000;
    if (!a) out("FAILED: the game does not get the controller the app reads"), failures++;
    if (get) CHECK(get(3, state) != ERROR_SUCCESS);
}

// The modules' getenv is ucrtbase.dll's: what it answers for a setting put in the process's environment alone (said, not checked:
// the reason set_env does more), and for one set_env put there, changed and took out
int settings() {
    HMODULE crt = LoadLibraryA("ucrtbase.dll");
    auto get = crt ? reinterpret_cast<char* (*)(const char*)>(reinterpret_cast<void*>(GetProcAddress(crt, "getenv"))) : nullptr;
    NEED(get);
    const auto is = [&](const char* name, const char* value) {
        const char* now = get(name);
        return value ? now && !strcmp(now, value) : !now;
    };
    SetEnvironmentVariableA("LONGSHOT_TEST_A", "1");
    printf("a setting in the process's environment alone %s the modules\n", is("LONGSHOT_TEST_A", "1") ? "reaches" : "does not reach");
    set_env("LONGSHOT_TEST_B", "2");
    CHECK(is("LONGSHOT_TEST_B", "2"));
    set_env("LONGSHOT_TEST_B", "3");
    CHECK(is("LONGSHOT_TEST_B", "3"));
    lx::modules::set_env(L"LONGSHOT_TEST_B", nullptr);
    CHECK(is("LONGSHOT_TEST_B", nullptr) && !GetEnvironmentVariableA("LONGSHOT_TEST_B", nullptr, 0));
    CHECK(get("PATH") != nullptr);   // (what the process has is there still)
    controller();
    out(failures ? "FAILED" : "ok");
    return failures;
}

}  // namespace

int main(int argc, char** argv) {
    SetUnhandledExceptionFilter(crashed);
    if (argc == 2 && !strcmp(argv[1], "--settings")) stop(settings());
    if (argc < 2) return out("the folder with the renderer?"), 2;
    own_swapchain = argc > 2 && !strcmp(argv[2], "--own-swapchain");
    guest = static_cast<uint8_t*>(VirtualAlloc(nullptr, kWindow, MEM_RESERVE, PAGE_READWRITE));
    NEED(guest && VirtualAlloc(guest + kPool, kPoolSize, MEM_COMMIT, PAGE_READWRITE));

    // what the launcher's play() sets, then the console's limits: shader model 6.4, no GPU upload heap, copies of the pools,
    // no format casting
    for (const auto& [name, value] : lx::modules::renderer_memory_env(lx::modules::Renderer::d3d12))
        set_env(name.c_str(), value.c_str());
    for (const auto& [name, value] : {std::pair{"RX_D3D12", "1"}, {"RX_D3D12_FAKE_SHADER_MODEL", "4"}, {"RX_D3D12_FRAMEGEN_STILL", "1"}, {"RX_D3D12_NO_GPU_UPLOAD", "1"},
                                      {"RX_D3D12_COPY_POOLS", "1"}, {"RX_D3D12_FAKE_WAVES", "32"}, {"RX_D3D12_NO_CASTING", "1"}})
        set_env(name, value);
    dxgi_hook();
    lx::modules::Config cfg;
    wchar_t folder[MAX_PATH];
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, folder, MAX_PATH);
    cfg.folder = folder, cfg.renderer = lx::modules::Renderer::d3d12;
    cfg.log = [](const std::string& s) { out(s.c_str()); };
    lx::modules::configure(cfg);
    lx::modules::add_virtual("dcomp.dll", lx::dcomp::lookup);
    lx::modules::set_win32(no_desktop);
    lx::dcomp::set_show(show);

    const std::string kept = std::string(argv[1]) + "\\cache", list = std::string(argv[1]) + "\\longshot_shaders.bin";
    CreateDirectoryA(kept.c_str(), nullptr);
    set_env("RX_D3D12_CACHE_DIR", kept.c_str());
    list_write(list);
    prepare(list);

    Start s;
    CloseHandle(CreateThread(nullptr, 0, display_main, &s, 0, nullptr));
    if (WaitForSingleObject(s.done, 120000) != WAIT_OBJECT_0) return out("FAILED: the renderer is still starting after 2 minutes"), stop(1), 1;
    {   // (the console's settings: the renderer names each switch it was given that is not at its default)
        std::lock_guard g(said_mu);
        bool lean = false;
        for (const std::string& l : said) lean |= l.find("lean memory (RX_D3D12_LEAN_MEMORY)") != std::string::npos;
        if (!lean) out("FAILED: the launcher's settings do not reach the renderer: it runs with a desktop card's budgets"), failures++;
    }
    NEED(s.up);
    CHECK(handed == 1);
    CHECK(!lx::dcomp::presented(shown_chain));   // (the launcher's page is what the player sees still)

    // the pictures: the game's 1280x720 (the Series S's Output res), then others it is given, a format of 10 bits among them
    struct Look {
        uint32_t w, h;
        int format;
        const char* what;
    };
    uint64_t serial = 0;
    for (const Look& k : {Look{1280, 720, NVN_FORMAT_RGBA8, "1280x720"}, Look{1920, 1080, NVN_FORMAT_RGBA8_SRGB, "1920x1080 sRGB"},
                          Look{1280, 720, NVN_FORMAT_RGB10A2, "1280x720 10 bits"}}) {
        nvn_tex pictures[3];
        for (int i = 0; i < 3; i++) pictures[i] = texture(kPool + uint64_t(i) * (16u << 20), k.w, k.h, k.format, ++serial);
        const int before = presents;
        for (int frame = 0; frame < 20; frame++) {
            const nvn_tex& t = pictures[frame % 3];
            Commands c;   // (kept until the fence passed: the renderer reads it in place)
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &t;
            c.add(NOP_SET_RT, rt);
            nvn_p_clear_color cc{0, 15, {frame % 2 ? 1.0f : 0.0f, frame % 4 / 2 ? 1.0f : 0.0f, 1.0f, 1.0f}};
            c.add(NOP_CLEAR_COLOR, cc);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            const int crop[4] = {0, 0, int(k.w), int(k.h)};
            s.r->nvn_present(&t, crop);
            if (!s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull)) return printf("FAILED: %s: frame %d's fence\n", k.what, frame), stop(1), 1;
            const bool ten = k.format == NVN_FORMAT_RGB10A2;
            const uint32_t r = frame % 2 ? 1 : 0, g = frame % 4 / 2 ? 1 : 0;
            const uint32_t want = ten ? r * 1023u | g * 1023u << 10 | 1023u << 20 | 3u << 30 : r * 255u | g * 255u << 8 | 255u << 16 | 255u << 24;
            if (last_pixel[0] != want || last_pixel[1] != want || last_desc.Width != k.w || last_desc.Height != k.h) {
                printf("FAILED: %s: frame %d shows %08x and %08x in %llux%u, not %08x\n", k.what, frame, last_pixel[0], last_pixel[1],
                       (unsigned long long)last_desc.Width, last_desc.Height, want);
                failures++;
                break;
            }
        }
        CHECK(lx::dcomp::presented(shown_chain));
        printf("%s: %d frames presented\n", k.what, presents - before);
        CHECK(presents - before == 20);
    }
    // a scaled, converting copy, as the game's cutscenes make: a small picture into one twice as wide and high that nothing else
    // wrote (R11G11B10F, no render target yet), and that into the last quarter of the picture shown, whose first quarter another
    // copy writes. The pixel at the middle is the last quarter's first, the last corner's its last
    {
        const nvn_tex first = texture(kPool, 160, 90, NVN_FORMAT_RGBA8, ++serial);
        const nvn_tex between = texture(kPool + (4u << 20), 320, 180, NVN_FORMAT_R11G11B10F, ++serial);
        const nvn_tex other = texture(kPool + (8u << 20), 160, 90, NVN_FORMAT_RGBA8, ++serial);
        const auto copy = [](const nvn_tex& from, const nvn_tex& to, NVNcopyRegion at, bool linear) {
            nvn_p_copy_tt x{};
            x.src = &from, x.dst = &to, x.sr = {0, 0, 0, int(from.d.width), int(from.d.height), 1}, x.dr = at;
            x.flags = linear ? NVN_COPY_FLAGS_LINEAR_FILTER_BIT : 0;
            return x;
        };
        const auto fill = [](Commands& c, const nvn_tex& t, float r, float g, float b) {
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &t;
            c.add(NOP_SET_RT, rt);
            c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {r, g, b, 1.0f}});
        };
        struct Way {
            int format;
            bool linear;
            uint32_t want;       // (0.5, 1, 0: stored as it is, and encoded where the picture is sRGB)
            const char* what;
        };
        for (const Way& k : {Way{NVN_FORMAT_RGBA8, false, 0xFF00FF80, "nearest"}, Way{NVN_FORMAT_RGBA8, true, 0xFF00FF80, "linear"},
                             Way{NVN_FORMAT_RGBA8_SRGB, true, 0xFF00FFBC, "into sRGB"}}) {
            const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, k.format, ++serial);
            Commands c;
            fill(c, first, 0.5f, 1, 0), fill(c, other, 1, 0, 1), fill(c, shown, 0, 0, 1);
            c.add(NOP_COPY_T2T, copy(first, between, {0, 0, 0, 320, 180, 1}, k.linear));
            c.add(NOP_COPY_T2T, copy(between, shown, {640, 360, 0, 640, 360, 1}, k.linear));
            c.add(NOP_COPY_T2T, copy(other, shown, {0, 0, 0, 640, 360, 1}, k.linear));
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            const auto near_by = [&](uint32_t got) {   // (each channel within 1: rounding)
                for (int i = 0; i < 32; i += 8)
                    if (abs(int(got >> i & 255) - int(k.want >> i & 255)) > 1) return false;
                return true;
            };
            if (near_by(last_pixel[0]) && near_by(last_pixel[1])) printf("a scaled copy, %s: %08x\n", k.what, last_pixel[0]);
            else printf("FAILED: a scaled copy, %s, shows %08x and %08x, not %08x\n", k.what, last_pixel[0], last_pixel[1], k.want), failures++;
        }
    }
    {   // the game dispatches one of the shaders prepared: its pipeline is the one made then
        const MadeUp m(7);
        memcpy(guest + kPool + 0x3000000, m.control, sizeof m.control), memcpy(guest + kPool + 0x3001000, m.code, sizeof m.code);
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 1, prog.serial = 1;
        prog.sd[0] = {kPool + 0x3001000, kPool + 0x3000000};
        Commands c;
        c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
        c.add(NOP_DISPATCH, nvn_p_dispatch{1, 1, 1, 0});
        c.end();
        const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
        s.r->nvn_submit_q(&handle, 1, 1);
        NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
        std::lock_guard g(said_mu);
        bool taken = false;
        for (const std::string& l : said)   // (from memory, or from the disk where the driver takes that)
            taken |= l.find("a slow pipeline was made ahead: the game waited 0.0 s") != std::string::npos || l.find("the pipeline store: 1 pipelines loaded") != std::string::npos;
        if (!taken) out("FAILED: the game does not take the pipeline the preparation made"), failures++;
    }
    // twelve programs drawn into a new target, then into one of another format: the first of these waits for its pipeline, and the
    // other eleven's are begun there (issue 36: each was asked for only once the one before it was made)
    {
        constexpr int kDrawn = 12;
        nvn_prog progs[kDrawn]{};
        for (uint32_t i = 0; i < kDrawn; i++) {
            const uint32_t code[] = {0x00077802, 0x3f000000 + i, 0x00000f00, 0x000fe200,   // MOV R7, a number of its own
                                     0x0000794d, 0, 0x03800000, 0x000fea00};               // EXIT
            MadeUp m(0);
            uint8_t stage[0x80 + sizeof code]{};
            const uint32_t header = 1 | 3 << 5 | 1 << 10, bytes = sizeof stage;   // (a vertex program's)
            memcpy(stage, &header, 4), memcpy(stage + 0x80, code, sizeof code);
            for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
            memset(m.control + 0x56, 0, sizeof m.control - 0x56);
            const uint64_t at = kPool + 0x3800000 + i * 0x2000;
            memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, stage, sizeof stage);
            progs[i].magic = 1, progs[i].nstage = 1, progs[i].serial = 2000 + i;
            progs[i].sd[0] = {at + 0x1000, at};
        }
        for (const int format : {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16F}) {
            const nvn_tex into = texture(kPool + (8u << 20), 64, 64, format, ++serial);
            Commands c;
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &into;
            c.add(NOP_SET_RT, rt);
            for (const nvn_prog& p : progs) {
                c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&p, 1});
                c.add(NOP_DRAW, nvn_p_draw{NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3, 0, 1});
            }
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
        }
        std::lock_guard g(said_mu);
        bool begun = false;
        for (const std::string& l : said) begun |= l.find("0 programs being translated, 11 pipelines begun") != std::string::npos;
        if (begun) printf("the frame's other pipelines are begun at the first wait\n");
        else printf("FAILED: the frame's other pipelines are not begun at the first wait\n"), failures++;
    }
    // a pass stores packed colours as 32-bit integers into an image of another format, as the game's does before its upscaler (RGB9E5
    // over the scene's R11G11B10F): what samples it next gets those colours. The second round stores over the first's
    {
        struct Way {
            int format;
            uint32_t bits, want;
            const char* what;
        };
        uint64_t number = 100;
        for (const Way& k : {Way{NVN_FORMAT_RGB9E5F, 0x80020080, 0xFF00FF80, "as RGB9E5"}, Way{NVN_FORMAT_RGB9E5F, 0x80000100, 0xFF0000FF, "as RGB9E5 again"},
                             Way{NVN_FORMAT_RGBA8, 0xFF40C020, 0xFF40C020, "as RGBA8"}, Way{NVN_FORMAT_RGBA8, 0xFF102030, 0xFF102030, "as RGBA8 again"}}) {
            const uint32_t code[] = {0x00027919, 0, 0x00002100, 0x000fe200,               // S2R R2, SR_TID.X
                                     0x00037919, 0, 0x00002200, 0x000fe200,               // S2R R3, SR_TID.Y
                                     0x00047802, k.bits, 0x00000f00, 0x000fe200,          // MOV R4, bits
                                     0x02007b9b, 0x60804804, 0x00100f00, 0x000fe200,      // SUST.P.2D.RGBA image 0, [R2], R4
                                     0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
            MadeUp m(15);   // (16 x 16 threads: the whole image)
            const uint32_t bytes = sizeof code, side = 16;
            for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
            memcpy(m.control + 0x5c, &side, 4);
            const uint64_t at = kPool + 0x3000000 + number * 0x2000;
            memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, code, sizeof code);
            nvn_prog prog{};
            prog.magic = 1, prog.nstage = 1, prog.serial = number++;
            prog.sd[0] = {at + 0x1000, at};
            const nvn_tex image = texture(kPool + (k.format == NVN_FORMAT_RGBA8 ? 0x100000 : 0), 16, 16, k.format, k.format);
            const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
            nvn_view ints{};
            ints.set_format = 1, ints.format = NVN_FORMAT_R32UI;
            s.r->nvn_register_texture(300 + k.format, &image, &ints);
            Commands c;
            nvn_p_bind_handles b{};
            b.stage = 5, b.n = 1, b.h[0] = 300 + k.format;
            c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
            c.add(NOP_BIND_IMG, b);
            c.add(NOP_DISPATCH, nvn_p_dispatch{1, 1, 1, 0});
            nvn_p_copy_tt x{};
            x.src = &image, x.dst = &shown, x.sr = {0, 0, 0, 16, 16, 1}, x.dr = {0, 0, 0, 1280, 720, 1};
            c.add(NOP_COPY_T2T, x);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            for (int go = 0; go < 100; go++) {   // (the first time its pipeline is made on another thread)
                s.r->nvn_submit_q(&handle, 1, 1);
                const int crop[4] = {0, 0, 1280, 720};
                s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                if (last_pixel[0] == k.want && last_pixel[1] == k.want) break;
                Sleep(20);
            }
            if (last_pixel[0] == k.want && last_pixel[1] == k.want) printf("integers stored %s: %08x\n", k.what, last_pixel[0]);
            else printf("FAILED: integers stored %s show %08x and %08x, not %08x\n", k.what, last_pixel[0], last_pixel[1], k.want), failures++;
        }
    }
    // a shader reads a 3D texture, and a later layer of an array, as a plain 2D texture, which D3D12 has no view for: it gets the first
    // slice and that layer, and what is written there later too. First of render targets the game cleared, then of guest memory's
    {
        const uint32_t code[] = {0x00027919, 0, 0x00002100, 0x000fe200,               // S2R R2, SR_TID.X
                                 0x00037919, 0, 0x00002200, 0x000fe200,               // S2R R3, SR_TID.Y
                                 0x02047b66, 0x30800803, 0x049e01ff, 0x001fc200,      // TLD.LZ.2D R4, texture 0, [R2, R3]
                                 0x02007b9b, 0x60804804, 0x00100f00, 0x000fe200,      // SUST.P.2D.RGBA image 0, [R2], R4
                                 0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
        MadeUp m(15);
        const uint32_t bytes = sizeof code, side = 16;
        for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
        memcpy(m.control + 0x5c, &side, 4);
        const uint64_t at = kPool + 0x3900000;
        memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, code, sizeof code);
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 1, prog.serial = 3000;
        prog.sd[0] = {at + 0x1000, at};
        const nvn_tex image = texture(kPool + 0x100000, 16, 16, NVN_FORMAT_RGBA8, ++serial);
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        nvn_view ints{};
        ints.set_format = 1, ints.format = NVN_FORMAT_R32UI;
        s.r->nvn_register_texture(500, &image, &ints);
        const uint32_t first = 0xFF40C020, other = 0xFF102030, later = 0xFF205010;   // (as a float's bits: the texels are R32F)
        int id = 501;
        for (const bool volume : {true, false})
            for (const int way : {0, 1, 2}) {   // (each layer cleared as a target, or as a region of the texture; or guest memory)
                const bool memory = way == 2;
                nvn_tex t{};
                t.magic = 1, t.serial = ++serial, t.gpu = kPool + 0x3A00000 + (uint64_t)(id - 501) * 0x20000;
                t.d.target = volume ? NVN_TEXTURE_TARGET_3D : NVN_TEXTURE_TARGET_2D_ARRAY, t.d.format = NVN_FORMAT_R32F;
                t.d.width = t.d.height = 16, t.d.depth = 4, t.d.levels = 1;
                t.d.swizzle_r = NVN_TEXTURE_SWIZZLE_R, t.d.swizzle_g = NVN_TEXTURE_SWIZZLE_G, t.d.swizzle_b = NVN_TEXTURE_SWIZZLE_B,
                t.d.swizzle_a = NVN_TEXTURE_SWIZZLE_A;
                nvn_tex_layout(&t.d, &t.L);
                NEED(t.L.size <= 0x20000);
                nvn_view layer{};
                const int wanted = volume ? 0 : 2;
                if (!volume) layer.set_layers = 1, layer.min_layer = uint16_t(wanted), layer.nlayers = 1;
                s.r->nvn_register_texture(id, &t, &layer);
                for (const uint32_t value : {first, later}) {
                    Commands c;
                    if (memory) {   // (all of it one value: how a volume's slices lie is the layout's own test)
                        if (value == later) break;
                        const uint64_t from = volume ? 0 : t.L.layer_size * 2, n = volume ? t.L.size : t.L.layer_size;
                        for (uint64_t k = 0; k < t.L.size / 4; k++) memcpy(guest + t.gpu + k * 4, &other, 4);
                        for (uint64_t k = 0; k < n / 4; k++) memcpy(guest + t.gpu + from + k * 4, &value, 4);
                    } else if (way == 1) {   // (the one wanted first: a clear of another leaves it alone)
                        for (int k = 0; k < 4; k++) {
                            nvn_p_clear_tex ct{};
                            ct.tex = &t, ct.mask = 15, ct.r = {0, 0, (wanted + k) % 4, 16, 16, 1};
                            memcpy(&ct.c.f[0], k ? &other : &value, 4);
                            c.add(NOP_CLEAR_TEX, ct);
                        }
                    } else {
                        for (int k = 0; k < 4; k++) {
                            nvn_p_set_rt rt{};
                            rt.n = 1, rt.color[0] = &t, rt.has_cview[0] = 1;
                            rt.cview[0].set_layers = 1, rt.cview[0].min_layer = uint16_t(k), rt.cview[0].nlayers = 1;
                            c.add(NOP_SET_RT, rt);
                            nvn_p_clear_color cc{0, 15, {0, 0, 0, 0}};
                            memcpy(&cc.rgba[0], k == wanted ? &value : &other, 4);
                            c.add(NOP_CLEAR_COLOR, cc);
                        }
                    }
                    nvn_p_bind_handles x{}, i{};
                    x.stage = i.stage = 5, x.n = i.n = 1, x.h[0] = uint32_t(id), i.h[0] = 500;
                    c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
                    c.add(NOP_BIND_TEX, x), c.add(NOP_BIND_IMG, i);
                    c.add(NOP_DISPATCH, nvn_p_dispatch{1, 1, 1, 0});
                    nvn_p_copy_tt to{};
                    to.src = &image, to.dst = &shown, to.sr = {0, 0, 0, 16, 16, 1}, to.dr = {0, 0, 0, 1280, 720, 1};
                    c.add(NOP_COPY_T2T, to);
                    c.end();
                    const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
                    s.r->nvn_submit_q(&handle, 1, 1);
                    const int crop[4] = {0, 0, 1280, 720};
                    s.r->nvn_present(&shown, crop);
                    NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                    const char* what = volume ? "a 3D texture's first slice" : "an array's third layer";
                    if (last_pixel[0] == value && last_pixel[1] == value)
                        printf("%s read as 2D%s: %08x\n", what, memory ? ", of guest memory" : way ? ", its region cleared" : value == later ? ", written again" : "", value);
                    else printf("FAILED: %s read as 2D%s shows %08x and %08x, not %08x\n", what, memory ? ", of guest memory" : way ? ", its region cleared" : "", last_pixel[0], last_pixel[1], value), failures++;
                }
                id++;
            }
    }
    // texture packs: an image stands for a texture the game samples, known by its bytes alone. A compute shader fetches the texture's texels
    // at a level into an image, and two parts of that are shown
    {
        namespace tp = mkwvk::texture_pack;
        const auto program = [&](uint32_t level) {
            const uint32_t code[] = {0x00027919, 0, 0x00002100, 0x000fe200,               // S2R R2, SR_TID.X
                                     0x00037919, 0, 0x00002200, 0x000fe200,               // S2R R3, SR_TID.Y
                                     0x00087802, level, 0x00000f00, 0x000fe200,           // MOV R8, level
                                     0x02047b66, 0x30800808, 0x059e0f06, 0x001fc200,      // TLD.LL.2D R4, R6, texture 0, [R2, R3], R8
                                     0x02007b9b, 0x60804804, 0x00100f00, 0x000fe200,      // SUST.P.2D.RGBA image 0, [R2], R4
                                     0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
            MadeUp m(15);
            const uint32_t bytes = sizeof code, side = 16;
            for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
            memcpy(m.control + 0x5c, &side, 4);
            const uint64_t at = kPool + 0x3b00000 + level * 0x2000;
            memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, code, sizeof code);
            nvn_prog prog{};
            prog.magic = 1, prog.nstage = 1, prog.serial = 4500 + level;
            prog.sd[0] = {at + 0x1000, at};
            return prog;
        };
        const nvn_prog level0 = program(0), level1 = program(1);
        const nvn_tex image = texture(kPool + 0x110000, 16, 16, NVN_FORMAT_RGBA8, ++serial);
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        s.r->nvn_register_texture(700, &image, nullptr);
        struct Part {
            int x, y;
        };
        // (the picture's middle shows 4 x 4 texels from `a`, its last corner those from `b`)
        const auto copy_shown = [&](Commands& c, const nvn_tex& from, Part a, Part b) {
            nvn_p_copy_tt x{};
            x.src = &from, x.dst = &shown, x.sr = {a.x, a.y, 0, 4, 4, 1}, x.dr = {0, 0, 0, 1200, 600, 1};
            c.add(NOP_COPY_T2T, x);
            x.sr = {b.x, b.y, 0, 4, 4, 1}, x.dr = {1200, 600, 0, 80, 120, 1};
            c.add(NOP_COPY_T2T, x);
        };
        const auto go = [&](Commands& c) {
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_submit_q(&handle, 1, 1), s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
        };
        const auto fetch = [&](Commands& c, int id, const nvn_prog& prog) {
            nvn_p_bind_handles t{}, i{};
            t.stage = i.stage = 5, t.n = i.n = 1, t.h[0] = uint32_t(id), i.h[0] = 700;
            c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
            c.add(NOP_BIND_TEX, t), c.add(NOP_BIND_IMG, i);
            c.add(NOP_DISPATCH, nvn_p_dispatch{1, 1, 1, 0});
        };
        const auto sampled = [&](int id, const nvn_prog& prog, Part a, Part b) {
            Commands c;
            fetch(c, id, prog), copy_shown(c, image, a, b), go(c);
        };
        const auto near_to = [](uint32_t a, uint32_t b) {
            for (int c = 0; c < 24; c += 8)
                if (abs(int(a >> c & 255) - int(b >> c & 255)) > 1) return false;
            return true;
        };
        // (an image may take some frames: decoded on a thread, then given to the GPU)
        const auto until = [&](const char* what, uint32_t a, uint32_t b, auto&& draw, int frames = 200) {
            for (int k = 0; k < frames; k++) {
                draw();
                if (near_to(last_pixel[0], a) && near_to(last_pixel[1], b)) return void(printf("texture packs: %s: %08x and %08x\n", what, last_pixel[0], last_pixel[1]));
                Sleep(5);
            }
            printf("FAILED: texture packs: %s shows %08x and %08x, not %08x and %08x\n", what, last_pixel[0], last_pixel[1], a, b), failures++;
        };
        // (each bytes of its own: a texture is nothing else to a pack)
        const auto fill = [&](const nvn_tex& t, uint32_t colour) {
            for (uint64_t k = 0; k < t.L.size / 4; k++) memcpy(guest + t.gpu + k * 4, &colour, 4);
        };
        const auto row = [&](const nvn_tex& t, uint32_t id) {
            const uint8_t* const p = guest + t.gpu;
            return PackRow{tp::full_hash(t.L.size, [&](uint64_t at, uint64_t) { return p + at; }),
                           tp::sample_signature(t.L.size, [&](uint64_t at, uint8_t* to) { return memcpy(to, p + at, 64), true; }), t.L.size, id};
        };
        const auto give = [&](std::vector<PackRow> rows) {
            std::lock_guard g(packs_mu);
            pack_rows = std::move(rows), pack_generation++;
        };
        // (an image of cells of 8 x 8 texels, each a colour the blocks hold as it is)
        const auto cell = [](uint32_t x, uint32_t y) {
            constexpr uint32_t r[4] = {0x21, 0x42, 0x84, 0xC6}, g[4] = {0x20, 0x41, 0x82, 0xC3};
            return r[x & 3] | g[y & 3] << 8 | 0xFFFF0000u;
        };
        const auto cells = [&](uint32_t w, uint32_t h) {
            PackPicture p{w, h, std::vector<uint32_t>(size_t(w) * h)};
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++) p.px[size_t(y) * w + x] = cell(x / 8, y / 8);
            return p;
        };
        const uint32_t own = 0xFF204060, own2 = 0xFF602040, own3 = 0xFF804020, own4 = 0xFF305070, blank = 0xFF000000;
        const nvn_tex plain = texture(kPool + 0x120000, 16, 16, NVN_FORMAT_RGBA8, ++serial), light = texture(kPool + 0x130000, 16, 16, NVN_FORMAT_RGBA8_SRGB, ++serial);
        nvn_tex turned = texture(kPool + 0x140000, 16, 16, NVN_FORMAT_RGBA8, ++serial);
        turned.d.swizzle_r = NVN_TEXTURE_SWIZZLE_B, turned.d.swizzle_b = NVN_TEXTURE_SWIZZLE_R;
        fill(plain, own), fill(light, own2), fill(turned, own3);
        s.r->nvn_register_texture(701, &plain, nullptr), s.r->nvn_register_texture(702, &light, nullptr), s.r->nvn_register_texture(703, &turned, nullptr);
        const auto swapped = [](uint32_t c) { return (c & 0xFF00FF00) | (c >> 16 & 255) | (c & 255) << 16; };
        const Part a{2, 2}, b{10, 10}, right{4, 0}, down{0, 4};
        until("none on", own, own, [&] { sampled(701, level0, a, b); });
        until("none on, a texture of one level", blank, blank, [&] { sampled(701, level1, a, b); });
        CHECK(!pack_decodes);
        {
            std::lock_guard g(packs_mu);
            pack_pictures[1] = cells(32, 32), pack_pictures[3] = cells(30, 30), pack_pictures[4] = cells(16, 2048);
            pack_pictures[6] = {64, 64, std::vector<uint32_t>(64 * 64, 0xFF426542)};
            pack_pictures[2] = {64, 64, std::vector<uint32_t>(64 * 64, 0xFFBD8242)};   // (sRGB codes: as light 0x82, 0x39 and 0x0E)
        }
        give({row(plain, 1), row(light, 2), row(turned, 3)});
        until("one on", cell(0, 0), cell(1, 1), [&] { sampled(701, level0, a, b); });
        until("its second level", cell(1, 0), cell(0, 1), [&] { sampled(701, level1, right, down); });
        until("of an sRGB texture", 0xFF82390E, 0xFF82390E, [&] { sampled(702, level0, a, b); });
        until("no whole blocks, by the game's swizzle", swapped(cell(0, 0)), swapped(cell(1, 1)), [&] { sampled(703, level0, a, b); });
        until("a copy of the texture has the game's own", own, own, [&] {
            Commands c;
            fetch(c, 701, level0), copy_shown(c, plain, a, b), go(c);
        });
        until("and it is sampled as the pack's still", cell(0, 0), cell(1, 1), [&] { sampled(701, level0, a, b); }, 1);
        CHECK(pack_decodes == 3 && !pack_given);   // (each once, and given back)
        // (the CPU writes other bytes there, and then the first again: known by its bytes, at once)
        fill(plain, own4), touched.push_back(uint32_t(plain.gpu >> 12));
        until("its bytes are others now", own4, own4, [&] { sampled(701, level0, a, b); }, 1);
        fill(plain, own), touched.push_back(uint32_t(plain.gpu >> 12));
        until("and the same again", cell(0, 0), cell(1, 1), [&] { sampled(701, level0, a, b); }, 3);
        CHECK(pack_decodes == 3);
        // (the GPU writes one: it is the game's content from then on)
        until("the GPU copied into it", swapped(own2), swapped(own3), [&] {
            Commands c;
            nvn_p_copy_tt x{};
            x.src = &image, x.dst = &turned, x.sr = x.dr = {0, 0, 0, 8, 8, 1};
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &image;
            c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {0x40 / 255.0f, 0x20 / 255.0f, 0x60 / 255.0f, 1.0f}});
            c.add(NOP_COPY_T2T, x);
            fetch(c, 703, level0), copy_shown(c, image, a, b), go(c);
        }, 3);
        give({row(plain, 6), row(light, 2)});
        until("another image for it", 0xFF426542, 0xFF426542, [&] { sampled(701, level0, a, b); });
        give({row(light, 2)});
        until("the pack without it", own, own, [&] { sampled(701, level0, a, b); });
        until("and the other still on", 0xFF82390E, 0xFF82390E, [&] { sampled(702, level0, a, b); });
        give({row(plain, 4), row(light, 2)});
        until("another pack's image, too tall for a console", cell(0, 0), cell(0, 1), [&] { sampled(701, level0, {0, 0}, {0, 4}); });
        give({});
        until("all of them off", own, own, [&] { sampled(701, level0, a, b); });
        bool halved = false;
        {
            std::lock_guard g(said_mu);
            for (const std::string& l : said) halved |= l.find("16x2048, held at 8x1024 in blocks") != std::string::npos;
        }
        CHECK(halved && !pack_given);
        // (more images than a console has room for: the ones past it stay the game's own, and get theirs once the others are not drawn)
        constexpr int kMany = 24, kFirst = 710;
        constexpr double kEach = 1022.0 * 1022 * 4 * 4 / 3 / 1048576;   // (MB, with its levels: no whole blocks, so as it is)
        std::vector<nvn_tex> many;
        std::vector<PackRow> rows;
        {
            std::lock_guard g(packs_mu);
            pack_pictures[5] = cells(1022, 1022);
            for (uint32_t i = 0; i < kMany; i++) pack_pictures[100 + i] = pack_pictures[5];
        }
        const auto own_of = [](int i) { return 0xFF000000u | uint32_t(0x10 + i * 8) << 16 | 0x7030; };
        for (int i = 0; i < kMany; i++) {
            many.push_back(texture(kPool + 0x150000 + uint64_t(i) * 0x10000, 16, 16, NVN_FORMAT_RGBA8, ++serial));
            fill(many.back(), own_of(i)), rows.push_back(row(many.back(), 100 + uint32_t(i)));
        }
        for (int i = 0; i < kMany; i++) s.r->nvn_register_texture(kFirst + i, &many[size_t(i)], nullptr);
        give(rows);
        const auto draw = [&](int from, int to) {   // (each of them drawn, the last one shown)
            Commands c;
            for (int i = from; i < to; i++) fetch(c, kFirst + i, level0);
            copy_shown(c, image, a, b), go(c);
        };
        const int before = pack_decodes;
        for (int k = 0; k < 100; k++) draw(0, kMany), Sleep(5);
        int with = 0;
        for (int i = 0; i < kMany; i++) {
            draw(i, i + 1);
            const bool has = near_to(last_pixel[0], cell(0, 0)) && near_to(last_pixel[1], cell(1, 1)), none = near_to(last_pixel[0], own_of(i)) && near_to(last_pixel[1], own_of(i));
            CHECK(has != none);
            with += has;
        }
        printf("texture packs: %d of %d images of %.1f MB held: %.0f MB\n", with, kMany, kEach, with * kEach);
        CHECK(with >= 12 && with * kEach <= 96 && pack_decodes - before == with && !pack_given);
        until("one more than there was room for, the others not drawn for a while", cell(0, 0), cell(1, 1), [&] { draw(kMany - 1, kMany); }, 300);
        give({});
        until("all of them off again", own_of(0), own_of(0), [&] { draw(0, 1); });
    }
    // the game's upscale in play, a network that does not translate here: AMD FSR 1's pass draws it at 50 %, and the Sharpness row
    // over it. One colour all over stays what it is, squared back. Then the row's AMD FSR 3.1: its passes made and their trial right
    {
        static LsSettings rows[4]{};   // (read for the rest of the run)
        const uint8_t none[16]{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        MadeUp m(1);
        const uint32_t bytes = sizeof none;
        for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
        m.control[0xb3] = 1, m.control[0xb6] = 1;   // (a texture and an image)
        const uint64_t at = kPool + 0x3400000;
        memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, none, sizeof none);
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 1, prog.serial = 900;
        prog.sd[0] = {at + 0x1000, at};
        const nvn_tex in = texture(kPool + (24u << 20), 640, 360, NVN_FORMAT_RGB9E5F, ++serial);
        const nvn_tex out_ = texture(kPool + (32u << 20), 1280, 720, NVN_FORMAT_R11G11B10F, ++serial);
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        const uint32_t half_one_none = 0x80020080;   // (0.5, 1, 0)
        for (uint64_t k = 0; k < in.L.size / 4; k++) memcpy(guest + in.gpu + k * 4, &half_one_none, 4);
        const nvn_view whole{};
        s.r->nvn_register_texture(400, &in, &whole), s.r->nvn_register_texture(401, &out_, &whole);
        for (int k = 0; k < 2; k++) {
            rows[k].size = sizeof rows[k], rows[k].layout = LS_SETTINGS_LAYOUT, rows[k].resolution = 4, rows[k].dlss = 1;
            rows[k].sharpness = k ? 50 : 0;
            CHECK(s.r->settings_apply(&rows[k], &rows[k]) == 1);
            Commands c;
            nvn_p_bind_handles t{};
            t.stage = 5, t.n = 1, t.h[0] = 400;
            nvn_p_bind_handles i = t;
            i.h[0] = 401;
            c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
            c.add(NOP_BIND_TEX, t), c.add(NOP_BIND_IMG, i);
            c.add(NOP_DISPATCH, nvn_p_dispatch{160, 90, 1, 0});
            nvn_p_copy_tt x{};
            x.src = &out_, x.dst = &shown, x.sr = {0, 0, 0, 640, 360, 1}, x.dr = {0, 0, 0, 1280, 720, 1};
            c.add(NOP_COPY_T2T, x);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            const auto right = [](uint32_t p) { return abs(int(p & 255) - 0x40) <= 1 && (p >> 8 & 255) >= 254 && !(p >> 16 & 255); };
            bool drawn = false;
            {
                std::lock_guard g(said_mu);
                for (const std::string& l : said)
                    drawn |= l.find(k ? "sharpness: 50% on the 3D scene" : "AMD FSR 1's edge-following pass, 640x360 to 1280x720") != std::string::npos;
            }
            if (drawn && right(last_pixel[0]) && right(last_pixel[1])) printf("the game's upscale%s: %08x\n", k ? ", sharpened" : "", last_pixel[0]);
            else printf("FAILED: the game's upscale%s: %s, %08x and %08x\n", k ? ", sharpened" : "", drawn ? "drawn" : "not drawn", last_pixel[0], last_pixel[1]), failures++;
            if (!k) continue;
            rows[2] = rows[1], rows[2].dlss = 3;
            CHECK(s.r->settings_apply(&rows[2], &rows[2]) == 1);
            bool ready = false, refused = false;
            for (int go = 0; go < 1500 && !ready && !refused; go++) {
                s.r->nvn_submit_q(&handle, 1, 1);
                s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                Sleep(20);
                std::lock_guard g(said_mu);
                for (const std::string& l : said) {
                    ready |= l.find("AMD FSR 3.1: ready") != std::string::npos;
                    refused |= l.find("AMD FSR 3.1 does not run here") != std::string::npos;
                }
            }
            LsCapabilities caps{};
            const bool offered = s.r->capabilities(&caps) == 1 && caps.size == sizeof caps && (caps.has & LS_CAP_FSR3);
            if (ready && offered) printf("AMD FSR 3.1: ready\n");
            else printf("FAILED: AMD FSR 3.1: %s, %s\n", ready ? "ready" : refused ? "refused" : "no answer", offered ? "offered" : "not offered"), failures++;

            // the Frame generation row: each frame is presented twice, a made one first. The scene stands still, with a HUD (red)
            // drawn into its last corner after the upscale: both presents have the scene in the middle and the HUD in the corner
            const nvn_tex hud = texture(kPool + (40u << 20), 64, 64, NVN_FORMAT_R11G11B10F, ++serial);
            const uint32_t red = 0x3C0;
            for (uint64_t i = 0; i < hud.L.size / 4; i++) memcpy(guest + hud.gpu + i * 4, &red, 4);
            Commands with_hud;
            with_hud.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
            with_hud.add(NOP_BIND_TEX, t), with_hud.add(NOP_BIND_IMG, i);
            with_hud.add(NOP_DISPATCH, nvn_p_dispatch{160, 90, 1, 0});
            nvn_p_copy_tt over{};
            over.src = &hud, over.dst = &out_, over.sr = {0, 0, 0, 64, 64, 1}, over.dr = {1280 - 64, 720 - 64, 0, 64, 64, 1};
            nvn_p_copy_tt whole_ = x;   // (near enough texel for texel: a copy between formats is a scaled one)
            whole_.sr = {1, 1, 0, 1279, 719, 1};
            with_hud.add(NOP_COPY_T2T, over), with_hud.add(NOP_COPY_T2T, whole_);
            with_hud.end();
            const uint64_t hud_handle = uint64_t(uintptr_t(with_hud.bytes.data()));
            rows[3] = rows[2], rows[3].frame_generation = 2;
            CHECK(s.r->settings_apply(&rows[3], &rows[3]) == 1);
            ready = refused = false;
            bool made = false, apart = false;
            for (int go = 0; go < 1500 && !made && !refused; go++) {
                const int was = presents;
                s.r->nvn_submit_q(&hud_handle, 1, 1);
                s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                Sleep(20);
                std::lock_guard g(said_mu);
                for (const std::string& l : said) {
                    ready |= l.find("AMD FSR 3.1 frame generation: ready") != std::string::npos;
                    refused |= l.find("AMD FSR 3.1 frame generation does not run here") != std::string::npos;
                    apart |= l.find("(1280x720, the HUD apart;") != std::string::npos;
                }
                made = ready && apart && presents == was + 2;
            }
            const auto corner = [](uint32_t p) { return (p & 255) >= 254 && (p >> 8 & 255) <= 1 && (p >> 16 & 255) <= 1; };
            const bool same = right(before_pixel[0]) && right(last_pixel[0]) && corner(before_pixel[1]) && corner(last_pixel[1]);
            if (made && same) printf("AMD FSR 3.1's frame generation: a made frame %08x %08x, the game's %08x %08x\n", before_pixel[0], before_pixel[1], last_pixel[0], last_pixel[1]);
            else printf("FAILED: AMD FSR 3.1's frame generation: %s, %s, the made frame shows %08x and %08x, the game's %08x and %08x\n",
                        refused ? "refused" : ready ? "ready" : "no answer", made ? "made" : "none made", before_pixel[0], before_pixel[1],
                        last_pixel[0], last_pixel[1]), failures++;

            // a picture shown smaller than the upscale's: its images are made once for it, not again in each frame
            const auto images_made = [&] {
                std::lock_guard g(said_mu);
                int n = 0;
                for (const std::string& l : said) n += l.find("frame generation: the HUD's images made") != std::string::npos;
                return n;
            };
            const int before_smaller = images_made(), smaller[4] = {0, 0, 1200, 700};
            for (int go = 0; go < 12; go++) {
                s.r->nvn_submit_q(&hud_handle, 1, 1);
                s.r->nvn_present(&shown, smaller);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            }
            const int again = images_made() - before_smaller;
            s.r->nvn_submit_q(&hud_handle, 1, 1);
            s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            if (again == 1) printf("frame generation: a smaller picture's images made once\n");
            else printf("FAILED: frame generation: a smaller picture's images made %d times in 12 frames\n", again), failures++;
        }
    }
    int64_t shown = 0, draws = 0;
    int w = 0, h = 0;
    s.r->frame_info(&shown, &draws, &w, &h);
    CHECK(shown >= 67 && w == 1280 && h == 720);
    {
        std::lock_guard g(said_mu);
        for (const std::string& l : said)
            if (l.find(" failed (0x") != std::string::npos || l.find("device lost") != std::string::npos ||
                l.find("a texture copy is left out") != std::string::npos || l.find("a storage image (") != std::string::npos)
                printf("FAILED: the renderer said: %s\n", l.c_str()), failures++;
    }
    out(failures ? "FAILED" : "ok");
    stop(failures ? 1 : 0);
}

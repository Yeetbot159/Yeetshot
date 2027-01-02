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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include "../../../gpu/d3d12/d3d_prepare_api.h"
#include "../../../game/game.h"
#include "../../../gpu/vk/texture_pack.h"
#include "../../../gpu/vk/ui_draw.h"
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

// ---- the made-up game's memory: a 4 GB window with a pool committed, and two small ones that only the buffer copies use ----
constexpr uint64_t kWindow = 1ull << 32, kPool = 0x10000000, kPoolSize = 64ull << 20, kSmallPool = 1 << 20;
constexpr uint64_t kSecond = kPool + kPoolSize, kThird = kSecond + kSmallPool, kPoolsEnd = kThird + kSmallPool;
uint8_t* guest;
uint8_t* guest_base() { return guest; }
uint64_t guest_size() { return kWindow; }
uint8_t* gpu_ptr(uint64_t at, uint64_t* avail) {
    const bool in = at >= kPool && at < kPoolsEnd;
    if (avail) *avail = in ? kPoolsEnd - at : 0;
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
void wrote(uint64_t at, uint64_t n) {
    for (uint64_t page = at >> 12; page <= (at + n - 1) >> 12; page++) touched.push_back(uint32_t(page));
}
// (the buffer copies' part of the pool: not zero as the pool is opened, by whichever check comes first. A pool's zero 64 KB blocks get no copy
// on the GPU, and a game's buffer copy into one is the CPU's, late)
constexpr uint64_t kCopies = kPool + 0x3e00000, kCopiesSize = 0x30000;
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
    const uint64_t all[3][2] = {{kPool, kPoolSize}, {kSecond, kSmallPool}, {kThird, kSmallPool}};
    memcpy(to, all, sizeof all[0] * size_t(max < 0 ? 0 : max < 3 ? max : 3));
    return 3;
}
int64_t now_ns() {
    LARGE_INTEGER a, f;
    QueryPerformanceCounter(&a), QueryPerformanceFrequency(&f);
    return int64_t(double(a.QuadPart) / double(f.QuadPart) * 1e9);
}

std::atomic<int> depth_minus_w{0};   // (the clip space's depth: 0 to 1, or the game's own -1 to 1)
// (the game's overlays: one quad over the picture's last corner, of 50 % linear grey, a plain one or a gradient between two of it)
std::atomic<int> menu{0};   // (0 none, 1 plain, 2 a gradient)
const MkwUiFrame* ui_present(const MkwUiInput*, uint32_t w, uint32_t h, MkwUiOutput*) {
    static MkwUiQuad quad;
    static MkwUiClip clip;
    static MkwUiBatch batch;
    static MkwUiFrame f;
    if (!menu) return nullptr;
    const float right = float(w), bottom = float(h);
    quad = {}, clip = {}, batch = {};
    const float box[4] = {right - 64, bottom - 64, right, bottom}, grey[4] = {0.5f, 0.5f, 0.5f, 1};
    memcpy(quad.rect, box, sizeof box), memcpy(quad.color, grey, sizeof grey);
    clip.rect[2] = clip.round[2] = right, clip.rect[3] = clip.round[3] = bottom;
    if (menu == 2) {
        quad.kind = MKW_UI_QUAD_GRADIENT, memcpy(quad.border_color, grey, sizeof grey);
        quad.uv[0] = right - 32, quad.uv[1] = bottom - 32, quad.uv[2] = quad.uv[3] = 64;
    }
    batch.kind = MKW_UI_BATCH_QUADS, batch.count = 1;
    f = {};
    static uint64_t serial;
    f.version = MKW_UI_VERSION, f.width = w, f.height = h, f.serial = ++serial;
    f.quads = &quad, f.nquads = 1, f.clips = &clip, f.nclips = 1, f.batches = &batch, f.nbatches = 1;
    return &f;
}
// ---- the mods' output effects, as the game side lists them (game.h GamePassList) ----
std::atomic<const GamePassList*> passes{nullptr};
std::atomic<int> world_drawn{1};
// ---- what the mods draw in the world, as the game side lists it (game.h GameWorldList, GameWorldModelList) ----
std::atomic<const GameWorldList*> world_shapes{nullptr};
std::atomic<const GameWorldModelList*> world_models{nullptr};
struct Told {
    int state = -1;
    uint32_t us = 0;
    std::string why;
};
std::mutex told_mu;
std::map<uint64_t, Told> told;   // (what the renderer made of each, its last word)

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

// ---- the recording, as the menu's row asks for it and the app takes it (xbox/app/recorder.h) ----
std::atomic<int> record_row{0}, record_says{longshot_record::kOff}, record_got{0}, record_asked[4]{};
std::vector<uint8_t> record_nv12;   // (the last picture handed over)
std::atomic<int64_t> record_at{0};
int recorded(int what, const longshot_record::Picture* p) {
    record_asked[what & 3]++;
    if (what == longshot_record::kStart) record_says = longshot_record::kOn;
    if (what == longshot_record::kStop) record_says = longshot_record::kOff;
    if (what == longshot_record::kPicture && p && p->size == sizeof *p && p->bytes == longshot_record::kBytes && p->at > record_at)
        record_nv12.assign(p->nv12, p->nv12 + p->bytes), record_at = p->at, record_got++;
    return record_says;
}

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
    h.depth_minus_w = [] { return int(depth_minus_w); };
    h.gpu_pools = gpu_pools;
    h.maps_generation = h.vmap_generation = [] { return uint32_t(1); };
    h.options_path = [] { return ""; };
    h.game_setting_get = [](const char* key) { return strcmp(key, "record_gameplay") ? 0 : record_row.load(); };
    h.game_setting_set = [](const char* key, int v) {
        if (!strcmp(key, "record_gameplay")) record_row = v;
    };
    h.ui_present = ui_present;
    h.game_post_passes = []() -> const GamePassList* { return passes; };
    h.game_post_report = [](uint64_t id, int state, uint32_t us, const char* why) {
        std::lock_guard g(told_mu);
        told[id] = {state, us, why ? why : ""};
    };
    h.game_world_draws = []() -> const GameWorldList* { return world_shapes; };
    h.game_world_models = []() -> const GameWorldModelList* { return world_models; };
    h.wide_sides = [](MkwVkWideSides* out) { *out = {}, out->world = world_drawn; };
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

// ---- the console's count of the app's memory, as the launcher hands it over (launcher.cpp): made up. 0: it does not say ----
constexpr int kLimitMb = 5024;
std::atomic<uint64_t> console_says{0};

// ---- DXGI: the software adapter shown as a card, and each present's buffer read ----
bool own_swapchain = false;
ID3D12CommandQueue* queue;       // (the renderer's, as it makes its swapchain with it)
std::atomic<int> presents{0}, handed{0};
uint32_t last_pixel[2];          // (the last present's: at its middle and in its last corner)
uint32_t before_pixel[2];        // (the present's before it)
D3D12_RESOURCE_DESC last_desc;
std::vector<uint32_t> last_picture;   // (the last present's, whole)
uint32_t shown_at(uint32_t x, uint32_t y) { return last_picture[size_t(y) * size_t(last_desc.Width) + x]; }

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
    last_picture.resize(size_t(bd.Width) * bd.Height);
    for (UINT y = 0; y < bd.Height; y++) memcpy(&last_picture[size_t(y) * size_t(bd.Width)], p + y * foot.Footprint.RowPitch, size_t(bd.Width) * 4);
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

// ---- HDR10: a TV as the app answers for it (dcomp_shim.h), and the colours the swapchain is given ----
std::atomic<int> tv{int(lx::dcomp::HdrScreen::offered)}, tv_wanted{-1};
lx::dcomp::HdrScreen tv_asked(int want) { return tv_wanted = want, lx::dcomp::HdrScreen(tv.load()); }
std::atomic<int> colours{DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709}, colours_asked{0};
std::atomic<bool> colours_refused{false};
// (not passed on: whether DXGI takes them is this machine's matter)
HRESULT(STDMETHODCALLTYPE* real_colours)(IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);
HRESULT STDMETHODCALLTYPE my_colours(IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE c) {
    colours_asked++;
    if (colours_refused && c != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) return DXGI_ERROR_UNSUPPORTED;
    return colours = c, S_OK;
}
double pq(double nits) {   // (SMPTE ST 2084)
    const double l = pow(std::clamp(nits / 10000, 0.0, 1.0), 0.1593017578125);
    return pow((0.8359375 + 18.8515625 * l) / (1 + 18.6875 * l), 78.84375);
}
// An sRGB colour (0 to 1) as the HDR row's Expanded shows it, in 10 bits: to light, its highlights (past 60 % of white) up to the
// peak, Rec. 2020's colours, the peak the limit
uint32_t expanded(double r, double g, double b, double white, double peak) {
    const auto light = [](double c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); };
    r = light(r), g = light(g), b = light(b);
    const double over = std::clamp((0.2126 * r + 0.7152 * g + 0.0722 * b - 0.6) / 0.4, 0.0, 1.0), up = white * (1 + (peak / white - 1) * over * over);
    double wide[3] = {(0.6274 * r + 0.3293 * g + 0.0433 * b) * up, (0.0691 * r + 0.9195 * g + 0.0114 * b) * up, (0.0164 * r + 0.0880 * g + 0.8956 * b) * up};
    const double y = 0.2627 * wide[0] + 0.6780 * wide[1] + 0.0593 * wide[2], down = y > peak ? peak / y : 1;
    uint32_t to = 3u << 30;
    for (int i = 0; i < 3; i++) to |= uint32_t(pq(wide[i] * down) * 1023 + 0.5) << (10 * i);
    return to;
}
bool near_(uint32_t a, uint32_t b, int by) {   // (two 10-bit colours)
    for (int i = 0; i < 30; i += 10)
        if (abs(int(a >> i & 1023) - int(b >> i & 1023)) > by) return false;
    return true;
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
        patch(s3, 38, my_colours, &real_colours);   // (SetColorSpace1)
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
std::atomic<int> window_mhz{60000};
MkwVkWindow window{MKWVK_WINDOW_VERSION, [](void*, void*, void*) { return 0; },
                   [](void*, int* w, int* h) { *w = window_w, *h = window_h; }, nullptr, [](void*) { return window_mhz.load(); },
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
    else
        reinterpret_cast<void (*)(uint64_t (*)())>(lx::modules::proc_address(m, "longshot_d3d12_memory_asks"))([] { return console_says.load(); });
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

/// A pixel of a 1280x720 screenshot's file: a row's filter and its pixels, in stored blocks of 65,535 bytes, after the signature, the
/// header and two bytes
uint32_t png_pixel(const std::vector<uint8_t>& b, size_t x, size_t y) {
    const size_t at = y * (1280 * 3 + 1) + 1 + x * 3;
    uint32_t v = 0;
    for (size_t c = 0; c < 3; c++) {
        const size_t in = 43 + at + c + 5 * ((at + c) / 65535 + 1);
        v |= (in < b.size() ? uint32_t(b[in]) : 0x99u) << (8 * c);
    }
    return v;
}

// ---- the mods' output effects: the CRT filter's and Colour vision's own shaders, as the builder compiles them ----
std::vector<uint32_t> spirv(const std::string& folder, const char* name) {
    std::vector<uint32_t> w;
    FILE* f = fopen((folder + "\\" + name + ".glsl.spv").c_str(), "rb");
    if (!f) return printf("FAILED: no %s.glsl.spv\n", name), failures++, w;
    uint32_t v;
    while (fread(&v, 4, 1, f) == 1) w.push_back(v);
    fclose(f);
    return w;
}
/// An effect as a mod makes it: its passes, each with its shader, its block of params and how its image is made
struct MadeEffect {
    uint64_t id = 0;
    const char* owner = "";
    bool on = true;
    uint32_t when = GAME_OUT_ALWAYS;
    float split = -1.0f;
    uint32_t point = GAME_PASS_PRESENT;   // (another: a screen effect, gfx.effect, of one pass)
    struct Pass {
        const std::vector<uint32_t>* words;
        std::vector<float> block;
        GameOutStep out;
    };
    std::vector<Pass> steps;
};
/// The list of these effects, kept for the rest of the run (the renderer reads the last one at its next present)
void list_effects(const std::vector<MadeEffect>& effects) {
    struct Listed {
        std::vector<MadeEffect> effects;
        std::vector<GamePass> rows;
        GamePassList list;
    };
    static uint64_t generation = 0;
    auto* const l = new Listed{effects, {}, {}};
    for (const MadeEffect& e : l->effects)
        for (size_t k = 0; k < e.steps.size(); k++) {
            GamePass g{};
            g.id = e.id, g.kind = GAME_PASS_OUTPUT_FX, g.point = GAME_PASS_PRESENT, g.enabled = e.on, g.owner = e.owner;
            g.step = uint32_t(k), g.steps = uint32_t(e.steps.size()), g.when = e.when, g.split = e.split;
            g.spirv = e.steps[k].words->data(), g.spirv_words = uint32_t(e.steps[k].words->size());
            g.block = reinterpret_cast<const uint8_t*>(e.steps[k].block.data()), g.block_len = uint32_t(e.steps[k].block.size() * 4);
            g.out = &e.steps[k].out;
            if (e.point != GAME_PASS_PRESENT) g.kind = GAME_PASS_SHADER, g.point = e.point, g.step = g.steps = 0, g.out = nullptr;
            l->rows.push_back(g);
        }
    l->list.generation = ++generation, l->list.count = uint32_t(l->rows.size()), l->list.passes = l->rows.data();
    passes = &l->list;
}
/// A pass that reads uv, and its second input alone (glslangValidator -V -g0, tools.lock's):
///     layout(set = 0, binding = 1) uniform sampler2D second;
///     layout(location = 0) in vec2 uv;
///     layout(location = 0) out vec4 colour;
///     void main() { colour = vec4(uv, textureLod(second, uv, 0.0).b, 1.0); }
const std::vector<uint32_t> kUvShader = {
    0x07230203, 0x00010000, 0x0008000b, 0x0000001d, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000c, 0x00030010,
    0x00000004, 0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000c, 0x0000001e, 0x00000000, 0x00040047, 0x00000011,
    0x00000021, 0x00000001, 0x00040047, 0x00000011, 0x00000022, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016,
    0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008,
    0x00000009, 0x00000003, 0x00040017, 0x0000000a, 0x00000006, 0x00000002, 0x00040020, 0x0000000b, 0x00000001, 0x0000000a, 0x0004003b, 0x0000000b,
    0x0000000c, 0x00000001, 0x00090019, 0x0000000e, 0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x0003001b,
    0x0000000f, 0x0000000e, 0x00040020, 0x00000010, 0x00000000, 0x0000000f, 0x0004003b, 0x00000010, 0x00000011, 0x00000000, 0x0004002b, 0x00000006,
    0x00000014, 0x00000000, 0x00040015, 0x00000016, 0x00000020, 0x00000000, 0x0004002b, 0x00000016, 0x00000017, 0x00000002, 0x0004002b, 0x00000006,
    0x00000019, 0x3f800000, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000a, 0x0000000d,
    0x0000000c, 0x0004003d, 0x0000000f, 0x00000012, 0x00000011, 0x0004003d, 0x0000000a, 0x00000013, 0x0000000c, 0x00070058, 0x00000007, 0x00000015,
    0x00000012, 0x00000013, 0x00000002, 0x00000014, 0x00050051, 0x00000006, 0x00000018, 0x00000015, 0x00000002, 0x00050051, 0x00000006, 0x0000001a,
    0x0000000d, 0x00000000, 0x00050051, 0x00000006, 0x0000001b, 0x0000000d, 0x00000001, 0x00070050, 0x00000007, 0x0000001c, 0x0000001a, 0x0000001b,
    0x00000018, 0x00000019, 0x0003003e, 0x00000009, 0x0000001c, 0x000100fd, 0x00010038,
};
/// A screen effect that turns the picture's colours round in its top left part (glslangValidator -V -g, tools.lock's, the source's text taken out):
///     layout(set = 0, binding = 0) uniform sampler2D scene;
///     layout(location = 0) in vec2 uv;
///     layout(location = 0) out vec4 colour;
///     layout(push_constant) uniform Params { vec3 gain; float part; } params;
///     void main() {
///         vec3 c = texture(scene, uv).rgb;
///         if (uv.x < params.part && uv.y < params.part) c = c.brg * params.gain;
///         colour = vec4(c, 0.25);
///     }
const std::vector<uint32_t> kToneShader = {
    0x07230203, 0x00010000, 0x0008000b, 0x00000040, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000002, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000005, 0x6e69616d, 0x00000000, 0x00000012, 0x00000039, 0x00030010,
    0x00000005, 0x00000007, 0x00040005, 0x00000005, 0x6e69616d, 0x00000000, 0x00030005, 0x0000000a, 0x00000063, 0x00040005, 0x0000000e, 0x6e656373,
    0x00000065, 0x00030005, 0x00000012, 0x00007675, 0x00040005, 0x0000001d, 0x61726150, 0x0000736d, 0x00050006, 0x0000001d, 0x00000000, 0x6e696167,
    0x00000000, 0x00050006, 0x0000001d, 0x00000001, 0x74726170, 0x00000000, 0x00040005, 0x0000001f, 0x61726170, 0x0000736d, 0x00040005, 0x00000039,
    0x6f6c6f63, 0x00007275, 0x00040047, 0x0000000e, 0x00000021, 0x00000000, 0x00040047, 0x0000000e, 0x00000022, 0x00000000, 0x00040047, 0x00000012,
    0x0000001e, 0x00000000, 0x00030047, 0x0000001d, 0x00000002, 0x00050048, 0x0000001d, 0x00000000, 0x00000023, 0x00000000, 0x00050048, 0x0000001d,
    0x00000001, 0x00000023, 0x0000000c, 0x00040047, 0x00000039, 0x0000001e, 0x00000000, 0x00020013, 0x00000003, 0x00030021, 0x00000004, 0x00000003,
    0x00030016, 0x00000007, 0x00000020, 0x00040017, 0x00000008, 0x00000007, 0x00000003, 0x00040020, 0x00000009, 0x00000007, 0x00000008, 0x00090019,
    0x0000000b, 0x00000007, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x0003001b, 0x0000000c, 0x0000000b, 0x00040020,
    0x0000000d, 0x00000000, 0x0000000c, 0x0004003b, 0x0000000d, 0x0000000e, 0x00000000, 0x00040017, 0x00000010, 0x00000007, 0x00000002, 0x00040020,
    0x00000011, 0x00000001, 0x00000010, 0x0004003b, 0x00000011, 0x00000012, 0x00000001, 0x00040017, 0x00000014, 0x00000007, 0x00000004, 0x00020014,
    0x00000017, 0x00040015, 0x00000018, 0x00000020, 0x00000000, 0x0004002b, 0x00000018, 0x00000019, 0x00000000, 0x00040020, 0x0000001a, 0x00000001,
    0x00000007, 0x0004001e, 0x0000001d, 0x00000008, 0x00000007, 0x00040020, 0x0000001e, 0x00000009, 0x0000001d, 0x0004003b, 0x0000001e, 0x0000001f,
    0x00000009, 0x00040015, 0x00000020, 0x00000020, 0x00000001, 0x0004002b, 0x00000020, 0x00000021, 0x00000001, 0x00040020, 0x00000022, 0x00000009,
    0x00000007, 0x0004002b, 0x00000018, 0x00000028, 0x00000001, 0x0004002b, 0x00000020, 0x00000033, 0x00000000, 0x00040020, 0x00000034, 0x00000009,
    0x00000008, 0x00040020, 0x00000038, 0x00000003, 0x00000014, 0x0004003b, 0x00000038, 0x00000039, 0x00000003, 0x0004002b, 0x00000007, 0x0000003b,
    0x3e800000, 0x00050036, 0x00000003, 0x00000005, 0x00000000, 0x00000004, 0x000200f8, 0x00000006, 0x0004003b, 0x00000009, 0x0000000a, 0x00000007,
    0x0004003d, 0x0000000c, 0x0000000f, 0x0000000e, 0x0004003d, 0x00000010, 0x00000013, 0x00000012, 0x00050057, 0x00000014, 0x00000015, 0x0000000f,
    0x00000013, 0x0008004f, 0x00000008, 0x00000016, 0x00000015, 0x00000015, 0x00000000, 0x00000001, 0x00000002, 0x0003003e, 0x0000000a, 0x00000016,
    0x00050041, 0x0000001a, 0x0000001b, 0x00000012, 0x00000019, 0x0004003d, 0x00000007, 0x0000001c, 0x0000001b, 0x00050041, 0x00000022, 0x00000023,
    0x0000001f, 0x00000021, 0x0004003d, 0x00000007, 0x00000024, 0x00000023, 0x000500b8, 0x00000017, 0x00000025, 0x0000001c, 0x00000024, 0x000300f7,
    0x00000027, 0x00000000, 0x000400fa, 0x00000025, 0x00000026, 0x00000027, 0x000200f8, 0x00000026, 0x00050041, 0x0000001a, 0x00000029, 0x00000012,
    0x00000028, 0x0004003d, 0x00000007, 0x0000002a, 0x00000029, 0x00050041, 0x00000022, 0x0000002b, 0x0000001f, 0x00000021, 0x0004003d, 0x00000007,
    0x0000002c, 0x0000002b, 0x000500b8, 0x00000017, 0x0000002d, 0x0000002a, 0x0000002c, 0x000200f9, 0x00000027, 0x000200f8, 0x00000027, 0x000700f5,
    0x00000017, 0x0000002e, 0x00000025, 0x00000006, 0x0000002d, 0x00000026, 0x000300f7, 0x00000030, 0x00000000, 0x000400fa, 0x0000002e, 0x0000002f,
    0x00000030, 0x000200f8, 0x0000002f, 0x0004003d, 0x00000008, 0x00000031, 0x0000000a, 0x0008004f, 0x00000008, 0x00000032, 0x00000031, 0x00000031,
    0x00000002, 0x00000000, 0x00000001, 0x00050041, 0x00000034, 0x00000035, 0x0000001f, 0x00000033, 0x0004003d, 0x00000008, 0x00000036, 0x00000035,
    0x00050085, 0x00000008, 0x00000037, 0x00000032, 0x00000036, 0x0003003e, 0x0000000a, 0x00000037, 0x000200f9, 0x00000030, 0x000200f8, 0x00000030,
    0x0004003d, 0x00000008, 0x0000003a, 0x0000000a, 0x00050051, 0x00000007, 0x0000003c, 0x0000003a, 0x00000000, 0x00050051, 0x00000007, 0x0000003d,
    0x0000003a, 0x00000001, 0x00050051, 0x00000007, 0x0000003e, 0x0000003a, 0x00000002, 0x00070050, 0x00000014, 0x0000003f, 0x0000003c, 0x0000003d,
    0x0000003e, 0x0000003b, 0x0003003e, 0x00000039, 0x0000003f, 0x000100fd, 0x00010038,
};
GameOutStep made_step(std::initializer_list<GameOutFill> fills) {
    GameOutStep o{};
    o.scale = 1.0f, o.ninputs = 1;
    for (const GameOutFill& f : fills) o.fills[o.nfills++] = f;
    return o;
}
/// (game/mods/colour-vision: { vec4 OutputSize; float hdr; float mode; })
MadeEffect colour_vision(uint64_t id, const std::vector<uint32_t>& correct, int mode) {
    MadeEffect e;
    e.id = id, e.owner = "system/colour-vision";
    e.steps = {{&correct, {0, 0, 0, 0, 0, float(mode)}, made_step({{GAME_FILL_OUTPUT_SIZE, 0}, {GAME_FILL_HDR, 16}})}};
    return e;
}
/// (game/mods/crt: the raster of so many lines, then the filter: { vec4 SourceSize; vec4 OutputSize; float style; })
MadeEffect crt(uint64_t id, const std::vector<uint32_t>& raster, const std::vector<uint32_t>& filter, int style, uint32_t lines) {
    MadeEffect e;
    e.id = id, e.owner = "system/crt";
    GameOutStep first = made_step({{GAME_FILL_OUTPUT_SIZE, 0}}), last = made_step({{GAME_FILL_SOURCE_SIZE, 0}, {GAME_FILL_OUTPUT_SIZE, 16}});
    first.size = GAME_OUT_SIZE_LINES, first.lines = lines, first.max_scale = 0.5f, first.format = GAME_OUT_RGBA8;
    last.inputs[0].nearest = style != 4, last.inputs[0].black_edge = 1;
    e.steps = {{&raster, {0, 0, 0, 0}, first}, {&filter, {0, 0, 0, 0, 0, 0, 0, 0, float(style)}, last}};
    return e;
}

/// What the mods draw in the 3D world, over the game's upscale: a wall 5 m away in the left half of the scene's depth, and shapes and
/// models 8 to 10 m away, in front of the camera at the origin. upscale: the game's commands that upscale the scene into `picture`. with:
/// the upscaler that must draw it, the game's own pass run twice a frame then, as the game does
void in_the_world(const MkwVkRenderer& r, const nvn_tex& shown, const Commands& upscale, const nvn_p_copy_tt& copy, const nvn_tex& picture, uint64_t& serial, const char* with = nullptr) {
    const uint32_t code[] = {0xff007321, 0x000080ff, 0x00000c00, 0x000fe200,      // ALD.128 R0, a[0x80]: the first attribute
                             0xff007322, 0x00007000, 0x00000cff, 0x000fe200,      // AST.128 a[0x70], R0: the position
                             0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
    MadeUp m(0);
    uint8_t stage[0x80 + sizeof code]{};
    const uint32_t header = 1 | 3 << 5 | 1 << 10, bytes = sizeof stage;
    memcpy(stage, &header, 4), memcpy(stage + 0x80, code, sizeof code);
    for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
    memset(m.control + 0x56, 0, sizeof m.control - 0x56);
    const uint64_t at = kPool + 0x3500000, corners = at + 0x2000, camera = at + 0x3000;
    memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, stage, sizeof stage);
    static nvn_prog prog{};
    prog.magic = 1, prog.nstage = 1, prog.serial = 4100;
    prog.sd[0] = {at + 0x1000, at};
    // (the camera's block as gpu/vk/scene_camera.h reads it: 0.1 m to 1 km, 90 degrees high)
    constexpr float kNearZ = 0.1f, kFarZ = 1000.0f;
    // (its jitter, much larger than a real one: the layer takes it out, so nothing the mods draw moves. FSR refuses one past half a pixel)
    const float jx = with ? 0 : 0.05f, jy = with ? 0 : 0.03f;
    const float p[16] = {0.5625f, 0, -jx, 0, 0, 1, -jy, 0, 0, 0, -(kFarZ + kNearZ) / (kFarZ - kNearZ), -2 * kFarZ * kNearZ / (kFarZ - kNearZ), 0, 0, -1, 0};
    float block[0x230 / 4]{};
    memcpy(block + 0x30 / 4, p, sizeof p), memcpy(block + 0x70 / 4, p, sizeof p);
    block[0x120 / 4] = 640, block[0x124 / 4] = 360;
    memcpy(guest + camera, block, sizeof block);
    const float wall = ((p[10] * -5 + p[11]) / 5 + 1) / 2;   // (5 m ahead: z is -5, w 5; the depth buffer has half of the ndc's and a half)
    const float quad[6][4] = {{-1, -1, wall, 1}, {0, -1, wall, 1}, {0, 1, wall, 1}, {-1, -1, wall, 1}, {0, 1, wall, 1}, {-1, 1, wall, 1}};
    memcpy(guest + corners, quad, sizeof quad);
    const nvn_tex colour = texture(kPool + (44u << 20), 640, 360, NVN_FORMAT_R11G11B10F, ++serial);
    const nvn_tex depth = texture(kPool + (48u << 20), 640, 360, NVN_FORMAT_DEPTH32F, ++serial);
    Commands c;
    nvn_p_set_rt rt{};
    rt.n = 1, rt.color[0] = &colour, rt.depth = &depth;
    c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_DS, nvn_p_clear_ds{1, 1, 0, 0});
    c.add(NOP_VIEWPORTS, nvn_p_viewports{0, 1, {{0, 0, 640, 360}}}), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 640, 360});
    c.add(NOP_DEPTH_RANGE, nvn_p_depth_range{0, 1});
    const auto state = [&c](int kind, const auto& st) {
        nvn_p_bind_state b{};
        b.kind = kind, memcpy(b.bytes, &st, sizeof st);
        c.add(NOP_BIND_STATE, b);
    };
    nvn_ds_st tests{};
    tests.dt = 1, tests.dw = 1, tests.df = NVN_DEPTH_FUNC_LESS;
    nvn_poly_st filled{};
    filled.mode = NVN_POLYGON_MODE_FILL;
    state(5, tests), state(4, filled), state(2, nvn_chmask_st{0});
    nvn_va_st attribute{};
    attribute.fmt = NVN_FORMAT_RGBA32F;
    nvn_p_bind_vattr va{0, 1, {}};
    memcpy(&va.st[0], &attribute, 4);
    nvn_p_bind_vbuf vb{};
    vb.n = 1, vb.r[0].address = corners, vb.r[0].size = sizeof quad;
    c.add(NOP_BIND_VATTR, va), c.add(NOP_BIND_VSTREAM, nvn_p_bind_vstream{0, 1, {{16, 0}}}), c.add(NOP_BIND_VBUF, vb);
    c.add(NOP_BIND_UBO, nvn_p_bind_buf{0, 0, camera, sizeof block});
    c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 1});
    c.add(NOP_DRAW, nvn_p_draw{NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 6, 0, 1});
    c.end();
    nvn_p_copy_tt all = copy;
    all.src = &picture, all.sr = {1, 1, 0, 1279, 719, 1}, all.dr = {0, 0, 0, 1280, 720, 1};   // (near enough texel for texel: a copy between formats is a scaled one)
    Commands over;
    over.add(NOP_COPY_T2T, all), over.end();
    const uint64_t up = uint64_t(uintptr_t(upscale.bytes.data()));
    std::vector<uint64_t> handles{uint64_t(uintptr_t(c.bytes.data())), up, uint64_t(uintptr_t(over.bytes.data()))};
    if (with) handles.insert(handles.begin() + 1, up);
    const auto frame = [&] {
        const int crop[4] = {0, 0, 1280, 720};
        r.nvn_submit_q(handles.data(), int(handles.size()), 1), r.nvn_present(&shown, crop);
        NEED(r.nvn_wait(r.nvn_fence(), 30'000'000'000ull));
    };
    struct Expect {
        uint32_t x, y, rgb;
        const char* what;
    };
    const uint32_t kScene = 0x00FF40;   // (0xBBGGRR)
    const auto like = [](uint32_t a, uint32_t b) {
        for (int k = 0; k < 24; k += 8)
            if (abs(int(a >> k & 255) - int(b >> k & 255)) > 3) return false;
        return true;
    };
    const auto check = [&](const char* name, std::initializer_list<Expect> expected, auto&& more) {
        bool ok = false;
        for (int go = 0; go < 100 && !ok; go++) {   // (its pipelines, made on other threads the first time)
            if (go) Sleep(10);
            frame(), ok = more();
            for (const Expect& e : expected) ok &= like(shown_at(e.x, e.y), e.rgb);
        }
        printf("%s%s\n", ok ? "" : "FAILED: ", name);
        if (ok) return;
        failures++;
        for (const Expect& e : expected)
            printf("  %s: %06x, not %06x%s\n", e.what, shown_at(e.x, e.y) & 0xFFFFFF, e.rgb, like(shown_at(e.x, e.y), e.rgb) ? " (right)" : "");
    };
    const auto by = [&] {
        LsRendererStatus now{};
        if (!with) return true;
        bool drew = false;   // (the status names the one chosen: a frame it cannot draw is the stand-in's)
        std::lock_guard g(said_mu);
        for (const std::string& l : said) drew |= l.find("AMD FSR 3.1 draws the game's upscale: 640x360 -> 1280x720") != std::string::npos;
        return drew && r.renderer_status(&now) == 1 && now.upscaler == LS_RUNNING_FSR;
    };

    static uint64_t generation = 0;
    static const uint8_t picture4[16] = {255, 0, 0, 255, 0, 0, 255, 255, 0, 255, 0, 255, 255, 255, 255, 255};   // (red, blue; green, white)
    const auto shape = [](uint32_t what, uint32_t occlude, std::array<float, 3> a, std::array<float, 4> rgba) {
        static uint64_t id = 0;
        GameWorldDraw d{};
        d.id = ++id, d.shape = what, d.occlude = occlude, d.fade = -1, d.width = 30, d.size = 4;
        memcpy(d.a, a.data(), sizeof d.a), memcpy(d.color, rgba.data(), sizeof d.color);
        return d;
    };
    static std::vector<GameWorldDraw> draws;
    draws = {shape(GAME_WORLD_BILLBOARD, 0, {0, -2, -10}, {1, 0, 1, 1}), shape(GAME_WORLD_BILLBOARD, 1, {0, -10, -10}, {1, 0, 1, 1}),
             shape(GAME_WORLD_BILLBOARD, 2, {0, 6, -10}, {1, 1, 1, 1}), shape(GAME_WORLD_LINE, 0, {8, 0, -10}, {1, 1, 0, 1}),
             shape(GAME_WORLD_BILLBOARD, 0, {9, 4, -10}, {1, 1, 1, 1})};
    draws[2].image = picture4, draws[2].image_w = draws[2].image_h = 2, draws[2].image_id = 77;
    draws[3].b[0] = 12, draws[3].b[2] = -10;
    draws[4].text = "HI", draws[4].size = 2;
    static GameWorldList shapes{};
    shapes.generation = ++generation, shapes.count = uint32_t(draws.size()), shapes.draws = draws.data();
    // (two squares that face the camera, the nearer one listed first: the farther must not go over it)
    const auto square = [](float x0, float y0, float x1, float y1) {
        return std::array<float, 32>{x0, y0, 0, 0, 0, 1, 0, 1, x1, y0, 0, 0, 0, 1, 1, 1, x1, y1, 0, 0, 0, 1, 1, 0, x0, y1, 0, 0, 0, 1, 0, 0};
    };
    static const std::array<float, 32> near_ = square(8, -8, 12, -4), far_ = square(6, -9, 14, -3);
    static const uint32_t order[6] = {0, 1, 2, 0, 2, 3};
    static const uint8_t half[8] = {255, 255, 255, 255, 0, 0, 0, 255};   // (the far one's texture: white, then black)
    static const GameModelTexture texels{2, 1, half};
    static const GameModelPart green{0, 6, {0, 1, 0, 1}, -1, GAME_MODEL_OPAQUE, 0.5f}, red{0, 6, {1, 0, 0, 1}, 0, GAME_MODEL_OPAQUE, 0.5f};
    static GameModelMesh meshes[2]{};
    const auto mesh = [](GameModelMesh& g, uint64_t id, const std::array<float, 32>& v, const GameModelPart& part) {
        g.id = id, g.vertex_count = 4, g.vertices = v.data(), g.index_count = 6, g.indices = order, g.part_count = 1, g.parts = &part;
    };
    mesh(meshes[0], 5, near_, green), mesh(meshes[1], 6, far_, red);
    meshes[1].texture_count = 1, meshes[1].textures = &texels;
    static GameWorldModel placed[2]{};
    for (int i = 0; i < 2; i++) {
        GameWorldModel& d = placed[i];
        d.id = uint64_t(i) + 1, d.mesh = &meshes[i], d.fade = -1;
        d.transform[0] = d.transform[5] = d.transform[10] = 1, d.transform[11] = i ? -9.0f : -8.0f;
        for (float& f : d.color) f = 1;
    }
    static GameWorldModelList models{};
    models.generation = generation, models.count = 2, models.models = placed;
    world_models = &models, world_shapes = &shapes;
    const auto letters = [&] {   // (between the letters of a text and around them the scene is as it was)
        int lit = 0, dark = 0;
        for (uint32_t y = 144; y < 216; y++)
            for (uint32_t x = 900; x < 1030; x++) (((shown_at(x, y) & 0xFF) > 0xC0) ? lit : dark)++;
        return lit > 300 && dark > 3000 && by();
    };
    // (a face towards the camera is lit by 0.45 + 0.55 * 0.3743)
    printf("%s:\n", with ? with : "the game's own upscale");
    check("what the mods draw in the world: shapes, an image, a text and models", {
        {600, 360, kScene, "behind the wall"}, {680, 360, 0xFF00FF, "beside the wall"}, {600, 650, 0x55AA80, "behind the wall, faded"},
        {680, 650, 0xFF00FF, "beside the wall, not faded"}, {580, 12, 0x0000FF, "an image's first texel"}, {700, 12, 0xFF0000, "its second"},
        {580, 132, 0x00FF00, "its second row"}, {1000, 360, 0x00FFFF, "a line"}, {1000, 380, kScene, "under the line"},
        {1100, 630, 0x00A700, "the nearer model"}, {960, 630, 0x0000A7, "the farther one beside it"}, {1120, 510, 0x000000, "its texture's other half"},
        {320, 360, kScene, "the scene"}}, letters);
    {   // (once at the very start, with no scene noted yet: not where the game's pass comes again in a frame whose picture has it already)
        int without = 0;
        std::lock_guard g(said_mu);
        for (const std::string& l : said) without += l.find("mods' world layer: not drawn this frame") != std::string::npos;
        if (without > 1) printf("FAILED: the world layer was said not to be drawn %d times\n", without), failures++;
    }
    // (none left: the picture is the game's again)
    static const GameWorldList no_shapes{100, 0, nullptr};
    static const GameWorldModelList no_models{100, 0, nullptr};
    world_models = &no_models, world_shapes = &no_shapes;
    check("the world with nothing of the mods' in it", {{680, 360, kScene, "a shape"}, {1000, 360, kScene, "a line"}, {1100, 630, kScene, "a model"}}, by);
}

/// A 3D scene for the temporal upscalers: a wall 5 m away in the left half, drawn with the game's camera into a colour and a depth of
/// 640x360. Called once
void a_scene(Commands& c, uint64_t& serial) {
    const uint32_t code[] = {0xff007321, 0x000080ff, 0x00000c00, 0x000fe200,      // ALD.128 R0, a[0x80]: the first attribute
                             0xff007322, 0x00007000, 0x00000cff, 0x000fe200,      // AST.128 a[0x70], R0: the position
                             0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
    MadeUp m(0);
    uint8_t stage[0x80 + sizeof code]{};
    const uint32_t header = 1 | 3 << 5 | 1 << 10, bytes = sizeof stage;
    memcpy(stage, &header, 4), memcpy(stage + 0x80, code, sizeof code);
    for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
    memset(m.control + 0x56, 0, sizeof m.control - 0x56);
    const uint64_t at = kPool + 0x3500000, corners = at + 0x2000, camera = at + 0x3000;
    memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, stage, sizeof stage);
    static nvn_prog prog{};
    prog.magic = 1, prog.nstage = 1, prog.serial = 4200;
    prog.sd[0] = {at + 0x1000, at};
    // (the camera's block as gpu/vk/scene_camera.h reads it: 0.1 m to 1 km, 90 degrees high)
    constexpr float kNearZ = 0.1f, kFarZ = 1000.0f;
    const float p[16] = {0.5625f, 0, 0, 0, 0, 1, 0, 0, 0, 0, -(kFarZ + kNearZ) / (kFarZ - kNearZ), -2 * kFarZ * kNearZ / (kFarZ - kNearZ), 0, 0, -1, 0};
    float block[0x230 / 4]{};
    memcpy(block + 0x30 / 4, p, sizeof p), memcpy(block + 0x70 / 4, p, sizeof p);
    block[0x120 / 4] = 640, block[0x124 / 4] = 360;
    memcpy(guest + camera, block, sizeof block);
    const float wall = ((p[10] * -5 + p[11]) / 5 + 1) / 2;   // (5 m ahead: z is -5, w 5; the depth buffer has half of the ndc's and a half)
    const float quad[6][4] = {{-1, -1, wall, 1}, {0, -1, wall, 1}, {0, 1, wall, 1}, {-1, -1, wall, 1}, {0, 1, wall, 1}, {-1, 1, wall, 1}};
    memcpy(guest + corners, quad, sizeof quad);
    static const nvn_tex colour = texture(kPool + (44u << 20), 640, 360, NVN_FORMAT_R11G11B10F, ++serial);
    static const nvn_tex depth = texture(kPool + (48u << 20), 640, 360, NVN_FORMAT_DEPTH32F, ++serial);
    nvn_p_set_rt rt{};
    rt.n = 1, rt.color[0] = &colour, rt.depth = &depth;
    c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_DS, nvn_p_clear_ds{1, 1, 0, 0});
    c.add(NOP_VIEWPORTS, nvn_p_viewports{0, 1, {{0, 0, 640, 360}}}), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 640, 360});
    c.add(NOP_DEPTH_RANGE, nvn_p_depth_range{0, 1});
    const auto state = [&c](int kind, const auto& st) {
        nvn_p_bind_state b{};
        b.kind = kind, memcpy(b.bytes, &st, sizeof st);
        c.add(NOP_BIND_STATE, b);
    };
    nvn_ds_st tests{};
    tests.dt = 1, tests.dw = 1, tests.df = NVN_DEPTH_FUNC_LESS;
    nvn_poly_st filled{};
    filled.mode = NVN_POLYGON_MODE_FILL;
    state(5, tests), state(4, filled), state(2, nvn_chmask_st{0});
    nvn_va_st attribute{};
    attribute.fmt = NVN_FORMAT_RGBA32F;
    nvn_p_bind_vattr va{0, 1, {}};
    memcpy(&va.st[0], &attribute, 4);
    nvn_p_bind_vbuf vb{};
    vb.n = 1, vb.r[0].address = corners, vb.r[0].size = sizeof quad;
    c.add(NOP_BIND_VATTR, va), c.add(NOP_BIND_VSTREAM, nvn_p_bind_vstream{0, 1, {{16, 0}}}), c.add(NOP_BIND_VBUF, vb);
    c.add(NOP_BIND_UBO, nvn_p_bind_buf{0, 0, camera, sizeof block});
    c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 1});
    c.add(NOP_DRAW, nvn_p_draw{NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 6, 0, 1});
    c.end();
}

/// The mods' screen effects (gfx.effect) over the picture of the game's upscale, one colour all over. upscale: its commands, copy: its
/// picture's into `shown`, in: the picture it reads, which the game's pass before it stores. with: the upscaler that must draw it, the
/// game's own pass run twice a frame then, as the game does
void screen_effects(const MkwVkRenderer& r, const nvn_tex& shown, const nvn_tex& in, uint64_t upscale, const nvn_p_copy_tt& copy, uint64_t& serial, const char* with) {
    // (that pass: RGB9E5's bits of 0.5, 1, 0, which is the square root of the scene's 0.25, 1, 0, as 32-bit integers)
    const uint32_t code[] = {0x00027919, 0, 0x00002100, 0x000fe200,               // S2R R2, SR_TID.X
                             0x00037919, 0, 0x00002200, 0x000fe200,               // S2R R3, SR_TID.Y
                             0x00057919, 0, 0x00002500, 0x000fe200,               // S2R R5, SR_CTAID.X
                             0x00067919, 0, 0x00002600, 0x000fe200,               // S2R R6, SR_CTAID.Y
                             0x05027824, 16, 0x078e0202, 0x000fe200,              // IMAD R2, R5, 16, R2
                             0x06037824, 16, 0x078e0203, 0x000fe200,              // IMAD R3, R6, 16, R3
                             0x00047802, 0x80020080, 0x00000f00, 0x000fe200,      // MOV R4, bits
                             0x02007b9b, 0x60804804, 0x00100f00, 0x000fe200,      // SUST.P.2D.RGBA image 0, [R2], R4
                             0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
    MadeUp m(15);   // (16 x 16 threads)
    const uint32_t bytes = sizeof code, side = 16;
    for (const int o : {0x38, 0x40, 0x44}) memcpy(m.control + o, &bytes, 4);
    memcpy(m.control + 0x5c, &side, 4);
    const uint64_t code_at = kPool + 0x3580000;
    memcpy(guest + code_at, m.control, sizeof m.control), memcpy(guest + code_at + 0x1000, code, sizeof code);
    static nvn_prog storing{};
    storing.magic = 1, storing.nstage = 1, storing.serial = 4300, storing.sd[0] = {code_at + 0x1000, code_at};
    nvn_view ints{};
    ints.set_format = 1, ints.format = NVN_FORMAT_R32UI;
    r.nvn_register_texture(402, &in, &ints);
    Commands stores;
    nvn_p_bind_handles to{};
    to.stage = 5, to.n = 1, to.h[0] = 402;
    stores.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&storing, 32}), stores.add(NOP_BIND_IMG, to);
    stores.add(NOP_DISPATCH, nvn_p_dispatch{40, 23, 1, 0}), stores.end();
    nvn_p_copy_tt all = copy;
    all.sr = {1, 1, 0, 1279, 719, 1}, all.dr = {0, 0, 0, 1280, 720, 1};   // (near enough texel for texel: a copy between formats is a scaled one)
    Commands over;
    over.add(NOP_COPY_T2T, all), over.end();
    std::vector<uint64_t> handles{upscale, uint64_t(uintptr_t(over.bytes.data()))};
    Commands scene;
    if (with) a_scene(scene, serial), handles.insert(handles.begin(), {uint64_t(uintptr_t(scene.bytes.data())), upscale});
    const auto state = [](uint64_t id) {
        std::lock_guard g(told_mu);
        return told[id];
    };
    const auto frames = [&](int n, bool stored = false) {   // (stored: the input anew in each)
        const int crop[4] = {0, 0, 1280, 720};
        const uint64_t first = uint64_t(uintptr_t(stores.bytes.data()));
        for (; n > 0; n--) {
            if (stored) r.nvn_submit_q(&first, 1, 1);
            r.nvn_submit_q(handles.data(), int(handles.size()), 1), r.nvn_present(&shown, crop);
            NEED(r.nvn_wait(r.nvn_fence(), 30'000'000'000ull));
        }
    };
    // (0xBBGGRR: top left, where both effects draw; where one does; where none does, across and down)
    const auto is = [&](const char* what, uint32_t both, uint32_t one, bool right = true) {
        const uint32_t kScene = 0x00FF40, want[4] = {both, one, kScene, kScene}, x[4] = {100, 500, 1000, 100}, y[4] = {60, 200, 60, 600};
        for (int i = 0; i < 4; i++)
            for (int k = 0; k < 24; k += 8) right &= abs(int(shown_at(x[i], y[i]) >> k & 255) - int(want[i] >> k & 255)) <= (with ? 6 : 2);   // (FSR's own history and rounding)
        printf("%sscreen effects, %s, %s: %06x %06x %06x %06x\n", right ? "" : "FAILED: ", with ? with : "the game's own upscale", what, shown_at(100, 60) & 0xFFFFFF,
               shown_at(500, 200) & 0xFFFFFF, shown_at(1000, 60) & 0xFFFFFF, shown_at(100, 600) & 0xFFFFFF);
        if (!right) failures++;
    };
    if (with) {   // (without this frame's scene it is the stand-in that draws, which draws the picture again at each pass)
        frames(4);
        bool drew = false;
        std::lock_guard g(said_mu);
        for (const std::string& l : said) drew |= l.find(std::string(with) + " draws the game's upscale: 640x360 -> 1280x720") != std::string::npos;
        if (!drew) printf("FAILED: screen effects: %s does not draw the upscale they go on\n", with), failures++;
    }
    static uint64_t id = 100;
    // (a system mod's: a software device is past the GPU time another mod's effect may take)
    const auto tone = [](uint32_t point, std::vector<float> block) {
        MadeEffect e;
        e.id = ++id, e.owner = "system/tone", e.point = point;
        e.steps = {{&kToneShader, std::move(block), {}}};
        return e;
    };
    // (beforeHud's listed first and drawn last: 0.25 1 0 is turned to 0 0.25 1, then in its part to 1 0 0.25, its red halved)
    MadeEffect last = tone(GAME_PASS_OUTPUT, {0.5f, 1, 1, 0.25f}), first = tone(GAME_PASS_AFTER_UPSCALE, {1, 1, 1, 0.5f});
    const MadeEffect drawn = tone(GAME_PASS_AFTER_DRAW, {1, 1, 1, 1});
    list_effects({last, first, drawn}), frames(4);
    is("two and one after a program's draws, which is refused", 0x400080, 0xFF4000, state(last.id).state == GAME_PASS_RUNNING &&
           state(first.id).state == GAME_PASS_RUNNING && state(drawn.id).state == GAME_PASS_STOPPED && !state(drawn.id).why.empty());
    first.steps[0].block = {1, 0, 1, 0.5f}, last.on = false;
    list_effects({last, first}), frames(5);
    is("one with another param, the other off", 0xFF0000, 0xFF0000, state(last.id).state == GAME_PASS_WAITING);
    list_effects({}), frames(2);
    is("none", 0x00FF40, 0x00FF40);
    // before the upscale: in its input, so the upscaler reads it there. The input as the game stores it, each frame anew
    const auto upscaled = [&](const std::vector<MadeEffect>& effects, const char* what, uint32_t top, uint32_t below, const MadeEffect& of) {
        list_effects(effects);
        for (int go = 0; go < 60; go++) {   // (the first time the storing pass's pipeline is made on another thread)
            frames(with ? 12 : 2, true);   // (FSR's history turns to another picture over some frames)
            if (abs(int(shown_at(100, 60) & 255) - int(top & 255)) < 4 && state(of.id).state == GAME_PASS_RUNNING) break;
            Sleep(10);
        }
        is(what, top, below, state(of.id).state == GAME_PASS_RUNNING);
    };
    const MadeEffect before = tone(GAME_PASS_BEFORE_UPSCALE, {1, 1, 1, 0.5f}), again = tone(GAME_PASS_BEFORE_UPSCALE, {1, 1, 0.5f, 0.25f});
    upscaled({before}, "one before the upscale", 0xFF4000, 0xFF4000, before);
    upscaled({before, again}, "two before it", 0x2000FF, 0xFF4000, again);
    frames(5);
    is("the input not stored again: they are not drawn over themselves", 0x2000FF, 0xFF4000, state(before.id).state == GAME_PASS_RUNNING);
    first.steps[0].block = {1, 1, 1, 0.25f};
    upscaled({first, before}, "one on each side of it", 0x4000FF, 0xFF4000, before);
    CHECK(state(first.id).state == GAME_PASS_RUNNING);
    list_effects({}), frames(with ? 12 : 2, true);
    is("none before it", 0x00FF40, 0x00FF40);
}

int main(int argc, char** argv) {
    SetUnhandledExceptionFilter(crashed);
    if (argc == 2 && !strcmp(argv[1], "--settings")) stop(settings());
    if (argc < 2) return out("the folder with the renderer?"), 2;
    own_swapchain = argc > 2 && !strcmp(argv[2], "--own-swapchain");
    guest = static_cast<uint8_t*>(VirtualAlloc(nullptr, kWindow, MEM_RESERVE, PAGE_READWRITE));
    NEED(guest && VirtualAlloc(guest + kPool, kPoolsEnd - kPool, MEM_COMMIT, PAGE_READWRITE));
    memset(guest + kCopies, 0xAB, kCopiesSize);

    // what the launcher's play() sets, then the console's limits: shader model 6.4, no GPU upload heap, copies of the pools,
    // no format casting
    for (const auto& [name, value] : lx::modules::renderer_memory_env(lx::modules::Renderer::d3d12))
        set_env(name.c_str(), value.c_str());
    for (const auto& [name, value] : {std::pair{"RX_D3D12", "1"}, {"RX_D3D12_FAKE_SHADER_MODEL", "4"}, {"RX_D3D12_FRAMEGEN_STILL", "1"}, {"RX_D3D12_NO_GPU_UPLOAD", "1"},
                                      {"RX_D3D12_COPY_POOLS", "1"}, {"RX_D3D12_FAKE_WAVES", "32"}, {"RX_D3D12_NO_CASTING", "1"}, {"RX_D3D12_GPU_COPIES", "1"}})
        set_env(name, value);
    set_env("RX_D3D12_HARD_LIMIT_MB", std::to_string(kLimitMb).c_str());
    if (own_swapchain) set_env("RX_D3D12_SHARE_TRIAL", "0");   // (Wine: vkd3d-proton crashes in it)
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
    lx::dcomp::set_display_hdr(tv_asked);
    lx::dcomp::set_recorder(recorded);

    const std::string kept = std::string(argv[1]) + "\\cache", list = std::string(argv[1]) + "\\longshot_shaders.bin";
    CreateDirectoryA(kept.c_str(), nullptr);
    set_env("RX_D3D12_CACHE_DIR", kept.c_str());
    set_env("RX_D3D12_OCC_QUERIES", "1"), set_env("RX_D3D12_DRAWN_WRITE_BACK", "1");   // (both off unless set)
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
    // a clear of the bound target reaches what the scissor leaves of it: the pixel at the middle, and the last corner's
    for (const auto& [scissor, mask, middle, corner, what] :
         {std::tuple{nvn_p_scissor{600, 300, 100, 100}, 15, 0xFF00FF00u, 0xFF0000FFu, "cut by the scissor"},
          {nvn_p_scissor{600, 300, 2000, 2000}, 15, 0xFF00FF00u, 0xFF00FF00u, "a scissor past the edge"},
          {nvn_p_scissor{1280, 0, 8, 8}, 15, 0xFF0000FFu, 0xFF0000FFu, "a scissor outside"},
          {nvn_p_scissor{0, 0, 0, 0}, 15, 0xFF00FF00u, 0xFF00FF00u, "no scissor"},
          {nvn_p_scissor{600, 300, 100, 100}, 2, 0xFF00FFFFu, 0xFF0000FFu, "of green, cut by the scissor"},
          {nvn_p_scissor{0, 0, 0, 0}, 1 | 8, 0xFF000000u, 0xFF000000u, "of red and alpha"},
          {nvn_p_scissor{0, 0, 0, 0}, 4, 0xFF0000FFu, 0xFF0000FFu, "of blue"},
          {nvn_p_scissor{0, 0, 0, 0}, 0, 0xFF0000FFu, 0xFF0000FFu, "of no channel"}}) {
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        Commands c;
        nvn_p_set_rt rt{};
        rt.n = 1, rt.color[0] = &shown;
        c.add(NOP_SET_RT, rt), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 0, 0});
        c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {1, 0, 0, 1}});
        c.add(NOP_SCISSOR, scissor), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, mask, {0, 1, 0, 1}});
        c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 0, 0});
        c.end();
        const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
        s.r->nvn_submit_q(&handle, 1, 1);
        const int crop[4] = {0, 0, 1280, 720};
        s.r->nvn_present(&shown, crop);
        NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
        const bool ok = last_pixel[0] == middle && last_pixel[1] == corner;
        printf("%sa clear, %s: %08x and %08x%s", ok ? "" : "FAILED: ", what, last_pixel[0], last_pixel[1], ok ? "\n" : "");
        if (!ok) printf(", not %08x and %08x\n", middle, corner), failures++;
    }
    // a small texture with levels that the GPU drew: its texels are in the game's memory some frames later, laid out as the game has them
    // (the source's own bytes, all but what lies between its texels); what the CPU wrote there since stays
    for (const auto& [format, cpu, what] : {std::tuple{NVN_FORMAT_RG8, 0, "RG8"}, {NVN_FORMAT_RGBA16F, 0, "RGBA16F"}, {NVN_FORMAT_RG8, 1, "written by the CPU since"}}) {
        constexpr int kLevels = 4, kSide = 100;
        const auto chain = [&](uint64_t at) {
            nvn_tex t = texture(at, kSide, kSide, format, ++serial);
            t.d.levels = kLevels;
            nvn_tex_layout(&t.d, &t.L);
            return t;
        };
        const uint64_t slot = uint64_t(format == NVN_FORMAT_RG8 ? cpu : 2) << 20;
        const nvn_tex from = chain(kPool + (36u << 20) + slot), tile = chain(kPool + (40u << 20) + slot);
        for (uint64_t k = 0; k < from.L.size; k++) guest[from.gpu + k] = uint8_t(1 + (k * 2654435761u >> 13) % 200);   // (no zero)
        memset(guest + tile.gpu, 0, tile.L.size);
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        Commands c;
        uint64_t texels = 0;
        for (int level = 0; level < kLevels; level++) {
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &tile, rt.has_cview[0] = 1, rt.cview[0].set_levels = 1, rt.cview[0].base_level = uint8_t(level), rt.cview[0].nlevels = 1;
            c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {1, 1, 1, 1}});
            nvn_p_copy_tt x{};
            x.src = &from, x.dst = &tile, x.has_sv = x.has_dv = 1, x.sv = x.dv = rt.cview[0];
            x.sr = x.dr = {0, 0, 0, kSide >> level, kSide >> level, 1};
            c.add(NOP_COPY_T2T, x);
            texels += uint64_t(kSide >> level) * (kSide >> level) * (format == NVN_FORMAT_RG8 ? 2 : 8);
        }
        c.end();
        const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
        s.r->nvn_submit_q(&handle, 1, 1);
        for (int frame = 0; frame < 8; frame++) {
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            if (cpu && !frame) guest[tile.gpu + 5000] = 7;
        }
        uint64_t same = 0, zero = 0, other = 0;
        for (uint64_t k = 0; k < tile.L.size; k++) {
            const uint8_t is = guest[tile.gpu + k];
            (is == guest[from.gpu + k] ? same : is ? other : zero)++;
        }
        const bool ok = cpu ? guest[tile.gpu + 5000] == 7 && zero >= tile.L.size - 1 : same == texels && !other;
        printf("%sa drawn texture in the game's memory, %s: %llu bytes of %llu, %llu of others\n", ok ? "" : "FAILED: ", what, (unsigned long long)same,
               (unsigned long long)texels, (unsigned long long)other);
        if (!ok) failures++;
    }
    {   // the game moves another tile into the memory of one the GPU drew: the texture is that from then on. Its clear before it draws the
        // next tile there is not taken
        const auto chain = [&](uint64_t at) {
            nvn_tex t = texture(at, 100, 100, NVN_FORMAT_RGBA8, ++serial);
            t.d.levels = 4;
            nvn_tex_layout(&t.d, &t.L);
            return t;
        };
        const nvn_tex from = chain(kPool + (36u << 20)), tile = chain(kPool + (43u << 20));
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        const auto fill = [&](const nvn_tex& t, uint32_t texel) {
            for (uint64_t k = 0; k < t.L.size; k += 4) memcpy(guest + t.gpu + k, &texel, 4);
        };
        const auto frame = [&](bool draw) {   // (the tile drawn, from `from`; else shown in the middle of a blue picture)
            Commands c;
            for (int level = 0; draw && level < 4; level++) {
                nvn_p_set_rt rt{};
                rt.n = 1, rt.color[0] = &tile, rt.has_cview[0] = 1, rt.cview[0].set_levels = 1, rt.cview[0].base_level = uint8_t(level), rt.cview[0].nlevels = 1;
                c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {1, 1, 1, 1}});
                nvn_p_copy_tt x{};
                x.src = &from, x.dst = &tile, x.has_sv = x.has_dv = 1, x.sv = x.dv = rt.cview[0];
                x.sr = x.dr = {0, 0, 0, 100 >> level, 100 >> level, 1};
                c.add(NOP_COPY_T2T, x);
            }
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &shown;
            c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {0, 0, 1, 1}});
            nvn_p_copy_tt x{};
            x.src = &tile, x.dst = &shown, x.sr = {0, 0, 0, 100, 100, 1}, x.dr = {590, 310, 0, 100, 100, 1};
            c.add(NOP_COPY_T2T, x);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            return last_pixel[0];
        };
        fill(from, 0xFF0000FF), fill(tile, 0);
        uint32_t drawn = frame(true);
        for (int k = 0; k < 7; k++) drawn = frame(false);
        uint32_t there;
        memcpy(&there, guest + tile.gpu, 4);
        fill(tile, 0xFF00FF00), wrote(tile.gpu, tile.L.size);
        const uint32_t moved = frame(false), again = frame(false);
        fill(tile, 0), wrote(tile.gpu, tile.L.size);
        const uint32_t cleared = frame(false);
        const bool ok = drawn == 0xFF0000FF && there == 0xFF0000FF && moved == 0xFF00FF00 && again == moved && cleared == moved;
        printf("%sa tile moved over a drawn one: %08x drawn, %08x in memory, then %08x, %08x, and %08x as its memory is cleared\n", ok ? "" : "FAILED: ",
               drawn, there, moved, again, cleared);
        if (!ok) failures++;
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
    // the game's occlusion queries: boxes drawn into the depth alone, behind a wall over the left half and beside it, and how many
    // pixels of each passed, in the game's memory once its fence is (RX_D3D12_OCC_QUERIES=1). What is not certain reads 4096, in view
    {
        const uint32_t code[] = {0xff007321, 0x000080ff, 0x00000c00, 0x000fe200,      // ALD.128 R0, a[0x80]: the first attribute
                                 0xff007322, 0x00007000, 0x00000cff, 0x000fe200,      // AST.128 a[0x70], R0: the position
                                 0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
        MadeUp m(0);
        uint8_t stage[0x80 + sizeof code]{};
        const uint32_t header = 1 | 3 << 5 | 1 << 10, bytes = sizeof stage;   // (a vertex program's)
        memcpy(stage, &header, 4), memcpy(stage + 0x80, code, sizeof code);
        for (const int at : {0x38, 0x40, 0x44}) memcpy(m.control + at, &bytes, 4);
        memset(m.control + 0x56, 0, sizeof m.control - 0x56);
        const uint64_t at = kPool + 0x3a80000, corners = at + 0x2000, slots = at + 0x3000;
        memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, stage, sizeof stage);
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 1, prog.serial = 4000;
        prog.sd[0] = {at + 0x1000, at};
        struct Box {
            float x0, y0, x1, y1, z;
        };
        constexpr Box boxes[] = {{-1, -1, 0, 1, 0.3f}, {-0.75f, -0.5f, -0.25f, 0.5f, 0.7f}, {0.25f, -0.5f, 0.75f, 0.5f, 0.7f}};
        enum { kWall, kHidden, kSeen };
        float corner[std::size(boxes) * 6][4];
        for (size_t b = 0; b < std::size(boxes); b++)
            for (int k = 0; k < 6; k++) {
                const Box& x = boxes[b];
                const bool right = k == 1 || k == 2 || k == 4, top = k == 2 || k == 4 || k == 5;
                const float v[4] = {right ? x.x1 : x.x0, top ? x.y1 : x.y0, x.z, 1};
                memcpy(corner[b * 6 + size_t(k)], v, sizeof v);
            }
        memcpy(guest + corners, corner, sizeof corner);
        const nvn_tex depth = texture(kPool + (8u << 20), 64, 64, NVN_FORMAT_DEPTH32F, ++serial);
        const nvn_tex colour = texture(kPool + (12u << 20), 64, 64, NVN_FORMAT_RGBA8, ++serial);
        struct Run {
            std::vector<int> drawn;
            bool writes_colour, program;
            uint64_t want;
            const char* what;
        };
        const Run runs[] = {{{kHidden}, false, true, 0, "a hidden box"}, {{kSeen}, false, true, 16 * 32, "a box in view"},
                            {{kHidden, kSeen}, false, true, 16 * 32, "both as one"}, {{}, false, true, 4096, "no draw"},
                            {{kHidden}, true, true, 4096, "a draw that writes colour"}, {{kHidden}, false, false, 4096, "a draw left out"}};
        Commands c;
        nvn_p_set_rt rt{};
        rt.n = 1, rt.color[0] = &colour, rt.depth = &depth;
        c.add(NOP_SET_RT, rt);
        c.add(NOP_CLEAR_DS, nvn_p_clear_ds{1, 1, 0, 0});
        nvn_p_viewports v{0, 1, {{0, 0, 64, 64}}};
        c.add(NOP_VIEWPORTS, v), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 64, 64}), c.add(NOP_DEPTH_RANGE, nvn_p_depth_range{0, 1});
        const auto state = [&c](int kind, const auto& st) {
            nvn_p_bind_state b{};
            b.kind = kind, memcpy(b.bytes, &st, sizeof st);
            c.add(NOP_BIND_STATE, b);
        };
        const auto depths = [&](bool write) {
            nvn_ds_st st{};
            st.dt = 1, st.dw = write, st.df = NVN_DEPTH_FUNC_LESS;
            state(5, st);
        };
        nvn_poly_st filled{};
        filled.mode = NVN_POLYGON_MODE_FILL;
        state(4, filled);   // (0 is points, drawn as lines)
        nvn_va_st attribute{};
        attribute.fmt = NVN_FORMAT_RGBA32F;
        nvn_p_bind_vattr va{0, 1, {}};
        memcpy(&va.st[0], &attribute, 4);
        nvn_p_bind_vbuf vb{};
        vb.n = 1, vb.r[0].address = corners, vb.r[0].size = sizeof corner;
        c.add(NOP_BIND_VATTR, va), c.add(NOP_BIND_VSTREAM, nvn_p_bind_vstream{0, 1, {{16, 0}}}), c.add(NOP_BIND_VBUF, vb);
        const auto draw = [&c](int box) { c.add(NOP_DRAW, nvn_p_draw{NVN_DRAW_PRIMITIVE_TRIANGLES, box * 6, 6, 0, 1}); };
        state(2, nvn_chmask_st{0}), depths(true);
        c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 1});
        draw(kWall), depths(false);
        for (size_t i = 0; i < std::size(runs); i++) {
            c.add(NOP_RESET_COUNTER, nvn_p_counter{NVN_COUNTER_TYPE_SAMPLES_PASSED, 0});
            state(2, nvn_chmask_st{runs[i].writes_colour ? 15u : 0u});
            c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{runs[i].program ? &prog : nullptr, 1});
            for (const int box : runs[i].drawn) draw(box);
            c.add(NOP_REPORT_COUNTER, nvn_p_counter{NVN_COUNTER_TYPE_SAMPLES_PASSED, slots + i * 16});
        }
        c.end();
        const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
        uint64_t got[std::size(runs)][2]{};
        const auto right = [&] {
            for (size_t i = 0; i < std::size(runs); i++)
                if (got[i][0] != runs[i].want || !got[i][1]) return false;
            return true;
        };
        for (int go = 0; go < 100 && !right(); go++) {   // (the first time its pipelines are made on another thread)
            if (go) Sleep(20);
            s.r->nvn_submit_q(&handle, 1, 1);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            memcpy(got, guest + slots, sizeof got);
        }
        for (size_t i = 0; i < std::size(runs); i++) {
            const bool ok = got[i][0] == runs[i].want && got[i][1];
            printf("%san occlusion query, %s: %llu%s", ok ? "" : "FAILED: ", runs[i].what, (unsigned long long)got[i][0], ok ? "\n" : "");
            if (!ok) printf(", not %llu\n", (unsigned long long)runs[i].want), failures++;
        }
    }
    // the game copies a texture's texels into a buffer and reads them: a buffer's rows go into a texture and come back, from a region,
    // at a stride, from layers and slices, of a format held wider and of blocks; then what a clear drew, a colour and a depth
    {
        struct Trip {
            int format, target;
            uint32_t w, h, layers;   // (the texture's; a 3D one's slices)
            NVNcopyRegion r;
            int64_t stride;
            uint32_t row, rows;      // (the region's bytes a row, and its rows of texels or blocks, all its images')
            const char* what;
        };
        const Trip trips[] = {
            {NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, 100, 60, 1, {0, 0, 0, 100, 60, 1}, 0, 400, 60, "a whole texture"},
            {NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_2D, 100, 60, 1, {12, 7, 0, 33, 21, 1}, 160, 132, 21, "a region, at a stride"},
            {NVN_FORMAT_RGBA16F, NVN_TEXTURE_TARGET_2D_ARRAY, 40, 24, 4, {0, 0, 1, 40, 23, 2}, 0, 320, 46, "two layers of an array"},
            {NVN_FORMAT_RGBA8, NVN_TEXTURE_TARGET_3D, 32, 32, 8, {4, 4, 3, 17, 9, 3}, 0, 68, 27, "three slices of a 3D texture"},
            {NVN_FORMAT_RGB8, NVN_TEXTURE_TARGET_2D, 50, 20, 1, {3, 2, 0, 41, 11, 1}, 0, 123, 11, "RGB8, held with an alpha"},
            {NVN_FORMAT_RGBA_DXT1, NVN_TEXTURE_TARGET_2D, 64, 64, 1, {8, 16, 0, 32, 20, 1}, 0, 64, 5, "compressed blocks"}};
        const uint64_t in = kPool + 0x3b00000, back = kPool + 0x3b80000;
        constexpr uint32_t kSpan = 0x10000;   // (a trip's buffers)
        const auto put = [](size_t i, uint64_t k) { return uint8_t(k * 37 + k / 251 + i * 11); };
        std::vector<nvn_tex> made;
        made.reserve(std::size(trips));
        Commands c;
        for (size_t i = 0; i < std::size(trips); i++) {
            const Trip& k = trips[i];
            nvn_tex t = texture(kPool + (16u << 20) + i * (1u << 20), k.w, k.h, k.format, ++serial);
            t.d.target = k.target, t.d.depth = int(k.layers), nvn_tex_layout(&t.d, &t.L);
            made.push_back(t);
            for (uint32_t b = 0; b < kSpan; b++) guest[in + i * kSpan + b] = put(i, b);
            memset(guest + back + i * kSpan, 0xA5, kSpan);
            nvn_p_copy_bt part{};
            c.add(NOP_COPY_STRIDE, nvn_p_copy_stride{k.stride});
            part.buf = in + i * kSpan, part.tex = &made.back(), part.r = k.r;
            c.add(NOP_COPY_B2T, part);
            part.buf = back + i * kSpan + 64;
            c.add(NOP_COPY_T2B, part);
        }
        c.add(NOP_COPY_STRIDE, nvn_p_copy_stride{0});
        const nvn_tex drawn = texture(kPool + (44u << 20), 70, 30, NVN_FORMAT_RGBA8, ++serial);
        const nvn_tex depth = texture(kPool + (45u << 20), 70, 30, NVN_FORMAT_DEPTH32F, ++serial);
        nvn_p_set_rt rt{};
        rt.n = 1, rt.color[0] = &drawn, rt.depth = &depth;
        c.add(NOP_SET_RT, rt), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 0, 0});   // (all of them: a clear keeps to the scissor, and one is left from before)
        c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {1, 0, 1, 1}}), c.add(NOP_CLEAR_DS, nvn_p_clear_ds{0.25f, 1, 0, 0});
        const uint64_t colours = back + std::size(trips) * kSpan, depths = colours + kSpan;
        memset(guest + colours, 0xA5, 2 * kSpan);
        nvn_p_copy_bt part{};
        part.r = {0, 0, 0, 70, 30, 1};
        part.buf = colours, part.tex = &drawn;
        c.add(NOP_COPY_T2B, part);
        part.buf = depths, part.tex = &depth;
        c.add(NOP_COPY_T2B, part);
        c.end();
        const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
        s.r->nvn_submit_q(&handle, 1, 1);
        NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
        for (size_t i = 0; i < std::size(trips); i++) {
            const Trip& k = trips[i];
            const uint64_t row = k.stride ? uint64_t(k.stride) : k.row, end = row * (k.rows - 1) + k.row;
            uint32_t wrong = 0;
            for (uint64_t b = 0; b < kSpan; b++) {
                const bool copied = b >= 64 && b - 64 < end && (b - 64) % row < k.row;
                wrong += guest[back + i * kSpan + b] != (copied ? put(i, b - 64) : 0xA5);
            }
            printf("%sa texture copied into a buffer, %s: %u bytes wrong\n", wrong ? "FAILED: " : "", k.what, wrong), failures += wrong != 0;
        }
        const auto all = [](uint64_t at, uint32_t want) {
            uint32_t n = 0;
            for (uint32_t x; n <= 70 * 30 && (memcpy(&x, guest + at + n * 4, 4), x == want); n++) {}
            return n == 70 * 30;   // (and not one more)
        };
        for (const auto& [at, want, what] : {std::tuple{colours, 0xFFFF00FFu, "a colour the GPU drew"}, {depths, 0x3E800000u, "a depth the GPU drew"}}) {
            const bool ok = all(at, want);
            printf("%sa texture copied into a buffer, %s\n", ok ? "" : "FAILED: ", what), failures += !ok;
        }
    }
    // the game's indirect draws: their counts and bases are words in its memory. One box covers the picture's middle, the other its last corner
    {
        const uint32_t place[] = {0xff007321, 0x000080ff, 0x00000c00, 0x000fe200,      // ALD.128 R0, a[0x80]: the first attribute
                                  0xff007322, 0x00007000, 0x00000cff, 0x000fe200,      // AST.128 a[0x70], R0: the position
                                  0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
        const uint32_t white[] = {0x00007802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R0, 1
                                  0x00017802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R1, 1
                                  0x00027802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R2, 1
                                  0x00037802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R3, 1
                                  0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
        const uint64_t at = kPool + 0x3a90000, corners = at + 0x8000, indices = at + 0x9000, args = at + 0xa000, counts = at + 0xb000;
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 2, prog.serial = 4100;
        const auto stage = [&](int k, uint32_t type, const uint32_t* code, uint32_t n) {
            MadeUp m(0);
            uint8_t b[0x80 + sizeof white]{};
            const uint32_t header = (type == 5 ? 2 : 1) | 3 << 5 | type << 10, bytes = 0x80 + n, all = 15;
            memcpy(b, &header, 4), memcpy(b + 0x80, code, n);
            if (type == 5) memcpy(b + 0x48, &all, 4);   // (it writes target 0's four channels)
            for (const int o : {0x38, 0x40, 0x44}) memcpy(m.control + o, &bytes, 4);
            memset(m.control + 0x56, 0, sizeof m.control - 0x56);
            const uint16_t which = uint16_t(k);
            memcpy(m.control + 0x56, &which, 2);
            const uint64_t here = at + uint64_t(k) * 0x4000;
            memcpy(guest + here, m.control, sizeof m.control), memcpy(guest + here + 0x1000, b, sizeof b);
            prog.sd[k] = {here + 0x1000, here};
        };
        stage(0, 1, place, sizeof place), stage(1, 5, white, sizeof white);
        float corner[12][4];
        uint16_t index[12];
        for (int k = 0; k < 12; k++) {
            const bool right = k % 6 == 1 || k % 6 == 2 || k % 6 == 4, top = k % 6 == 2 || k % 6 == 4 || k % 6 == 5;
            const float v[4] = {k < 6 ? (right ? 0.5f : -0.5f) : right ? 1.0f : 0.6f, top ? 1.0f : -1.0f, 0.5f, 1};
            memcpy(corner[k], v, sizeof v), index[k] = uint16_t(k % 6);
        }
        memcpy(guest + corners, corner, sizeof corner), memcpy(guest + indices, index, sizeof index);
        struct Run {
            bool indexed;
            int max, stride, count;   // (count -1: no buffer with one)
            bool middle, last;
            const char* what;
        };
        const Run runs[] = {{false, 1, 16, -1, true, false, "one"}, {false, 2, 16, -1, true, true, "two"}, {false, 2, 48, 1, true, false, "two, a count of one"},
                            {false, 2, 16, 0, false, false, "a count of none"}, {true, 2, 32, -1, true, true, "two, indexed"},
                            {true, 2, 20, 1, true, false, "two, indexed, a count of one"}};
        // (all of them before the first draw: no host says here what the CPU writes later, and the renderer may have a copy of the pool)
        for (size_t i = 0; i < std::size(runs); i++) {
            const Run& r = runs[i];
            for (uint32_t k = 0; k < 2; k++) {
                // (indexed: the second box by its base vertex; not: by its first vertex)
                const uint32_t arrays[5] = {6, 1, k * 6, 0, 0xFFFFFFFF}, indexed[5] = {6, 1, 0, k * 6, 0};
                memcpy(guest + args + i * 256 + k * uint64_t(r.stride), r.indexed ? indexed : arrays, r.indexed ? 20 : 16);
            }
            memcpy(guest + counts + i * 16, &r.count, 4);
        }
        for (size_t i = 0; i < std::size(runs); i++) {
            const Run& r = runs[i];
            const uint64_t here = args + i * 256, count = counts + i * 16;
            const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
            Commands c;
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &shown;
            c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {0, 0, 1, 1}});
            c.add(NOP_VIEWPORTS, nvn_p_viewports{0, 1, {{0, 0, 1280, 720}}}), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 1280, 720});
            c.add(NOP_DEPTH_RANGE, nvn_p_depth_range{0, 1});
            const auto state = [&c](int kind, const auto& st) {
                nvn_p_bind_state b{};
                b.kind = kind, memcpy(b.bytes, &st, sizeof st);
                c.add(NOP_BIND_STATE, b);
            };
            nvn_poly_st filled{};
            filled.mode = NVN_POLYGON_MODE_FILL;
            state(4, filled), state(5, nvn_ds_st{}), state(2, nvn_chmask_st{15});
            nvn_va_st attribute{};
            attribute.fmt = NVN_FORMAT_RGBA32F;
            nvn_p_bind_vattr va{0, 1, {}};
            memcpy(&va.st[0], &attribute, 4);
            nvn_p_bind_vbuf vb{};
            vb.n = 1, vb.r[0].address = corners, vb.r[0].size = sizeof corner;
            c.add(NOP_BIND_VATTR, va), c.add(NOP_BIND_VSTREAM, nvn_p_bind_vstream{0, 1, {{16, 0}}}), c.add(NOP_BIND_VBUF, vb);
            c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 3});
            nvn_p_draw_indirect d{};
            d.indexed = r.indexed, d.prim = NVN_DRAW_PRIMITIVE_TRIANGLES, d.itype = 1, d.max = r.max, d.stride = r.stride;
            d.ibuf = r.indexed ? indices : 0, d.indirect = here, d.count_addr = r.count < 0 ? 0 : count;
            c.add(NOP_DRAW_INDIRECT, d);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            const uint32_t want[2] = {r.middle ? 0xFFFFFFFF : 0xFFFF0000, r.last ? 0xFFFFFFFF : 0xFFFF0000};
            bool ok = false;
            for (int go = 0; go < 60 && !ok; go++) {   // (the first time its pipelines are made on another thread)
                if (go) Sleep(20);
                const int crop[4] = {0, 0, 1280, 720};
                s.r->nvn_submit_q(&handle, 1, 1), s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                ok = last_pixel[0] == want[0] && last_pixel[1] == want[1];
            }
            printf("%san indirect draw, %s: %08x and %08x%s", ok ? "" : "FAILED: ", r.what, last_pixel[0], last_pixel[1], ok ? "\n" : "");
            if (!ok) printf(", not %08x and %08x\n", want[0], want[1]), failures++;
        }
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
    // the memory the console counts stands past the limit, as it does for most of a player's session (issues 83 and 90). A light mask there
    // was no room for reads as all of the light, not none, and is that once it is made; a texture there is no room for is held without
    // its largest levels, and whole once there is room. A compute shader fetches a texel of each into an image, which is shown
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
        const uint64_t at = kPool + 0x3902000;
        memcpy(guest + at, m.control, sizeof m.control), memcpy(guest + at + 0x1000, code, sizeof code);
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 1, prog.serial = 3100;
        prog.sd[0] = {at + 0x1000, at};
        const nvn_tex image = texture(kPool + 0x100000, 16, 16, NVN_FORMAT_RGBA8, ++serial);
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        nvn_view ints{};
        ints.set_format = 1, ints.format = NVN_FORMAT_R32UI;
        s.r->nvn_register_texture(520, &image, &ints);
        // (each level one value, a float like any other: the one read says which level it is)
        constexpr uint32_t kTop = 0x80800000, kOne = 0x3F800000;
        const auto levelled = [&](uint64_t gpu) {
            nvn_tex t{};
            t.magic = 1, t.serial = ++serial, t.gpu = gpu;
            t.d.target = NVN_TEXTURE_TARGET_2D, t.d.format = NVN_FORMAT_R32F, t.d.width = t.d.height = 1024, t.d.depth = 1, t.d.levels = 11;
            t.d.swizzle_r = NVN_TEXTURE_SWIZZLE_R, t.d.swizzle_g = NVN_TEXTURE_SWIZZLE_G, t.d.swizzle_b = NVN_TEXTURE_SWIZZLE_B,
            t.d.swizzle_a = NVN_TEXTURE_SWIZZLE_A;
            nvn_tex_layout(&t.d, &t.L);
            NEED(gpu + t.L.size <= kPool + (16u << 20));
            for (uint32_t k = 0; k < 11; k++) {
                const uint64_t end = k < 10 ? nvn_tex_level_offset(&t.d, k + 1) : t.L.size;
                for (uint64_t o = nvn_tex_level_offset(&t.d, k); o < end; o += 4) {
                    const uint32_t v = kTop + k;
                    memcpy(guest + gpu + o, &v, 4);
                }
            }
            return t;
        };
        const nvn_tex warm = levelled(kPool + 0x300000), ground = levelled(kPool + 0x900000);
        const nvn_tex mask = texture(kPool + 0xF00000, 320, 180, NVN_FORMAT_RGBA8, ++serial);
        nvn_view reds{};
        s.r->nvn_register_texture(521, &warm, &reds), s.r->nvn_register_texture(522, &ground, &reds), s.r->nvn_register_texture(523, &mask, &reds);
        const auto read = [&](int id, bool clear, bool bound) {
            Commands c;
            if (bound) {
                nvn_p_set_rt rt{};
                rt.n = 1, rt.color[0] = &mask;
                c.add(NOP_SET_RT, rt);
                if (clear) c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {1, 1, 1, 1}});
            }
            nvn_p_bind_handles x{}, i{};
            x.stage = i.stage = 5, x.n = i.n = 1, x.h[0] = uint32_t(id), i.h[0] = 520;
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
            return last_pixel[0];
        };
        const auto said_so = [&](const char* what) {
            std::lock_guard g(said_mu);
            for (const std::string& l : said)
                if (l.find(what) != std::string::npos) return true;
            return false;
        };
        const auto check = [&](const char* what, bool right, uint32_t got) {
            printf(right ? "%s: %08x\n" : "FAILED: %s shows %08x\n", what, got);
            failures += !right;
        };
        uint32_t got = read(521, false, false);   // (what the shader needs is made while there is room)
        check("memory there: a texture's largest level", got == kTop, got);
        console_says = uint64_t(kLimitMb + 4) << 20;
        Sleep(400);   // (it is asked every 100 ms)
        got = read(522, false, false);
        check("past the limit: a texture, by a smaller level", got > kTop && got <= kTop + 10, got);
        CHECK(said_so("is held without its"));
        console_says = uint64_t(kLimitMb + 60) << 20;
        Sleep(400);   // (it is asked every 100 ms)
        got = read(523, true, true);
        check("past the limit: a light mask there was no room for", got == kOne, got);
        CHECK(said_so("it reads as all of the light"));
        console_says = 1ull << 30;
        Sleep(400);   // (it is asked every 100 ms)
        got = read(523, false, true);
        check("memory back: the light mask, made and not cleared again", got == kOne, got);
        int frames = 0;
        do got = read(522, false, false);
        while (got != kTop && ++frames < 300);
        check("memory back: the texture's largest level", got == kTop, got);
        printf("(after %d frames)\n", frames);
        console_says = 0;
    }
    // a mod's screenshots (gfx.screenshot): the picture at its own size in a file, each asked for answered once, however fast they come
    {
        static std::atomic<int> written, refused;
        const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial), other = texture(kPool + (8u << 20), 160, 90, NVN_FORMAT_RGBA8, ++serial);
        char folder[MAX_PATH]{};
        GetTempPathA(MAX_PATH, folder);
        const std::string path = std::string(folder) + "longshot_test_shot_" + std::to_string(GetCurrentProcessId()) + "_";
        constexpr int kShots = 24;
        int taken = 0;
        for (int k = 0; k < 400 && (k < kShots || written + refused < taken); k++) {
            if (k < kShots) taken += s.r->shot_full((path + std::to_string(k) + ".png").c_str(), [](void*, int64_t, int ok) { (ok ? written : refused)++; }, nullptr);
            Commands c;
            nvn_p_set_rt rt{};
            for (const nvn_tex* const t : {&shown, &other}) {
                rt.n = 1, rt.color[0] = t;
                c.add(NOP_SET_RT, rt);
                c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {t == &shown ? 1.0f : 0.0f, 0, t == &shown ? 0.0f : 1.0f, 1}});
            }
            nvn_p_copy_tt x{};
            x.src = &other, x.dst = &shown, x.sr = {0, 0, 0, 160, 90, 1}, x.dr = {1120, 0, 0, 160, 90, 1};   // (the first rows' last columns)
            c.add(NOP_COPY_T2T, x);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_submit_q(&handle, 1, 1), s.r->nvn_present(&shown, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            if (k >= kShots) Sleep(5);
        }
        CHECK(taken >= 16 && written == taken && !refused);
        int right = 0;
        for (int k = 0; k < kShots; k++) {
            const std::string file = path + std::to_string(k) + ".png";
            std::vector<uint8_t> b(3 << 20);
            FILE* const f = fopen(file.c_str(), "rb");
            if (!f) continue;
            b.resize(fread(b.data(), 1, b.size(), f)), fclose(f), DeleteFileA(file.c_str());
            const auto pixel = [&](size_t x, size_t y) { return png_pixel(b, x, y); };
            right += b.size() > 2'700'000 && b[18] == 5 && b[19] == 0 && b[22] == 2 && b[23] == 0xD0 && pixel(0, 0) == 0x0000FF && pixel(1119, 89) == 0x0000FF &&
                     pixel(1120, 0) == 0xFF0000 && pixel(1279, 89) == 0xFF0000 && pixel(1279, 90) == 0x0000FF && pixel(1279, 719) == 0x0000FF;
        }
        printf("a mod's screenshots: %d asked for, one a frame: %d taken, %d written, %d right\n", kShots, taken, written.load(), right);
        CHECK(right == taken);
    }
    // the mods' output effects, over a picture of one colour with a patch of another in its last corner: the CRT filter's own passes
    // and Colour vision's, alone, in a row, behind a before/after line, by the frame's world, switched off, and refused
    const std::string effects = std::string(argv[1]) + "\\effects";
    const std::vector<uint32_t> correct = spirv(effects, "correct"), raster = spirv(effects, "downsample"), lottes = spirv(effects, "lottes"),
                                hyllian = spirv(effects, "hyllian"), zfast = spirv(effects, "zfast");
    {
        const auto rgb = [](uint32_t r, uint32_t g, uint32_t b) { return r | g << 8 | b << 16 | 255u << 24; };
        const auto near_to = [](uint32_t a, uint32_t b, int by) {
            for (int c = 0; c < 24; c += 8)
                if (abs(int(a >> c & 255) - int(b >> c & 255)) > by) return false;
            return true;
        };
        const auto lit = [](uint32_t p) { return int(p & 255) + int(p >> 8 & 255) + int(p >> 16 & 255); };
        // (Colour vision's own arithmetic, game/mods/colour-vision/effects/correct.glsl, worked out apart)
        const uint32_t base = rgb(200, 60, 40), patch = rgb(40, 160, 220), base_deutan = rgb(197, 45, 142), patch_deutan = rgb(47, 162, 207),
                       base_tritan = rgb(198, 63, 40);
        const nvn_tex t = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        const nvn_tex patched = texture(kPool + (40u << 20), 64, 64, NVN_FORMAT_RGBA8, ++serial);
        for (uint64_t i = 0; i < patched.L.size / 4; i++) memcpy(guest + patched.gpu + i * 4, &patch, 4);
        const auto present = [&](const int (&crop)[4]) {
            Commands c;
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &t;
            c.add(NOP_SET_RT, rt);
            c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {200 / 255.0f, 60 / 255.0f, 40 / 255.0f, 1.0f}});
            nvn_p_copy_tt x{};
            x.src = &patched, x.dst = &t, x.sr = {0, 0, 0, 64, 64, 1}, x.dr = {1280 - 64, 720 - 64, 0, 64, 64, 1};
            c.add(NOP_COPY_T2T, x);
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            s.r->nvn_present(&t, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
        };
        const int all[4] = {0, 0, 1280, 720};
        const auto show = [&](const std::vector<MadeEffect>& e, int frames = 2) {
            list_effects(e);
            for (int i = 0; i < frames; i++) present(all);
        };
        const auto state = [](uint64_t id) {
            std::lock_guard g(told_mu);
            return told[id];
        };
        const auto is = [&](const char* what, bool right) {
            if (right) return void(printf("output effects: %s: %08x, in the corner %08x\n", what, shown_at(8, 8), shown_at(1270, 710)));
            printf("FAILED: output effects: %s: %08x %08x %08x, in the corner %08x; the first is told as %d (%s)\n", what, shown_at(8, 8),
                   shown_at(639, 360), shown_at(640, 360), shown_at(1270, 710), state(1).state, state(1).why.c_str());
            failures++;
        };
        const auto plain = [&] { return shown_at(8, 8) == base && shown_at(1270, 710) == patch && shown_at(1270, 8) == base && shown_at(8, 710) == base; };
        present(all);
        is("none", plain());
        MadeEffect deutan = colour_vision(1, correct, 2);
        show({deutan});
        // (the patch is in the last corner alone: the picture is neither turned over nor moved)
        const auto recoloured = [&](uint32_t b, uint32_t p) {
            return near_to(shown_at(8, 8), b, 1) && near_to(shown_at(1270, 710), p, 1) && near_to(shown_at(1270, 8), b, 1) && near_to(shown_at(8, 710), b, 1) &&
                   near_to(shown_at(1216, 656), p, 1) && near_to(shown_at(1215, 655), b, 1);
        };
        is("Colour vision", recoloured(base_deutan, patch_deutan) && state(1).state == GAME_PASS_RUNNING);
        // a mod's screenshot then: the picture as it is shown, the effects in it, and the game's own again once they are gone
        for (const bool with : {true, false}) {
            static std::atomic<int> shot_written;
            shot_written = 0;
            char folder[MAX_PATH]{};
            GetTempPathA(MAX_PATH, folder);
            const std::string file = std::string(folder) + "longshot_test_effect_shot_" + std::to_string(GetCurrentProcessId()) + ".png";
            if (!with) list_effects({});
            CHECK(s.r->shot_full(file.c_str(), [](void*, int64_t, int ok) { shot_written = ok ? 1 : -1; }, nullptr) == 1);
            for (int k = 0; k < 400 && !shot_written; k++) present(all), Sleep(k ? 5 : 0);
            std::vector<uint8_t> b(3 << 20);
            if (FILE* const f = fopen(file.c_str(), "rb")) b.resize(fread(b.data(), 1, b.size(), f)), fclose(f), DeleteFileA(file.c_str());
            else b.clear();
            const uint32_t at[2] = {png_pixel(b, 8, 8), png_pixel(b, 1270, 710)}, want[2] = {with ? base_deutan : base, with ? patch_deutan : patch};
            const bool right = shot_written == 1 && near_to(at[0] | 0xFF000000u, want[0], with) && near_to(at[1] | 0xFF000000u, want[1], with);
            printf("%soutput effects: a mod's screenshot %s: %06x, in the corner %06x\n", right ? "" : "FAILED: ", with ? "with one" : "without", at[0], at[1]);
            failures += !right;
        }
        list_effects({colour_vision(1, correct, 3)}), present(all);
        is("its param set", near_to(shown_at(8, 8), base_tritan, 1));
        const int part[4] = {80, 20, 1280, 720};
        list_effects({deutan}), present(part);
        is("of a part of the game's texture", last_desc.Width == 1200 && last_desc.Height == 700 && near_to(shown_at(8, 8), base_deutan, 1) &&
                                                  near_to(shown_at(1199, 699), patch_deutan, 1) && near_to(shown_at(1135, 635), base_deutan, 1));
        deutan.split = 0.5f;
        show({deutan});
        is("a before/after line", shown_at(8, 8) == base && shown_at(639, 360) == base && near_to(shown_at(640, 360), base_deutan, 1) &&
                                      near_to(shown_at(1270, 710), patch_deutan, 1));
        deutan.split = -1.0f, deutan.when = GAME_OUT_NO_WORLD;
        show({deutan}, 5);
        is("for menus alone, in the world", plain() && state(1).state == GAME_PASS_WAITING);
        world_drawn = 0;
        show({deutan}, 2);
        is("for menus alone, in one", recoloured(base_deutan, patch_deutan));
        world_drawn = 1, deutan.when = GAME_OUT_ALWAYS;

        // (uv from the picture's top left; a pass's image in half floats; the second input, the shader having no first)
        MadeEffect by_uv = colour_vision(2, correct, 2);
        GameOutStep second = made_step({});
        second.ninputs = 2, second.inputs[0].from = GAME_OUT_FROM_PICTURE, second.inputs[1].from = GAME_OUT_FROM_STEP;
        by_uv.steps.push_back({&kUvShader, {}, second});
        show({by_uv});
        is("a pass by its uv, of the pass before it", near_to(shown_at(0, 0), base_deutan & 0xFF0000, 1) && near_to(shown_at(1279, 0), (base_deutan & 0xFF0000) | 255, 1) &&
               near_to(shown_at(0, 719), (base_deutan & 0xFF0000) | 255 << 8, 1) && near_to(shown_at(1279, 719), (patch_deutan & 0xFF0000) | 0xFFFF, 1));

        // (the scan lines: a picture of one colour shows each line of a raster of 240 as three rows, the middle one the brightest)
        const auto lines = [&] {
            const auto row = [&](uint32_t y) {
                int sum = 0;
                for (uint32_t x = 400; x < 424; x++) sum += lit(shown_at(x, y));
                return sum;
            };
            bool right = true;
            for (uint32_t y = 330; y < 360; y += 3) right &= row(y + 1) * 10 > row(y) * 11 && row(y + 1) * 10 > row(y + 2) * 11 && row(y) > 24 * 40;
            return right;
        };
        const auto blue = [&](uint32_t x, uint32_t y) {   // (the patch's colour and not the picture's: a mask darkens some texels)
            int r = 0, b = 0;
            for (uint32_t i = 0; i < 12; i++)
                for (uint32_t k = 0; k < 12; k++) r += int(shown_at(x + i, y + k) & 255), b += int(shown_at(x + i, y + k) >> 16 & 255);
            return b > r;
        };
        const struct {
            const char* what;
            const std::vector<uint32_t>& filter;
            int style;
        } filters[] = {{"the CRT filter, Lottes aperture grille", lottes, 1}, {"the CRT filter, Lottes consumer TV", lottes, 2},
                       {"the CRT filter, Hyllian Fast", hyllian, 3}, {"the CRT filter, zfast CRT", zfast, 4}};
        for (const auto& f : filters) {
            show({crt(10 + f.style, raster, f.filter, f.style, 240)});
            // (the curved screen leaves the corners black: what is sampled past the raster's edge)
            const bool corner = f.style == 2 ? !lit(shown_at(0, 0)) && !lit(shown_at(1279, 719)) : blue(1250, 690) && !blue(1250, 20) && !blue(20, 690);
            is(f.what, lines() && corner && state(10 + f.style).state == GAME_PASS_RUNNING);
        }
        const std::vector<uint32_t> filtered = last_picture;
        show({crt(14, raster, zfast, 4, 240), deutan});
        bool both = last_picture.size() == filtered.size() && !filtered.empty();
        for (size_t i = 0; both && i < filtered.size(); i += 9973) both = abs(lit(filtered[i]) - lit(last_picture[i])) < 200;
        is("the CRT filter, then Colour vision", both && last_picture != filtered && lines() && state(1).state == GAME_PASS_RUNNING && state(14).state == GAME_PASS_RUNNING);

        // the Mods tab: a mod's effects listed, and the player's switch of one
        LsEffectStatus row{};
        show({deutan});
        CHECK(s.r->renderer_effects("system/colour-vision", &row, 1) == 1 && row.state == GAME_PASS_RUNNING && row.on && row.player_on);
        CHECK(s.r->renderer_effects("system/crt", &row, 1) == 0);
        LsRendererAction act{};
        act.size = sizeof act, act.layout = LS_CAPS_LAYOUT, act.kind = LS_ACTION_EFFECT, act.key = "system/colour-vision";
        CHECK(s.r->renderer_action(&act) == 1);
        show({deutan});
        is("switched off by the player", plain() && state(1).state == GAME_PASS_WAITING);
        CHECK(s.r->renderer_effects("system/colour-vision", &row, 1) == 1 && !row.player_on && row.why[0]);
        act.on = 1;
        CHECK(s.r->renderer_action(&act) == 1);
        show({deutan});
        is("switched on again", recoloured(base_deutan, patch_deutan));

        // the recording: the picture in the app's hands as NV12, with the mods' effects in it and without, told of in a corner of what is
        // shown and not in the video; ended by the player, and by the app
        {
            using namespace longshot_record;
            const auto luma = [](uint32_t c) { return int(16.5 + (0.2126 * (c & 255) + 0.7152 * (c >> 8 & 255) + 0.0722 * (c >> 16 & 255)) * 219 / 255); };
            const auto holds = [&](int x, int y, uint32_t c) {   // (the recording's pixel, as this colour is)
                if (record_nv12.size() != kBytes) return false;
                const double r = (c & 255) / 255.0, g = (c >> 8 & 255) / 255.0, b = (c >> 16 & 255) / 255.0, l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                const int cb = int(128.5 + (b - l) / 1.8556 * 224), cr = int(128.5 + (r - l) / 1.5748 * 224);
                const uint8_t* const uv = &record_nv12[size_t(kWidth) * kHeight + size_t(y / 2) * kWidth + size_t(x / 2) * 2];
                return abs(record_nv12[size_t(y) * kWidth + x] - luma(c)) <= 2 && abs(uv[0] - cb) <= 2 && abs(uv[1] - cr) <= 2;
            };
            const auto pictures = [&](int n) {   // (until so many more came)
                const int want = record_got + n;
                for (int k = 0; k < 400 && record_got < want; k++) present(all), Sleep(5);
                return record_got >= want;
            };
            const auto said_so = [&](const char* what, bool right) {
                printf("%srecording: %s (%d pictures, row %d)\n", right ? "" : "FAILED: ", what, record_got.load(), record_row.load());
                failures += !right;
            };
            show({});
            const std::vector<uint32_t> unmarked = last_picture;
            CHECK(record_got == 0 && !record_asked[kStart]);
            record_row = 1;
            said_so("the game's picture", pictures(3) && holds(8, 8, base) && holds(1270, 710, patch) && holds(1270, 8, base) && holds(1214, 654, base) &&
                                              holds(1218, 658, patch));
            said_so("its mark is over the picture shown", last_picture != unmarked && shown_at(8, 8) == base && shown_at(1270, 710) == patch);
            list_effects({deutan});
            said_so("with the mods' effects", pictures(6) && holds(8, 8, base_deutan) && holds(1270, 710, patch_deutan));
            list_effects({});
            const int part2[4] = {0, 0, 640, 720};   // (a narrow one: whole, black beside it)
            const int want = record_got + 4;
            for (int k = 0; k < 400 && record_got < want; k++) present(part2), Sleep(5);
            said_so("another shape", record_got >= want && holds(640, 360, base) && holds(8, 360, 0xFF000000u) && holds(1270, 360, 0xFF000000u));
            record_row = 0, present(all), present(all);
            const int got = record_got;
            for (int k = 0; k < 20; k++) present(all), Sleep(5);
            said_so("ended by the player", record_asked[kStop] == 1 && record_got == got);
            record_row = 1, pictures(1), record_says = kFailed, present(all), present(all);
            said_so("ended by the app: the row is Off again", record_row == 0 && record_asked[kStart] == 2 && record_asked[kStop] == 1);
            record_says = kOff;
        }

        // refused, each with its reason, the others drawn: images past a console's memory, and a shader that is none
        MadeEffect big = crt(20, raster, zfast, 4, 240);
        big.steps[0].out.size = GAME_OUT_SIZE_SCALE, big.steps[0].out.scale = 4.0f, big.steps[0].out.format = GAME_OUT_RGBA32F;
        MadeEffect bad = colour_vision(21, correct, 2);
        std::vector<uint32_t> broken = correct;
        broken[0] ^= 1, bad.steps[0].words = &broken;
        show({big, bad, deutan});
        is("one too large, one of no shader, and one drawn", recoloured(base_deutan, patch_deutan) && state(20).state == GAME_PASS_UNSUPPORTED &&
               state(20).why.find(" MB") != std::string::npos && state(21).state == GAME_PASS_STOPPED && !state(21).why.empty());
        show({deutan}, 70);   // (long enough for its GPU time to be told and logged)
        bool timed = false;
        {
            std::lock_guard g(said_mu);
            for (const std::string& l : said) timed |= l.find("ms of GPU time a frame") != std::string::npos;
        }
        is("its GPU time", timed && state(1).us > 0);
        show({});
        is("none again", plain());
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
    // the game's buffer copies and clears are in the stream's order (RX_D3D12_GPU_COPIES): a draw takes its corners from where one put
    // them just before it, and the clear after it does not take them away. The corners go on to a third place, which the game reads
    {
        const uint32_t place[] = {0xff007321, 0x000080ff, 0x00000c00, 0x000fe200,      // ALD.128 R0, a[0x80]: the first attribute
                                  0xff007322, 0x00007000, 0x00000cff, 0x000fe200,      // AST.128 a[0x70], R0: the position
                                  0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
        const uint32_t white[] = {0x00007802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R0, 1
                                  0x00017802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R1, 1
                                  0x00027802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R2, 1
                                  0x00037802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R3, 1
                                  0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
        const uint64_t at = kCopies, from = at + 0x8000, on = at + 0x28000;
        const uint64_t zeros = kPool + 0x3f80000;   // (64 KB blocks nothing was written to, past what opened beside them: the GPU's copy is without them)
        constexpr uint64_t kBytes = 1024;
        nvn_prog prog{};
        prog.magic = 1, prog.nstage = 2, prog.serial = 5000;
        const auto stage = [&](int k, uint32_t type, const uint32_t* code, uint32_t n) {
            MadeUp m(0);
            uint8_t b[0x80 + sizeof white]{};
            const uint32_t header = (type == 5 ? 2 : 1) | 3 << 5 | type << 10, bytes = 0x80 + n, all = 15;
            memcpy(b, &header, 4), memcpy(b + 0x80, code, n);
            if (type == 5) memcpy(b + 0x48, &all, 4);   // (it writes target 0's four channels)
            for (const int o : {0x38, 0x40, 0x44}) memcpy(m.control + o, &bytes, 4);
            memset(m.control + 0x56, 0, sizeof m.control - 0x56);
            const uint16_t which = uint16_t(k);
            memcpy(m.control + 0x56, &which, 2);
            const uint64_t here = at + uint64_t(k) * 0x4000;
            memcpy(guest + here, m.control, sizeof m.control), memcpy(guest + here + 0x1000, b, sizeof b);
            prog.sd[k] = {here + 0x1000, here};
        };
        stage(0, 1, place, sizeof place), stage(1, 5, white, sizeof white);
        float corners[kBytes / 4]{};   // (a triangle over all of the picture, then zeros: nothing)
        const float three[12] = {-1, -1, 0.5f, 1, 3, -1, 0.5f, 1, -1, 3, 0.5f, 1};
        memcpy(corners, three, sizeof three);
        struct Way {
            uint64_t src;
            bool cleared;   // (the clear comes before the draw, and the copy after it)
            const char* what;
            uint64_t used = kCopies + 0x18000;
        };
        const Way ways[] = {{from, false, "a copy within a pool"}, {kSecond + 0x100, false, "a copy from a pool the GPU has not used"},
                            {kThird + 0x100, false, "a copy from another pool"}, {from, true, "a clear"},
                            {from, false, "a copy into zeros the GPU's copy is without", zeros}};
        // (all the game writes)
        memset(guest + from, 0, kCopies + kCopiesSize - from);
        for (const Way& w : ways) memcpy(guest + w.src, corners, kBytes);
        wrote(kCopies, kCopiesSize);
        for (uint32_t i = 0; i < std::size(ways); i++) {
            const Way& w = ways[i];
            const uint64_t used = w.used;
            const nvn_tex shown = texture(kPool + (16u << 20), 1280, 720, NVN_FORMAT_RGBA8, ++serial);
            Commands c;
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &shown;
            c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {0, 0, 1, 1}});
            c.add(NOP_VIEWPORTS, nvn_p_viewports{0, 1, {{0, 0, 1280, 720}}}), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 1280, 720});
            c.add(NOP_DEPTH_RANGE, nvn_p_depth_range{0, 1});
            const auto state = [&c](int kind, const auto& st) {
                nvn_p_bind_state b{};
                b.kind = kind, memcpy(b.bytes, &st, sizeof st);
                c.add(NOP_BIND_STATE, b);
            };
            nvn_poly_st filled{};
            filled.mode = NVN_POLYGON_MODE_FILL;
            state(4, filled), state(5, nvn_ds_st{}), state(2, nvn_chmask_st{15});
            nvn_va_st attribute{};
            attribute.fmt = NVN_FORMAT_RGBA32F;
            nvn_p_bind_vattr va{0, 1, {}};
            memcpy(&va.st[0], &attribute, 4);
            c.add(NOP_BIND_VATTR, va), c.add(NOP_BIND_VSTREAM, nvn_p_bind_vstream{0, 1, {{16, 0}}});
            c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 3});
            const auto draw = [&c](uint64_t corners_at) {
                nvn_p_bind_vbuf vb{};
                vb.n = 1, vb.r[0].address = corners_at, vb.r[0].size = kBytes;
                c.add(NOP_BIND_VBUF, vb), c.add(NOP_DRAW, nvn_p_draw{NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3, 0, 1});
            };
            const nvn_p_clear_buf clear{used, kBytes, 0, 0};
            const nvn_p_copy_bb copy{w.src, used, kBytes};
            if (w.cleared) c.add(NOP_CLEAR_BUF, clear);
            else c.add(NOP_COPY_B2B, copy);
            draw(used);
            c.add(NOP_COPY_B2B, nvn_p_copy_bb{used, on + i * kBytes, kBytes});
            if (w.cleared) c.add(NOP_COPY_B2B, copy);
            else c.add(NOP_CLEAR_BUF, clear);
            draw(w.src == kThird + 0x100 ? kThird + 0x8000 : used + kBytes);   // (zeros: nothing. The GPU uses the third pool from now on)
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            const uint32_t want = w.cleared ? 0xFFFF0000 : 0xFFFFFFFF;
            bool ok = false;
            for (int go = 0; go < 60 && (go < 3 || !ok); go++) {   // (the first time its pipeline is made on another thread, and the pools are opened)
                if (go) Sleep(20);
                const int crop[4] = {0, 0, 1280, 720};
                s.r->nvn_submit_q(&handle, 1, 1), s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                ok = last_pixel[0] == want && last_pixel[1] == want;
            }
            const uint8_t none[kBytes]{};
            const void *const before = w.cleared ? static_cast<const void*>(none) : corners, *const after = w.cleared ? static_cast<const void*>(corners) : none;
            const bool sent = !memcmp(guest + on + i * kBytes, before, kBytes), left = !memcmp(guest + used, after, kBytes);
            printf("%s%s before a draw of it: %08x and %08x%s\n", ok && sent && left ? "" : "FAILED: ", w.what, last_pixel[0], last_pixel[1],
                   !sent ? ", the copy after it wrong in memory" : left ? "" : ", what came last not in memory");
            if (!ok || !sent || !left) failures++;
        }
    }
    // the game's upscale in play, a network that does not translate here: AMD FSR 1's pass draws it at 50 %, and the Sharpness row
    // over it. One colour all over stays what it is, squared back. Then the row's AMD FSR 3.1: its passes made and their trial right
    {
        static LsSettings rows[5]{};   // (read for the rest of the run)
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
            if (!k) {
                screen_effects(*s.r, shown, in, handle, x, serial, nullptr);
                in_the_world(*s.r, shown, c, x, out_, serial);
                continue;
            }
            rows[2] = rows[1], rows[2].dlss = 3;
            CHECK(s.r->settings_apply(&rows[2], &rows[2]) == 1);
            {
                LsRendererStatus now{};
                CHECK(s.r->renderer_status(&now) == 1 && now.upscaler == LS_RUNNING_NONE);   // (the stand-in so far: no vendor's)
            }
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
            // (what the menu reads: the engine that draws, and the display's refresh, read again when it changes)
            LsRendererStatus runs{};
            CHECK(s.r->renderer_status(&runs) == 1 && runs.upscaler == (ready ? LS_RUNNING_FSR : LS_RUNNING_NONE));
            LsCapabilities caps{};
            CHECK(s.r->capabilities(&caps) == 1 && caps.refresh_mhz == 60000);
            if (ready) in_the_world(*s.r, shown, c, x, out_, serial, "AMD FSR 3.1");
            if (ready) screen_effects(*s.r, shown, in, handle, x, serial, "AMD FSR 3.1");
            const uint64_t before = caps.generation;
            CHECK(s.r->capabilities(&caps) == 1 && caps.generation == before);
            window_mhz = 119880;
            CHECK(s.r->capabilities(&caps) == 1 && caps.refresh_mhz == 119880 && caps.generation != before);
            window_mhz = 60000;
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

            // the mods' output effects over both, the made frame too (grey stays grey and this picture's colours do not)
            const uint32_t uncorrected = last_pixel[0];
            list_effects({colour_vision(30, correct, 2)});
            for (int go = 0; go < 3; go++) {
                s.r->nvn_submit_q(&hud_handle, 1, 1);
                s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            }
            const auto same_colour = [](uint32_t a, uint32_t b) { return !((a ^ b) & 0xFFFFFF); };
            const bool each = !same_colour(last_pixel[0], uncorrected) && same_colour(last_pixel[0], before_pixel[0]) && same_colour(last_pixel[1], before_pixel[1]);
            if (each) printf("output effects: over a made frame %08x, over the game's %08x\n", before_pixel[0], last_pixel[0]);
            else printf("FAILED: output effects: over a made frame %08x %08x, over the game's %08x %08x, without %08x\n", before_pixel[0], before_pixel[1],
                        last_pixel[0], last_pixel[1], uncorrected), failures++;
            const uint32_t corrected = last_pixel[0];
            list_effects({});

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

            // actor motion: a skinned quad drawn into the scene's upper left quarter, in every other frame 8 pixels right and 4 down of
            // where it was by its bones and its origin, the camera still. The motion is looked at in the picture's place
            // (RX_VK_DLSS_DEBUG=motion: its size in red and green over 16 pixels, the depth in blue): at the quad and beside it.
            // Each kind of weights and joints the game's models have; and a quad behind the scene's depth, which has the camera's: none
            {
                const uint32_t place[] = {0xff007321, 0x000080ff, 0x00000c00, 0x000fe200,      // ALD.128 R0, a[0x80]: the first attribute
                                          0xff007322, 0x00007000, 0x00000cff, 0x000fe200,      // AST.128 a[0x70], R0: the position
                                          0x00047802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R4, 1: a program of its own, as the draws'
                                          // before this one are translated for a depth of 0 to 1 (the game keeps to one of the two)
                                          0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
                const uint32_t white[] = {0x00007802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R0, 1
                                          0x00017802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R1, 1
                                          0x00027802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R2, 1
                                          0x00037802, 0x3f800000, 0x00000f00, 0x000fe200,      // MOV R3, 1
                                          0x0000794d, 0, 0x03800000, 0x000fea00};              // EXIT
                const uint64_t base = kPool + 0x3700000, camera = base + 0x10000, object = base + 0x11000, palette = base + 0x12000;
                nvn_prog drawn_with{};
                drawn_with.magic = 1, drawn_with.nstage = 2, drawn_with.serial = 6000;
                const auto stage = [&](int k, uint32_t type, const uint32_t* code, uint32_t n) {
                    MadeUp v(0);
                    uint8_t b[0x80 + sizeof white]{};
                    const uint32_t header = (type == 5 ? 2 : 1) | 3 << 5 | type << 10, size = 0x80 + n, all = 15;
                    memcpy(b, &header, 4), memcpy(b + 0x80, code, n);
                    if (type == 5) memcpy(b + 0x48, &all, 4);   // (it writes target 0's four channels)
                    for (const int o : {0x38, 0x40, 0x44}) memcpy(v.control + o, &size, 4);
                    memset(v.control + 0x56, 0, sizeof v.control - 0x56);
                    const uint16_t which = uint16_t(k);
                    memcpy(v.control + 0x56, &which, 2);
                    const uint64_t here = base + uint64_t(k) * 0x4000;
                    memcpy(guest + here, v.control, sizeof v.control), memcpy(guest + here + 0x1000, b, sizeof b);
                    drawn_with.sd[k] = {here + 0x1000, here};
                };
                stage(0, 1, place, sizeof place), stage(1, 5, white, sizeof white);
                float block[0x230 / 4]{};
                const float near_z = 0.1f, far_z = 1000, size[2] = {640, 360};
                for (int k = 0; k < 4; k++) block[0x30 / 4 + k * 5] = 1;   // (the view-projection: none, so the world is the clip space)
                block[0x70 / 4] = 1, block[0x84 / 4] = 16.0f / 9, block[0x98 / 4] = -(far_z + near_z) / (far_z - near_z);
                block[0x9c / 4] = -2 * far_z * near_z / (far_z - near_z), block[0xa8 / 4] = -1;
                memcpy(&block[0x120 / 4], size, sizeof size), memcpy(guest + camera, block, sizeof block);
                struct Way {
                    int position, weights[2], joints[2];
                    bool hidden;
                    const char* what;
                    int depth = NVN_FORMAT_DEPTH32F;
                };
                constexpr int kNone = 0;
                const Way ways[] = {
                    {NVN_FORMAT_RGB32F, {NVN_FORMAT_RGBA8, kNone}, {NVN_FORMAT_RGBA16UI, kNone}, false, "four bones"},
                    {NVN_FORMAT_RGBA16F, {NVN_FORMAT_RGBA8, NVN_FORMAT_R8}, {NVN_FORMAT_RGBA8UI, NVN_FORMAT_R16UI}, false, "five bones"},
                    {NVN_FORMAT_RGB32F, {NVN_FORMAT_RG8, kNone}, {NVN_FORMAT_RG8UI, kNone}, false, "two bones"},
                    {NVN_FORMAT_RGB32F, {kNone, kNone}, {NVN_FORMAT_R8UI, kNone}, false, "one bone"},
                    {NVN_FORMAT_RGB32F, {NVN_FORMAT_RGBA8, kNone}, {NVN_FORMAT_RGBA16UI, kNone}, true, "hidden"},
                    {NVN_FORMAT_RGB32F, {NVN_FORMAT_RGBA8, kNone}, {NVN_FORMAT_RGBA16UI, kNone}, false, "in a 16-bit depth", NVN_FORMAT_DEPTH16}};
                constexpr uint32_t kStride = 40, kJunk = 2;
                constexpr float kHere = 0.5f;   // (its depth in the clip space: 0.75 in the target)
                float gather[std::size(ways)][5]{};   // (each influence's weight, and its joint)
                int joint_of[5] = {5, 2, 7, 1, 6};
                for (size_t k = 0; k < std::size(ways); k++) {   // (all written before the first is drawn: no host says here what the CPU writes later)
                    const Way& way = ways[k];
                    const uint8_t four[5] = {51, 26, 51, 102, 25}, pair[2] = {153, 102};
                    const int n = way.weights[1] ? 5 : way.weights[0] == NVN_FORMAT_RGBA8 ? 4 : way.weights[0] ? 2 : 1;
                    uint8_t* const at_ = guest + base + 0x20000 + k * 0x1000;
                    memset(at_, 0x3F, kJunk * kStride);
                    for (int v = 0; v < 4; v++) {
                        uint8_t* const q = at_ + (kJunk + uint32_t(v)) * kStride;
                        memset(q, 0, kStride);
                        const float xyz[3] = {v == 1 || v == 2 ? -0.125f : -0.875f, v >= 2 ? 0.875f : 0.125f,
                                              way.depth == NVN_FORMAT_DEPTH16 ? kHere + 0.00001f : kHere};   // (between two of its steps)
                        if (way.position == NVN_FORMAT_RGB32F) memcpy(q, xyz, 12);
                        else
                            for (int c = 0; c < 4; c++) {
                                uint32_t bits;
                                const float f = c < 3 ? xyz[c] : 1;
                                memcpy(&bits, &f, 4);
                                const uint16_t half = uint16_t((bits >> 16 & 0x8000) | (((bits >> 23 & 255) - 112) << 10) | (bits >> 13 & 1023));
                                memcpy(q + c * 2, &half, 2);
                            }
                        for (int b = 0; b < n; b++) {   // (weights at 12, joints at 16; the fifth's at 25 and 26; a pair's at 13 and 17, a lone joint at 19)
                            const uint8_t w = n == 2 ? pair[b] : n == 1 ? 255 : n == 4 && b == 1 ? 51 : four[b];
                            const uint16_t j = uint16_t(joint_of[b]);
                            gather[k][b] = w / 255.0f;
                            if (b == 4) q[25] = w, memcpy(q + 26, &j, 2);
                            else if (n == 2) q[13 + b] = w, q[17 + b] = uint8_t(j);
                            else if (n == 1) q[19] = uint8_t(j);
                            else if (way.joints[0] == NVN_FORMAT_RGBA16UI) q[12 + b] = w, memcpy(q + 16 + b * 2, &j, 2);
                            else q[12 + b] = w, q[16 + b] = uint8_t(j);
                        }
                    }
                    const uint16_t index[6] = {0, 1, 2, 0, 2, 3};
                    memcpy(at_ + 0x800, index, sizeof index);
                }
                rows[4] = rows[2];
                CHECK(s.r->settings_apply(&rows[4], &rows[4]) == 1);
                set_env("RX_VK_DLSS_DEBUG", "motion"), depth_minus_w = 1;
                const nvn_tex scene = texture(kPool + (44u << 20), 640, 360, NVN_FORMAT_R11G11B10F, ++serial);
                const nvn_tex depths[2] = {texture(kPool + (48u << 20), 640, 360, NVN_FORMAT_DEPTH32F, ++serial),
                                           texture(kPool + (50u << 20), 640, 360, NVN_FORMAT_DEPTH16, ++serial)};
                for (size_t k = 0; k < std::size(ways); k++) {
                    const Way& way = ways[k];
                    const uint64_t at_ = base + 0x20000 + k * 0x1000;
                    Commands c;
                    nvn_p_set_rt rt{};
                    rt.n = 1, rt.color[0] = &scene, rt.depth = &depths[way.depth == NVN_FORMAT_DEPTH16];
                    c.add(NOP_SET_RT, rt), c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {0, 0, 0, 1}});
                    c.add(NOP_CLEAR_DS, nvn_p_clear_ds{way.hidden ? 0.5f : 1.0f, 1, 0, 0});
                    c.add(NOP_VIEWPORTS, nvn_p_viewports{0, 1, {{0, 0, 640, 360}}}), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 640, 360});
                    c.add(NOP_DEPTH_RANGE, nvn_p_depth_range{0, 1});
                    const auto state = [&c](int kind, const auto& st) {
                        nvn_p_bind_state b{};
                        b.kind = kind, memcpy(b.bytes, &st, sizeof st);
                        c.add(NOP_BIND_STATE, b);
                    };
                    nvn_poly_st filled{};
                    filled.mode = NVN_POLYGON_MODE_FILL;
                    nvn_ds_st tested{};
                    tested.dt = 1, tested.dw = 1, tested.df = NVN_DEPTH_FUNC_LESS;
                    state(4, filled), state(5, tested), state(2, nvn_chmask_st{15});
                    const int n = way.weights[1] ? 5 : way.weights[0] == NVN_FORMAT_RGBA8 ? 4 : way.weights[0] ? 2 : 1;
                    const int formats[8] = {way.position, 0, 0, 0, way.weights[0], way.weights[1], way.joints[0], way.joints[1]};
                    const uint32_t offsets[8] = {0, 0, 0, 0, n == 2 ? 13u : 12u, 25, n == 2 ? 17u : n == 1 ? 19u : 16u, 26};
                    nvn_p_bind_vattr va{0, 8, {}};
                    for (int i_ = 0; i_ < 8; i_++) {
                        nvn_va_st one{};
                        one.fmt = uint32_t(formats[i_]), one.offset = offsets[i_];
                        memcpy(&va.st[i_], &one, 4);
                    }
                    nvn_p_bind_vbuf vb{};
                    vb.n = 1, vb.r[0].address = at_, vb.r[0].size = (kJunk + 4) * kStride;
                    c.add(NOP_BIND_VATTR, va), c.add(NOP_BIND_VSTREAM, nvn_p_bind_vstream{0, 1, {{kStride, 0}}}), c.add(NOP_BIND_VBUF, vb);
                    for (const auto& [index, from, bytes_] : {std::tuple{0, camera, uint64_t(sizeof block)}, {1, object, uint64_t(0x100)}, {3, palette, uint64_t(16 * 48)}}) {
                        nvn_p_bind_buf b{};
                        b.stage = 0, b.index = index, b.addr = from, b.size = bytes_;
                        c.add(NOP_BIND_UBO, b);
                    }
                    c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&drawn_with, 3});
                    c.add(NOP_DRAW_IDX, nvn_p_draw_idx{NVN_DRAW_PRIMITIVE_TRIANGLES, 1, 6, int(kJunk), 0, 1, at_ + 0x800});
                    c.add(NOP_BIND_PROGRAM, nvn_p_bind_program{&prog, 32});
                    c.add(NOP_BIND_TEX, t), c.add(NOP_BIND_IMG, i);
                    c.add(NOP_DISPATCH, nvn_p_dispatch{160, 90, 1, 0});
                    c.add(NOP_COPY_T2T, x);   // (the upscaled picture's first quarter: its middle is the quad's, its corner the picture's middle)
                    c.end();
                    const uint64_t moved = uint64_t(uintptr_t(c.bytes.data()));
                    const uint32_t depth_seen = way.hidden ? 64 : 143, want = way.hidden ? depth_seen << 16 : 64 | 16 << 8 | depth_seen << 16;
                    const uint32_t beside = way.hidden ? depth_seen << 16 : 255u << 16;
                    const auto near_by = [](uint32_t got, uint32_t wanted) {
                        for (int b = 0; b < 24; b += 8)
                            if (abs(int(got >> b & 255) - int(wanted >> b & 255)) > 6) return false;
                        return true;
                    };
                    bool ok = false;
                    for (int go = 0; go < 60 && (go < 16 || !ok); go++) {   // (the first time its pipelines are made on another thread)
                        const float step[2] = {go & 1 ? 16.0f / 640 : 0, go & 1 ? 8.0f / 360 : 0};   // (8 pixels, and 4)
                        float origin[3] = {step[0] / 4, step[1] / 4, 0}, all = 0, bones[16][12]{};
                        for (int b = 0; b < n; b++) all += gather[k][b] * float(b + 1);
                        for (auto& m3 : bones) m3[0] = m3[5] = m3[10] = 1, m3[3] = 9;   // (one no vertex uses: far off)
                        for (int b = 0; b < n; b++)
                            for (int a = 0; a < 2; a++) bones[joint_of[b]][a * 4 + 3] = step[a] * 0.75f * float(b + 1) / all;
                        memcpy(guest + object + 0x40, origin, sizeof origin), memcpy(guest + palette, bones, sizeof bones);
                        if (go >= 16) Sleep(20);
                        s.r->nvn_submit_q(&moved, 1, 1), s.r->nvn_present(&shown, crop);
                        NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                        ok = near_by(last_pixel[0], want) && near_by(last_pixel[1], beside);
                    }
                    printf("%sactor motion, %s: %08x at it, %08x beside it", ok ? "" : "FAILED: ", way.what, last_pixel[0], last_pixel[1]);
                    if (ok) printf("\n");
                    else printf(", not %06x and %06x\n", want, beside), failures++;
                }
                lx::modules::set_env(L"RX_VK_DLSS_DEBUG", nullptr), depth_minus_w = 0;
            }
            // HDR10 with it: the made frame goes through the same pass as the game's (the scene 0x40, 0xFF, 0, the HUD red)
            static LsSettings bright = rows[3];
            bright.hdr = 1, bright.hdr_paper_white = 200, bright.hdr_peak_brightness = 1000, bright.hdr_contrast = 100;
            tv = int(lx::dcomp::HdrScreen::on);
            CHECK(s.r->settings_apply(&bright, &bright) == 1);
            int was = 0;
            for (int go = 0; go < 4; go++) {
                was = presents;
                s.r->nvn_submit_q(&hud_handle, 1, 1);
                s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            }
            const uint32_t scene = expanded(0x40 / 255.0, 1, 0, 200, 1000), red_ = expanded(1, 0, 0, 200, 1000);
            const bool both = presents == was + 2 && near_(before_pixel[0], scene, 6) && near_(last_pixel[0], scene, 6) &&
                              near_(before_pixel[1], red_, 6) && near_(last_pixel[1], red_, 6);
            if (both) printf("frame generation in HDR10: a made frame %08x %08x, the game's %08x %08x\n", before_pixel[0], before_pixel[1], last_pixel[0], last_pixel[1]);
            else printf("FAILED: frame generation in HDR10: %d presents, the made frame shows %08x and %08x, the game's %08x and %08x, not %08x and %08x\n",
                        presents - was, before_pixel[0], before_pixel[1], last_pixel[0], last_pixel[1], scene, red_), failures++;
            // and a mod's output effect under that pass, over both frames
            list_effects({colour_vision(31, correct, 2)});
            for (int go = 0; go < 3; go++) {
                s.r->nvn_submit_q(&hud_handle, 1, 1);
                s.r->nvn_present(&shown, crop);
                NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            }
            const uint32_t filtered = expanded((corrected & 255) / 255.0, (corrected >> 8 & 255) / 255.0, (corrected >> 16 & 255) / 255.0, 200, 1000);
            if (near_(before_pixel[0], filtered, 2) && near_(last_pixel[0], filtered, 2) && !near_(filtered, scene, 20))
                printf("output effects in HDR10: over a made frame %08x, over the game's %08x\n", before_pixel[0], last_pixel[0]);
            else printf("FAILED: output effects in HDR10: over a made frame %08x, over the game's %08x, not %08x (without them %08x)\n", before_pixel[0], last_pixel[0], filtered, scene), failures++;
            // a screenshot then is the picture under that pass: SDR, with the effects in it
            {
                static std::atomic<int> shot_written;
                shot_written = 0;
                char folder[MAX_PATH]{};
                GetTempPathA(MAX_PATH, folder);
                const std::string file = std::string(folder) + "longshot_test_hdr_shot_" + std::to_string(GetCurrentProcessId()) + ".png";
                CHECK(s.r->shot_full(file.c_str(), [](void*, int64_t, int ok) { shot_written = ok ? 1 : -1; }, nullptr) == 1);
                for (int go = 0; go < 400 && !shot_written; go++) {
                    s.r->nvn_submit_q(&hud_handle, 1, 1);
                    s.r->nvn_present(&shown, crop);
                    NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
                    Sleep(go ? 5 : 0);
                }
                std::vector<uint8_t> b(3 << 20);
                if (FILE* const f = fopen(file.c_str(), "rb")) b.resize(fread(b.data(), 1, b.size(), f)), fclose(f), DeleteFileA(file.c_str());
                else b.clear();
                const uint32_t at = png_pixel(b, 640, 360);
                bool right = shot_written == 1;
                for (int c = 0; c < 24; c += 8) right &= abs(int(at >> c & 255) - int(corrected >> c & 255)) <= 2;
                printf("%soutput effects in HDR10: a screenshot %06x, the effects' SDR picture %06x\n", right ? "" : "FAILED: ", at, corrected & 0xFFFFFF);
                failures += !right;
            }
            list_effects({});
            CHECK(s.r->settings_apply(&rows[3], &rows[3]) == 1);
        }
    }
    // the HDR row: the picture SDR until the TV is in its HDR10 mode, then Expanded with the overlays at the paper white, and SDR again
    // for a TV that leaves it, a swapchain that refuses the colours (asked once, until the row was Off) and the row's Off
    {
        using Tv = lx::dcomp::HdrScreen;
        static LsSettings rows[8]{};   // (read for the rest of the run)
        int k = 0;
        const nvn_tex t = texture(kPool, 1280, 720, NVN_FORMAT_RGBA8, ++serial);
        const auto row = [&](int hdr, int white, int peak) {
            LsSettings& now = rows[k++];
            now.size = sizeof now, now.layout = LS_SETTINGS_LAYOUT, now.hdr = hdr;
            now.hdr_paper_white = white, now.hdr_peak_brightness = peak, now.hdr_contrast = 100;
            CHECK(s.r->settings_apply(&now, &now) == 1);
        };
        // a frame cleared to a colour (0 to 255 each). hdr: what it must be shown as; why: the status's line
        const auto frame = [&](const char* what, int r_, int g_, int b_, bool hdr, int white, int peak, int why) {
            Commands c;
            nvn_p_set_rt rt{};
            rt.n = 1, rt.color[0] = &t;
            c.add(NOP_SET_RT, rt), c.add(NOP_SCISSOR, nvn_p_scissor{0, 0, 0, 0});   // (all of it: a clear keeps to the scissor)
            c.add(NOP_CLEAR_COLOR, nvn_p_clear_color{0, 15, {r_ / 255.0f, g_ / 255.0f, b_ / 255.0f, 1.0f}});
            c.end();
            const uint64_t handle = uint64_t(uintptr_t(c.bytes.data()));
            s.r->nvn_submit_q(&handle, 1, 1);
            const int crop[4] = {0, 0, 1280, 720};
            s.r->nvn_present(&t, crop);
            NEED(s.r->nvn_wait(s.r->nvn_fence(), 30'000'000'000ull));
            const uint32_t sdr = uint32_t(r_) | uint32_t(g_) << 8 | uint32_t(b_) << 16 | 0xFF000000u;
            const uint32_t want = hdr ? expanded(r_ / 255.0, g_ / 255.0, b_ / 255.0, white, peak) : sdr;
            const uint32_t over = uint32_t(pq(0.5 * white) * 1023 + 0.5), grey = over | over << 10 | over << 20;
            const bool middle = hdr ? near_(last_pixel[0], want, 1) : last_pixel[0] == want;
            // (the overlays' colours have 8 bits a channel, some 4 of 1023 here)
            const bool corner = !menu ? last_pixel[1] == last_pixel[0] : hdr ? near_(last_pixel[1], grey, 5) : abs(int(last_pixel[1] & 255) - 188) <= 1;
            LsRendererStatus st{};
            const bool told = s.r->renderer_status(&st) == 1 && st.hdr_sdr_why == why && !st.hdr_native && !!(st.render_state & HOS_RENDER_HDR) == hdr;
            const bool format = last_desc.Format == (hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM) &&
                                colours == (hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            if (middle && corner && told && format) printf("HDR10: %s: %08x %08x\n", what, last_pixel[0], last_pixel[1]);
            else printf("FAILED: HDR10: %s: %08x and %08x, not %08x and (the overlay's) %08x; the swapchain's format %d, colours %d; the status %s (%d)\n", what,
                        last_pixel[0], last_pixel[1], want, grey, int(last_desc.Format), int(colours), told ? "right" : "wrong", st.hdr_sdr_why), failures++;
        };
        tv = int(Tv::offered);
        row(0, 200, 1000);
        frame("the row Off", 255, 255, 255, false, 200, 1000, 0);
        CHECK(tv_wanted == 0);
        const int asked_before = colours_asked;
        row(1, 200, 1000), tv = int(Tv::asked);
        frame("the TV asked", 255, 255, 255, false, 200, 1000, 0);
        CHECK(tv_wanted == 1 && colours_asked == asked_before);
        LsCapabilities caps{};
        CHECK(s.r->capabilities(&caps) == 1 && (caps.has & LS_CAP_HDR));
        tv = int(Tv::on);
        frame("white", 255, 255, 255, true, 200, 1000, 0);
        frame("mid grey", 128, 128, 128, true, 200, 1000, 0);
        frame("red", 255, 0, 0, true, 200, 1000, 0);
        frame("black", 0, 0, 0, true, 200, 1000, 0);
        row(1, 100, 600);
        frame("white at 100 and 600 nits", 255, 255, 255, true, 100, 600, 0);
        menu = 1, frame("an overlay", 128, 128, 128, true, 100, 600, 0);
        menu = 2, frame("an overlay's gradient", 128, 128, 128, true, 100, 600, 0);
        tv = int(Tv::refused);
        menu = 1, frame("an overlay, the TV out of it", 128, 128, 128, false, 100, 600, 4);
        menu = 0, tv = int(Tv::on), colours_refused = true;
        frame("the colours refused", 255, 255, 255, false, 100, 600, 4);
        colours_refused = false;
        const int asked_then = colours_asked;
        frame("not asked again", 255, 255, 255, false, 100, 600, 4);
        CHECK(colours_asked == asked_then && tv_wanted == 0);
        row(0, 100, 600);
        frame("the row Off again", 255, 255, 255, false, 100, 600, 0);
        row(2, 100, 600);
        frame("Native, shown as Expanded", 255, 255, 255, true, 100, 600, 0);
        row(0, 100, 600);
        frame("and Off", 255, 255, 255, false, 100, 600, 0);
        tv = int(Tv::none), frame("a TV without it", 255, 255, 255, false, 100, 600, 0);
        CHECK(s.r->capabilities(&caps) == 1 && !(caps.has & LS_CAP_HDR));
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

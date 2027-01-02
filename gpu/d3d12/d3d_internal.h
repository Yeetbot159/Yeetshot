// (longshot) The Direct3D 12 back end (longshot_d3d12.dll): what its files share. The plan is docs/d3d12.md. The seam is
// gpu/vk/vk_api.h, the table the Vulkan back end fills too: host/rx_backend.c loads this DLL in its place with RX_D3D12=1.
//
// The first milestone (docs/d3d12.md, section 10, M1): a device, the swapchain, the op stream's CPU-visible operations, clears and
// presents. Nothing is drawn yet: the game boots on what the CPU can see, and the window shows the presented texture's clears.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>   // (Microsoft's DirectX-Headers, with the build tools: gpu/d3d12/build.py puts it before llvm-mingw's)
#include <dxgi1_6.h>
#include <dxguids/dxguids.h>   // (the D3D12 interfaces' IDs for MinGW's __uuidof)

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "d3d_astc_room.h"
#include "d3d_buffer_copy.h"
#include "../vk/vk_api.h"
#include "d3d_drawn_back.h"
#include "d3d_feed_copy.h"
#include "d3d_light_whole.h"

namespace d3d {

/// The separate Direct3D 12 renderer for 16-lane adapters. RX_D3D12_WAVE16=1 (or
/// HOS_RENDERER=d3d12-wave16) turns it on; the stock D3D12 back end still refuses such an
/// adapter and the host falls back to Vulkan. Ignored on wider adapters.
inline bool wave16_renderer_selected() {
    static const bool selected = [] {
        const char* e = getenv("RX_D3D12_WAVE16");
        if (e && e[0] && e[0] != '0') return true;
        const char* r = getenv("HOS_RENDERER");
        return r && (!strcmp(r, "d3d12-wave16") || !strcmp(r, "wave16"));
    }();
    return selected;
}

extern const MkwVkHost* host;

// (MinGW: Microsoft's headers declare a method that returns a struct with the result's address as its parameter, as the
// Windows ABI passes it, where MSVC's return the struct)
inline D3D12_CPU_DESCRIPTOR_HANDLE cpu_start(ID3D12DescriptorHeap* h) {
#if defined(_MSC_VER) || !defined(_WIN32)
    return h->GetCPUDescriptorHandleForHeapStart();
#else
    D3D12_CPU_DESCRIPTOR_HANDLE r;
    return *h->GetCPUDescriptorHandleForHeapStart(&r);
#endif
}
inline D3D12_GPU_DESCRIPTOR_HANDLE gpu_start(ID3D12DescriptorHeap* h) {
#if defined(_MSC_VER) || !defined(_WIN32)
    return h->GetGPUDescriptorHandleForHeapStart();
#else
    D3D12_GPU_DESCRIPTOR_HANDLE r;
    return *h->GetGPUDescriptorHandleForHeapStart(&r);
#endif
}
inline D3D12_RESOURCE_DESC desc_of(ID3D12Resource* res) {
#if defined(_MSC_VER) || !defined(_WIN32)
    return res->GetDesc();
#else
    D3D12_RESOURCE_DESC r;
    return *res->GetDesc(&r);
#endif
}

void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void log_long(const std::string& text);   // logf of a line longer than the host keeps: in pieces
bool env_on(const char* name);           // set, and not "0"
int env_int(const char* name, int otherwise);
/// env_int with RX_D3D12_LEAN_MEMORY's small-machine budget for `name` when the switch itself is unset (`otherwise` is what
/// the caller would use; -1 asks for "not set", which the lean mode answers, so pass -1 where the switch's own default lives
/// in another expression, as the texture budget's does)
int env_int_lean(const char* name, int otherwise);
// The calling thread named "mkw_vk d3d12 <what>": the host's samplers (HOS_SAMPLE_ALL, HOS_SLOW_FRAMES, host/mkw_glue.c) take
// the renderer's threads by the Vulkan back end's prefix, and leave a thread without it out
void thread_named(const wchar_t* what);
/// (d3d_replay.cpp, at a thread's start) RX_D3D12_REPLAY_PRIORITY: the watcher's, the retire thread's and the recorder's priority
/// and cores, logged
void replay_thread_priority(const char* what);
std::string narrow(const wchar_t* text);  // UTF-16 to UTF-8
std::wstring widen(const char* text);     // UTF-8 to UTF-16

// (d3d_device.cpp DllMain: set in the DLL's DLL_PROCESS_DETACH when the process ends, before the static destructors run.
// Longshot leaves through ExitProcess, and a global's release in DXGI then raised exception 0x87a: a crash at each quit.
// Windows' rule for that detach: no clean-up, the process's end frees it all. tests/test_d3d12_exit_release.py)
inline bool process_ending = false;

// A COM reference: released when it goes (not once the process ends: process_ending)
template <class T>
struct Ref {
    T* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    ~Ref() {
        if (!process_ending) reset();
    }
    void reset() {
        if (p) p->Release(), p = nullptr;
    }
    T** put() {
        reset();
        return &p;
    }
    void** put_void() { return reinterpret_cast<void**>(put()); }
    T* operator->() const { return p; }
    T* get() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// ---- d3d_device.cpp: the adapter, the device, its queue and command lists. Everything but gpu_wait and the fields marked
//      otherwise is used under the replay lock (d3d_replay.cpp) ----
struct Device {
    Ref<IDXGIFactory6> factory;
    Ref<IDXGIAdapter1> adapter;
    Ref<ID3D12Device> dev;
    Ref<ID3D12Device10> dev10;   // (caps.relaxed_casting) CreateCommittedResource3: render targets castable to other formats
    Ref<ID3D12CommandQueue> queue;
    Ref<ID3D12Fence> fence;      // the queue's timeline: each execution signals the next value
    Ref<ID3D12InfoQueue> info;   // (RX_D3D12_DEBUG) the debug layer's messages
    uint64_t signaled = 0;       // the last value signaled on the queue
    std::string name;            // the adapter's name, UTF-8
    std::string driver;          // the user-mode driver's version, a.b.c.d
    uint32_t vendor = 0, device_id = 0;
    bool tearing = false;               // DXGI_FEATURE_PRESENT_ALLOW_TEARING
    std::atomic<bool> lost{false};      // (any thread) the device was removed: nothing more goes to the GPU
    // What the shaders' translation and the draws may use (device_create, from CheckFeatureSupport)
    struct Caps {
        uint32_t shader_model_minor = 0;   // 6.<this>
        bool heap_indexed = false;         // shader model 6.6: shaders index the view heap itself (else d3d_pointer_table.h)
        int binding_tier = 0;              // D3D12_RESOURCE_BINDING_TIER
        bool fp64 = false, fp16 = false, int64 = false, int64_atomics = false;
        bool typed_loads = false;          // TypedUAVLoadAdditionalFormats: a storage image read in more than the 32-bit formats
        bool vp_rt_index_any = false;      // SV_ViewportArrayIndex / SV_RenderTargetArrayIndex from any stage
        uint32_t wave_min = 0, wave_max = 0;
        bool relaxed_casting = false;      // RelaxedFormatCastingSupported, with ID3D12Device10: castable render targets (target_for)
        bool write_immediate = false;      // WriteBufferImmediate on a direct list (OPTIONS3): a driver may do without it
        bool mesh_shaders = false;         // MeshShaderTier 1 and shader model 6.5 (Auto (this PC)'s hardware, d3d_menu_stubs.cpp)
        int vrs_tier = 0;                  // VariableShadingRateTier (OPTIONS6), for the start-up log
        bool vrs_4x = false;               // AdditionalShadingRatesSupported: 2x4, 4x2 and 4x4 as well
    } caps;
};
extern Device dev;
bool device_create();                   // (mkwvk_init) false when there is no usable D3D12 device
ID3D12GraphicsCommandList* cmd();       // the open command list (one is opened when none is); null once the device is lost
ID3D12GraphicsCommandList* cmd_open();  // the open command list, null when none is open (none is opened)
/// The open command list itself, for another library to record on (Intel's XeSS): cmd's, the recorder settled first when it
/// takes the list (RX_D3D12_RECORDER, d3d_recorder.h), which goes on after it
ID3D12GraphicsCommandList* cmd_direct();
uint64_t cmd_flush();                   // the open list executed, if any: the timeline value that ends all work so far
int64_t submit_ns();                    // (any thread) the time in ExecuteCommandLists so far: the FPS counter's Submits
/// (any thread) The GPU's time in the command lists timed so far, ns: a timestamp at each list's start and end while the FPS
/// counter's Breakdown shows (vk_fps.h), read once the GPU is past the list (its GPU time)
int64_t gpu_time_total();
/// (replay_mu; d3d_draw.cpp, docs/d3d12.md section 7.2) Mesh draws waiting to be recorded together: cmd, cmd_open and cmd_flush
/// record them first, so that nothing that comes after them in the stream comes before them on a list
extern bool mesh_batch_pending;
void mesh_batch_emit();
/// (cmd_flush, replay_mu) the open list ends: the bounce's live copies go back to their pools on it (d3d_draw.cpp)
void draws_list_closing(ID3D12GraphicsCommandList* l);
/// The game's occlusion queries (d3d_occlusion.cpp; RX_D3D12_OCC_QUERIES, off unless set). replay_mu, but for occ_sum. Around a draw the
/// replay makes: occ_ask before it, for its queue's run, and occ_asked after it. In the draw, around its one draw call:
/// occ_draw_begin, whether it has a query, and then occ_draw_end
struct OccRun;
bool occ_on();
void occ_ask(OccRun& run, bool colour, bool depth);   // (depth: what it is tested against is the game's)
void occ_asked();
bool occ_draw_begin(ID3D12GraphicsCommandList* l);
void occ_draw_end(ID3D12GraphicsCommandList* l);
void occ_list_closing(ID3D12GraphicsCommandList* l, uint64_t value);   // (cmd_flush) the list ends, as timeline value `value`
bool occ_sum(uint64_t first, uint64_t n, uint64_t* out);   // (any thread, the GPU past them) the counts together; false: not known
/// (any thread) Until the GPU passed value: a wait the FPS counter's Breakdown takes as the GPU's (vk_fps.h; in a game's fence
/// wait, its kind). slot: a wait for ring space, which its caller times into kWorkRingWait and the counter takes from there
/// (d3d_menu_stubs.cpp slot_wait_ns): not timed here, or it would count twice
void gpu_wait(uint64_t value, bool slot = false);
void ends_said();   // (d3d_api.cpp; d3d_ends.h) What ends the app past every handler says so in the log
bool translator_found();   // (d3d_api.cpp) Mesa's spirv_to_dxil.dll loads: without it nothing is translated
bool device_there();   // (any thread) whether the device is there still, by its own word: dev.lost comes with the first failure device_ok sees
bool device_ok(HRESULT hr, const char* what);   // false and logged on a failure; a removed device says why (DRED)
void rings_flushed(uint64_t value);     // (d3d_draw.cpp; cmd_flush) the open list went to the GPU as value: what it took is freed then
/// (d3d_draw.cpp, replay_mu) a copy or a resolve was recorded on the open list: the next draw begins a list of its own
/// (copy_split, docs/d3d12.md section 6)
void list_copied();
/// (d3d_draw.cpp) n bytes of the upload ring, aligned: where the CPU writes them, the ring's buffer and their offset in it; null when
/// it has no room. Taking may send the open list to the GPU (cmd() opens another)
/// (replay_mu, d3d_draw.cpp) The game's buffer copy or clear recorded on the open list, in the stream's order; false: nothing was done, and it
/// is the CPU's, late
bool buffer_copy_gpu(uint64_t dst, uint64_t src, uint64_t n);
bool buffer_clear_gpu(uint64_t dst, uint64_t n, uint32_t value);
uint8_t* ring_upload(uint64_t n, uint64_t align, ID3D12Resource** buffer, uint64_t* offset);
/// (d3d_draw.cpp) One level of a run of a texture's layers the GPU's ASTC decoder writes (astc_decode)
struct AstcLevel {
    uint32_t level = 0;     // the texture's level
    uint64_t offset = 0;    // its blocks' first byte from the run's start: in its first layer (a multiple of 16)
    uint32_t groups[2]{};   // its blocks in groups of 8 x 8: the dispatch's x and y
    /// the decoder's push block (gpu/vk/vk_texture.cpp AstcPush): the block's texels across and down, the bytes from a layer
    /// to the next, a row of GOB blocks' bytes, x_shift, the block height (log2 GOBs) and its mask, the Switch 2's tiling,
    /// the level's blocks across and down (the decoder leaves the blocks past them alone), and 1 for an sRGB format (the
    /// decoder's sRGB mode: endpoints widened as (v << 8) | 0x80, not v * 257)
    uint32_t push[11]{};
};
/// (d3d_draw.cpp, replay_mu) Whether ASTC textures are decoded on the GPU: the decoder translated, its pipeline and buffer
/// made, at the first call. RX_D3D12_ASTC_CPU=1: no, they are decoded on the CPU (docs/d3d12.md section 8.3)
bool astc_gpu_ready();
bool astc_room(uint64_t bytes);
/// (d3d_draw.cpp, replay_mu) `bytes` of ASTC blocks (kAstcRunBytes at most) at `offset` of the upload ring's `buf`: a run of
/// `layers` layers of a texture's storage as the game laid it out, decoded into those layers of res from `layer0`, each of
/// `levels` (res is RGBA8, made with unordered access, in UNORDERED_ACCESS). false: no decoder, or no views. Taking views may
/// send the open list to the GPU
bool astc_decode(ID3D12Resource* res, ID3D12Resource* buf, uint64_t offset, uint64_t bytes, uint32_t layer0, uint32_t layers,
                 const std::vector<AstcLevel>& levels);
/// (d3d_draw.cpp) A compute shader of the back end's own: the Vulkan back end's SPIR-V, translated once (builtin_program)
struct BuiltinPass;
/// (d3d_draw.cpp, replay_mu) spv translated and its pipeline made, the first time: null when it does not translate or its registers
/// are not `srvs` sampled textures (each with its sampler) and `uavs` storage images, with no constant buffer (logged once)
BuiltinPass* builtin_pass(const char* name, const uint32_t* spv, size_t words, uint32_t srvs, uint32_t uavs);
/// (d3d_draw.cpp, replay_mu) One dispatch of b on the open list: views(at) makes its views, its textures' at at[0..srvs) and its
/// images' at at[srvs..srvs + uavs), in register order (false: refused, nothing recorded); samplers, its textures' samplers in
/// the same order; push, its push constants (at most the root's 24 words); groups gx x gy. Its stores are made visible after it
/// (a UAV barrier). Taking the views may send the open list to the GPU: cmd() is another list after it. false: not recorded
bool builtin_dispatch(BuiltinPass* b, const std::function<bool(const D3D12_CPU_DESCRIPTOR_HANDLE* at)>& views,
                      const D3D12_SAMPLER_DESC* samplers, const void* push, uint32_t push_bytes, uint32_t gx, uint32_t gy,
                      const void* const* constants = nullptr, const uint32_t* constant_bytes = nullptr, uint32_t gz = 1);
/// (d3d_draw.cpp, any thread) A pass with constant buffers and samplers of their own, as AMD's: made here and now, for its caller to
/// keep; null when it cannot be. builtin_dispatch draws it, given what is in its constant buffers
BuiltinPass* builtin_make(const char* name, const uint32_t* spv, size_t words, uint32_t cbvs, uint32_t srvs, uint32_t uavs,
                          uint32_t samplers);
/// (replay_mu) With RX_D3D12_PASS_SYNC=1, what was just recorded named in the log and waited for
void pass_step(const char* what);
/// (d3d_draw.cpp, replay_mu) Another library recorded on the open list (Intel's XeSS: its own descriptor heaps, root signature and
/// pipelines): what the back end keeps of what is set on the list is forgotten, the next draw or dispatch sets all of it again
void list_state_lost();

// ---- d3d_diag.cpp: the debug layer, DRED, names, the passes' markers and GPU times, the capture tools (docs/d3d12-tools.md).
//      Each is off unless a switch asks for it, but DRED and names ----
int debug_level();                      // RX_D3D12_DEBUG: 0 off, 1 the debug layer, 2 with GPU-based validation
void diag_before_device();              // (device_create) the capture tools, the debug layer and DRED's settings, before the device
void diag_device_made();                // (device_create) the info queue, the markers' and timers' switches, the queue's names
void dred_report();                     // (device_ok) a removed device: what DRED kept of the GPU's last work
/// (dred_report: a page fault's address) a buffer of the back end's by its GPU addresses [lo, hi), and what it is
struct VaSpan {
    uint64_t lo, hi;
    std::string what;
};
void draw_spans(std::vector<VaSpan>& out);   // (d3d_draw.cpp) its rings and buffers
void pool_spans(std::vector<VaSpan>& out);   // (d3d_memory.cpp) the pools opened in place, the retired ones too until they close
void debug_messages();                  // (RX_D3D12_DEBUG without the info queue's callback) the stored messages into the log
void name_object(ID3D12Object* o, const char* fmt, ...) __attribute__((format(printf, 2, 3)));   // its debug name, UTF-8
/// The replay's passes (gpu/vk's render passes, as near as D3D12 has them): draws to one set of targets, then dispatches, copies,
/// the present's copy. Each is a PIX event when markers are on, and timed with RX_D3D12_GPU_TIMES
enum class Pass : uint8_t { none, draws, dispatches, copies, present };
extern int markers;                     // RX_D3D12_MARKERS: 0 none, 1 the passes, 2 each draw and dispatch as well, 3 with what
                                        // each draw binds (the draw log's text, kept for a removed device's report)
extern uint64_t marks_key;              // RX_D3D12_MARKERS=3:<program key>: what that program's draws alone bind (0: every draw's)
extern bool pass_tracking;              // markers or GPU times are on: the replay says where its passes begin
struct Attachment;
void diag_draws(const Attachment color[8], const Attachment& depth);   // (replay_mu) draws or clears to these targets follow
void diag_pass(Pass kind);              // (replay_mu) work of this kind follows (not draws, nor dispatches)
/// (replay_mu) a dispatch of this program follows on the open list: its own pass, so that the GPU times split by program
void diag_dispatch(const char* what, uint64_t key);
/// (replay_mu) work of its own in the middle of a pass (the bounce's copies): its own pass, named `what` (all programs' summed),
/// until diag_aside_end begins the interrupted pass again. false: none begun (no pass tracking, or an aside open already)
bool diag_aside(const char* what);
void diag_aside_end();
/// (replay_mu; RX_D3D12_GPU_TIMES=<presents>,draws) a draw of this program was recorded on the open list, its geometry copied or
/// read where it is, and `sysmem` of its reads (geometry or storage buffers) left in the pools in system memory: timed alone
void diag_draw_done(ID3D12GraphicsCommandList* l, uint64_t key, bool copied, int64_t sysmem);
/// (replay_mu; RX_D3D12_GPU_TIMES=<presents>,draws) a step of a mesh batch was recorded on the open list, in its aside (`step`:
/// what, `key`: the member's program, 0 for the batch's copies): timed alone, from the step before it
void diag_mesh_step(ID3D12GraphicsCommandList* l, uint64_t key, const char* step);
/// (replay_mu) n barriers recorded, of a kind: counted for the replay's 5 s line (rings_line), to tell how many a frame takes
enum BarrierKind { kBarrierBuffer, kBarrierGeoStorage, kBarrierTexture, kBarrierGameUav, kBarrierUav, kBarrierKinds };
void count_barriers(BarrierKind kind, int64_t n);
/// (replay_mu, markers 2) a marker on the open list; detail: more of it for the report alone (markers 3), not in the marker
void diag_mark(const char* text, const std::string* detail = nullptr);
void diag_list_opened(ID3D12GraphicsCommandList* l);                    // (cmd) the open pass goes on in a new list
void diag_list_named(ID3D12GraphicsCommandList* l, const char* name);   // (cmd) a list made, and its name (its marks' key in a report)
void diag_list_closing(ID3D12GraphicsCommandList* l, uint64_t value);   // (cmd_flush) the list ends, as timeline value `value`
/// (the recorder's thread, RX_D3D12_RECORDER; RX_D3D12_GPU_TIMES) list `value`'s ExecuteCommandLists is made now: its submit
/// in the idle report
void diag_list_executing(uint64_t value);
/// (replay_mu; RX_D3D12_GPU_TIMES) a queue was stopped at a wait from `from` to `to` (diag_clock's): the GPU's idle while one was
/// is told apart in the idle line
void diag_stopped(int64_t from, int64_t to);
void diag_replay_ran(int64_t from, int64_t to);   // (replay_mu; RX_D3D12_GPU_TIMES) the replay ran a queue's work from..to
int64_t diag_clock();   // (RX_D3D12_GPU_TIMES: the CPU's counter now; 0 without the timers)
/// (replay_mu, after each present) the frame ended: the GPU times read and reported, the draw log's frame's captures begun or ended
void diag_present(int64_t number, int64_t logged);
/// (d3d_memory.cpp open_pool) RenderDoc is in the process: the pools opened in place stay mapped, so that its capture takes what
/// the game's CPU writes into them during the frame (docs/d3d12-tools.md section 6)
bool diag_maps_pools();

// Render target and depth views, in CPU-only descriptor heaps
struct ViewHeap {
    Ref<ID3D12DescriptorHeap> heap;
    UINT step = 0, count = 0, next = 0;
    std::vector<UINT> free_slots;
    uint64_t changes = 0;   // (views given out: a slot given back and taken again holds another view; bind_targets)
    bool create(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT n);
    bool alloc(D3D12_CPU_DESCRIPTOR_HANDLE* out);
    void release(D3D12_CPU_DESCRIPTOR_HANDLE h);
};
extern ViewHeap rtv_heap, dsv_heap;

// ---- d3d_texture.cpp: render targets, sampled textures, and the CPU's texel copies ----
/// (make_srv) The SRVs made of a render target's or a texture's resource, by the view each was made for: kept in a CPU-only heap,
/// and copied from there when the same view comes again
struct SrvCache {
    struct Entry {
        DXGI_FORMAT format;
        UINT map;
        D3D12_SRV_DIMENSION dim;
        uint32_t levels;   // (the game's view's first level and count, ~0u where it set none)
        uint64_t layers;   // (its first layer and count, ~0ull where it set none)
        uint32_t round;    // (the CPU-only heap's when made: once it went round, the slot is another's)
        D3D12_CPU_DESCRIPTOR_HANDLE at;
    };
    std::vector<Entry> e;
    uint32_t next = 0;   // (the entry the next one made takes, once there are as many as are kept)
};
/// A 2D texture of one layer of an array, or of a 3D texture's first slice, for a shader that samples it as a plain 2D texture, or a
/// cube of six later layers for one that samples it as a plain cube: D3D12 has no such view of any of them (the Vulkan back end makes one, gpu/vk/vk_texture.cpp). Its texels are copied when it is sampled
/// after a write (d3d_texture.cpp flat_srv)
struct FlatCopy {
    Ref<ID3D12Resource> res;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    uint32_t w = 0, h = 0, layer = 0, layers = 1;
    const ID3D12Resource* of = nullptr;   // (what it was copied from, and at which of its writes)
    uint64_t at = 0;
    SrvCache srvs;
};
struct IntImage;   // (d3d_int_image.h)
struct IntImageGone { void operator()(IntImage* x) const; };
extern uint64_t ops_done;   // (replay_mu) the op stream's ops replayed: which one something was bound for
struct Target {
    uint64_t gpu = 0;
    nvn_texdesc d{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;   // (the views'; the resource is of its typeless family)
    bool depth = false, stencil = false;
    Ref<ID3D12Resource> res;
    D3D12_RESOURCE_DESC asked{};   // (what its resource was asked to be: the key of the pool its resource goes to, target_free)
    uint32_t levels = 1;   // the resource's: the texture's, which views draw into one at a time (a mip chain made by draws)
    // each level's state (all its layers'): a level drawn while the one before it is sampled, as a chain of mips is made
    std::vector<D3D12_RESOURCE_STATES> level_states;
    D3D12_CPU_DESCRIPTOR_HANDLE view{};   // RTV or DSV of the whole first level
    uint64_t used = 0;                    // a use count: the newest at an address is the one a present takes
    bool drawn = false;                   // a draw or a shader's store wrote it (else it was only cleared: the CPU's writes into it are taken)
    bool uav = false;                     // made with unordered access (colour, one sample, a format with typed UAVs): a storage image
    bool castable = false;                // (caps.relaxed_casting) also viewed as R32_UINT (R11G11B10F: and R9G9B9E5): target_for
    bool e5 = false;                      // its texels are RGB9E5 bits a shader stored as integers (texture_uav): sampled as RGB9E5
    uint32_t upload_gen = 0;              // (the memory generation the CPU's writes were last taken at)
    int64_t first_present = -1;           // (the presents counted when a draw or the game's clear first wrote it; -1: none yet)
    bool habit = false;                   // (made again for every frame: d3d_target_habit.h)
    uint64_t bytes = 0;                   // (its VRAM)
    uint64_t size = 0;                    // (its storage's bytes in guest memory: the texture's layout's)
    float scale_x = 1.0f, scale_y = 1.0f; // (RX_D3D12_MAX_RT_DIM: physical / logical)
    uint32_t phys_w = 0, phys_h = 0;
    uint64_t used_present = 0;            // (the presents counted when it was last bound, drawn into, cleared, presented, stored to or sampled)
    uint64_t written_present = 0;         // (the presents counted when a draw, a clear, a store or a copy last wrote it)
    DrawnSpan span;                       // (the same, as its write-back into the game's memory goes by it: target_drew)
    uint32_t span_gen = 0;                // (and the memory generation then: what the CPU wrote since stays)
    uint64_t layer_size = 0;              // (from an array's layer to the next in its storage)
    int64_t released_present = -1;        // (the presents counted when the game finalized its texture, targets_pressure; -1: not)
    std::vector<std::pair<uint64_t, D3D12_CPU_DESCRIPTOR_HANDLE>> views;   // (target_view's others, by format and layers)
    std::vector<std::pair<SIZE_T, D3D12_CPU_DESCRIPTOR_HANDLE>> read_only;  // (a depth target's read-only DSVs, by the view each twins)
    SrvCache srvs;                        // (its SRVs made so far)
    // (no caps.relaxed_casting) what shaders store to it as 32-bit integers: held there, newer than res while ints_new, and taken
    // into res by the first use of it after the op that stores (target_level_state)
    std::unique_ptr<IntImage, IntImageGone> ints;
    bool ints_new = false;
    uint64_t ints_op = 0;                 // (ops_done as it was bound)
    uint64_t writes = 0;                  // (what draws, clears, stores, copies and uploads wrote it: FlatCopy::at)
    FeedCopies feed;   // (texture_srv: which writes its copy for a draw that samples it as it writes it is of)
    std::vector<std::unique_ptr<FlatCopy>> flats;
    uint32_t block_levels = 0;            // (the blocks of a compressed texture, a texel each: a bit a level drawn, attachment_for)
    uint64_t blocks_taken = 0;            // (its writes when they were last copied into that texture)
};
DXGI_FORMAT dxgi_format(int nvn_format, bool* depth, bool* stencil);
Target* target_for(const nvn_tex* t);   // the render target for a texture, made (cleared to 0) on first use; null: none
Target* target_held(const nvn_tex* t);  // (replay_mu) the one that holds a texture's texels now, none made; null: none
/// (replay_mu) A draw or a clear of the game's writes t: the present it first did kept (Target::first_present; the Vulkan back
/// end's texture_rendered), and the presents counted as its last use and write (Target::used_present, written_present)
void target_rendered(Target* t);
/// A render target as a draw or a clear binds it: through the game's view of it (gpu/vk/vk_draw.cpp targets)
struct Attachment {
    Target* t = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE view{};        // RTV or DSV
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;  // the view's
    uint32_t level = 0;                        // the level it draws into
    uint32_t first_layer = 0, layers = 0;      // its array slices
};
/// (replay_mu) The game's clear of a texture's region: of the layers or slices it names alone (gpu/vk/vk_xfer.cpp clear_tex)
void clear_texture(const nvn_p_clear_tex& c);
/// (replay_mu) The game's clear of some color channels (mask, 1 to 14) of a bound target, in r: a triangle that writes those alone.
/// false: not made (its shaders or pipeline are not there, or no list)
bool clear_color_masked(const Attachment& a, int mask, const float rgba[4], const D3D12_RECT& r);
/// (replay_mu) The game cleared a whole depth target to this: what a missing one is read as (d3d_depth_far.h)
void depth_cleared(float depth);
/// (replay_mu; d3d_light_whole.h) The image t is there, as one the light may be multiplied by; none: another kind
LightImage light_image(const nvn_tex* t);
/// (replay_mu) A storage image was to be written and was not. The game's ambient occlusion, and none there from before: it reads as whole
void light_unmade(const nvn_tex* t);
/// (replay_mu) The game's clear of a colour target there is none of
void light_cleared(const LightImage& i, const float rgba[4]);
/// (replay_mu) Whether there was no room for a render target in the last pictures (d3d_depth_far.h refused_lately)
bool targets_refused_lately();
/// The view of a render target for an NVN view of it: another format of its family (an sRGB view of a UNORM target encodes what
/// is drawn), some of its layers, or another level; its own, the whole first level, for none. Each other view is made once
Attachment target_view(Target* t, const nvn_view* v);
/// (replay_mu) What a pass draws into for a texture and the game's view of it: target_view of its render target; the blocks of a
/// compressed one through a raw integer view have a target of their own (d3d_block_target.h)
Attachment attachment_for(const nvn_tex* t, const nvn_view* v);
/// The format a colour attachment of a texture through a view would draw in (target_for's and target_view's choice), with no
/// target or view made: UNKNOWN for a depth format, one with no render target, or none. For draws the replay has not reached yet
/// (d3d_replay.cpp translate_ahead)
DXGI_FORMAT colour_format(const nvn_tex* t, const nvn_view* v);
/// The same for the depth attachment: UNKNOWN for a colour format
DXGI_FORMAT depth_format(const nvn_tex* t, const nvn_view* v);
/// Either's, of a texture of this NVN format drawn through a view of format view (0: none)
DXGI_FORMAT drawn_format(int nvn, int view, bool want_depth);
/// The read-only twin of a depth attachment's view (made once; null: none), for a draw that samples its depth target: D3D12
/// samples a depth target and tests against it at once only through a read-only view, the target in DEPTH_READ and a shader
/// resource state (kDepthSampled), not bound writable in DEPTH_WRITE as it is sampled (docs/d3d12.md section 8.2)
D3D12_CPU_DESCRIPTOR_HANDLE depth_view_read_only(const Attachment& a);
constexpr D3D12_RESOURCE_STATES kDepthSampled = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
/// (replay_mu) the depth target of the draw whose tables are being taken and the level it tests against (null: none, or not
/// bound read-only), and whether texture_srv bound that level as well (and left it in kDepthSampled)
extern Target* draw_depth;
extern uint32_t draw_depth_level;
extern bool draw_depth_sampled;
/// (replay_mu) The colour targets of the draw whose tables are being taken (n: 0 while none is), the level each slot draws into,
/// and the slots the draw writes (a colour write mask not 0). texture_srv sampling one at a level it draws into (all its layers
/// are in RENDER_TARGET as it draws: Target::level_states) marks the slot: unbound, a slot the draw does not write, which the
/// draw then leaves unbound and in kSampled; feedback, one it writes, which D3D12 has no state for. A view that covers the
/// drawn level and those before it is cut to those before it (a chain drawn level by level: the ambient light's cube)
struct DrawColour {
    uint32_t n = 0;
    Target* t[8]{};
    uint32_t level[8]{};
    uint8_t written = 0, unbound = 0, feedback = 0;
    bool copied = false;   // (it samples a copy of one it writes: RX_D3D12_FEEDBACK_COPY)
};
extern DrawColour draw_colour;
void target_state(Target* t, D3D12_RESOURCE_STATES to);   // transition barriers on the open list: all its levels
void compute_depth_clear(Target* t, uint32_t level, float depth);   // (d3d_draw.cpp) the compute rasteriser's depth copy
void compute_depth_written(Target* t);   // (d3d_draw.cpp) part of it was cleared: the copy is no longer its depth
void compute_depth_target_freed(Target* t);
/// The same for `count` of its levels from `first` (all their layers): the others keep theirs. Asks for the open list only when
/// a level's state changes (a mesh batch waiting stays so)
void target_level_state(Target* t, uint32_t first, uint32_t count, D3D12_RESOURCE_STATES to);
/// Whether target_level_state(t, level, 1, s) would change nothing (no target, no states kept, or the level in s)
bool target_level_is(const Target* t, uint32_t level, D3D12_RESOURCE_STATES s);
/// The levels a view of a texture of `levels` levels takes: its own range, within them, or all of them
void view_levels(uint32_t levels, const nvn_view* v, uint32_t* first, uint32_t* count);
size_t target_count();
/// (replay_mu, at the present that ends the draw log's frame: RX_D3D12_DUMP_TARGETS) the frame's targets copied into readback
/// buffers on the open list; what writes their files once the GPU is done (a retire's after). null: nothing to write
std::function<void()> targets_dump(int64_t present);
uint32_t format_bytes(DXGI_FORMAT f);   // bytes per pixel of the formats a present or a shot copies; 0 others
/// (replay_mu) An SRV at `at` of the texture a draw samples, in the shader's dimension: the render target at its address when there
/// is one of its size and format family, else a texture of its own, uploaded from guest memory when new or written since. false:
/// none (a null view goes there)
/// id, version: the texture id and its registration's version (texture_version) t and v are of, when a draw's handle names them:
/// what RX_D3D12_MEMOS & 4 keeps what was found by. drawn: a shader of the game's samples it: a texture pack's image may stand for it
/// (d3d_texture_packs.h), where a copy or a pass of the renderer's own takes the game's texels
bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id = -1,
                 uint32_t version = 0, bool drawn = false);
void srv_memo_counts(int64_t out[2]);   // (replay_mu, rings_line) texture_srv's memo since the last call: found, asked
/// (replay_mu) An SRV at `at` of a depth target's depth (its first level and layer: the R32_FLOAT or R24_UNORM_X8 view of its
/// format), the target left in a shader resource state until a draw binds it again. false: not a depth target it can view
bool depth_srv(Target* t, D3D12_CPU_DESCRIPTOR_HANDLE at);
/// (replay_mu) Whether t is still a render target at storage address gpu: one held across draws (d3d_temporal.cpp's scene depth)
/// may have been let go since (targets_dead). t is compared, not followed
bool target_live(uint64_t gpu, const Target* t);
/// How a shader uses a storage image
struct ImageUse {
    D3D12_UAV_DIMENSION dim = D3D12_UAV_DIMENSION_TEXTURE2D;
    DXGI_FORMAT as = DXGI_FORMAT_UNKNOWN;   // the shader's image format (UNKNOWN: the view's or the texture's, sRGB as UNORM)
    bool integer = false;                   // it reads and writes integers (a UNORM or float texture: its family's UINT format)
    bool written = false, read = false;     // it stores to it, loads from it
};
/// (replay_mu) A UAV at `at` of the texture a shader binds as a storage image: the render target at its address, made when there
/// is none, in UNORDERED_ACCESS. A store makes what the GPU wrote its content from then on; a new one a shader loads from starts
/// as guest memory holds it. false: none (a null view goes there)
bool texture_uav(const nvn_tex* t, const nvn_view* v, const ImageUse& u, D3D12_CPU_DESCRIPTOR_HANDLE at);
void texture_stats(int64_t* textures, int64_t* uploads, int64_t* upload_mb, int64_t* refused, int64_t* copies,
                   int64_t* copies_skipped);
/// (replay_mu, after each present, its list sent) the sampled textures held to their budget of VRAM: those unused longest go
void textures_frame(int64_t present);
int64_t textures_frame_ns();   // (any thread) textures_frame's time, all of it
/// (replay_mu, after textures_frame) RX_D3D12_WS_TRIM_MB: the process's working set trimmed by EmptyWorkingSet every
/// RX_D3D12_WS_TRIM_PRESENTS presents when it is over the ceiling. Windows' quota max only trims under memory pressure
/// (host/ws_floor.h's HOS_WS_CAP_MB), so a player's limit is enforced here instead. Off unless RX_D3D12_WS_TRIM_MB is set
void ws_trim_present(uint64_t present);
int64_t textures_evicted();    // (any thread) the textures the budget let go
std::string textures_line();   // (replay_mu) the sampled textures held, their VRAM, those let go and made again
/// (replay_mu) the render targets held and their VRAM: those not used lately, those an address's newer target took over from, the
/// dead ones let go, and the sizes that hold the most
std::string targets_line();
std::string targets_new_line();   // (replay_mu) those made new since the start, and the shapes made most
uint64_t draw_vram_census();
uint64_t targets_vram_census();
uint64_t pool_eager_commit_bytes();
/// (any thread: the game finalized t) its storage's address kept for targets_pressure
void target_released_note(const nvn_tex* t);
/// (replay_mu, after textures_frame) the render targets of textures the game finalized, unused since, let go while VRAM is short
void targets_pressure(int64_t present);
/// (replay_mu, d3d_replay.cpp) whether a queue's bound targets (NOP_SET_RT's) take t: one bound is not let go
bool target_bound(const Target* t);
// The op stream's texture copies (gpu/vk/vk_xfer.cpp), on the GPU, between the render targets and textures of their own that hold
// the textures' texels; what the GPU wrote is a texture's content from then on (its storage's later CPU writes upload over it)
/// (replay_mu) A buffer's rows into a texture's level, layers and region (stride: the game's copy stride; 0, the region's rows)
void copy_b2t(const nvn_p_copy_bt& p, int64_t stride);
/// (replay_mu) A texture's level, layers and region into a buffer (stride: as copy_b2t's): what the retire thread writes to the game's
/// memory once the GPU passed the open list (d3d_texels_back.h); null for a copy left out
struct TexelsBack;
std::shared_ptr<TexelsBack> copy_t2b(const nvn_p_copy_bt& p, int64_t stride);
void texels_range(const TexelsBack& b, uint64_t* dst, uint64_t* size);   // (the game's bytes it will write within)
void texels_back(TexelsBack& b, uint64_t* dst, uint64_t* size);   // (the retire thread; dst, size: the game's bytes it wrote within)
/// (replay_mu) A texture's region into another's: a copy, or a multisampled one resolved (scaled or converting: left out)
void copy_t2t(const nvn_p_copy_tt& p);
void texels(const nvn_tex* t, unsigned level, unsigned layer0, const NVNcopyRegion* r, uint8_t* data, uint64_t row,
            uint64_t img, bool write);

// ---- the op stream's bound state: what a queue's ops set and its draws read (gpu/vk/vk_state.h NvnState, the part this back
//      end uses) ----
constexpr int kNvnStages = 8;           // NVN's stages: vertex 0, fragment 1, geometry 2, tessellation 3 / 4, compute 5; task 6, mesh 7
constexpr uint32_t kBankBytes = 0xA00;  // a driver constant bank's size (c0, c2)
struct State {
    nvn_prog prog{};
    bool has_prog = false;
    nvn_p_bind_buf ubo[kNvnStages][16]{}, ssbo[kNvnStages][16]{};
    uint64_t tex[kNvnStages][128]{}, samp[kNvnStages][128]{}, img[kNvnStages][32]{};
    nvn_blend_st blend[8]{};
    nvn_color_st color{};
    nvn_chmask_st chmask{0xffffffffu};
    nvn_ms_st ms{};
    nvn_poly_st poly{};
    nvn_ds_st ds{};
    uint32_t vattr[16]{};
    int nvattr = 0;
    nvn_vs_st vstream[16]{};
    NVNbufferRange vbuf[16]{};
    uint64_t bind_gen = 0;   // bumped when a binding the descriptors read changes: a value no other queue's state takes
    // what bind_gen was when a stage's textures, samplers or images (tex_gen) or its storage buffers (ssbo_gen) last changed:
    // a graphics stage's c2 and c0 are made from those (d3d_draw.cpp driver_bank; gpu/vk/vk_state.h's)
    uint64_t tex_gen[kNvnStages]{}, ssbo_gen[kNvnStages]{};
    float viewport[16][4]{};
    float depth_near = 0.0f, depth_far = 1.0f;
    int32_t scissor[4]{0, 0, 0, 0};
    uint32_t stencil_value_mask[2]{0xff, 0xff}, stencil_mask[2]{0xff, 0xff}, stencil_ref[2]{0, 0};
    float poly_offset[3]{};
    float blend_color[4]{};
    bool restart = false;
    uint32_t restart_index = 0;
    bool depth_clamp = false, raster_discard = false;
    bool no_targets = false;    // (NOP_SET_RT bound none: d3d_bare_draw.h)
    uint8_t cs_push[0x400]{};   // compute push constants (PushComputeConstants): c0 from 0x10
    uint32_t cs_push_n = 0;
    uint32_t grid[3]{};         // the dispatch being made (compute programs read it from c0)
    int64_t copy_stride = 0;    // the buffer rows' stride of the copies that follow (NOP_COPY_STRIDE; 0: the region's rows)
};

// ---- d3d_bank.cpp: the pools' texture and sampler registrations, and the driver's constant banks (gpu/vk/vk_bank.cpp) ----
const void* descriptor_ok(const void* p, size_t n);   // a registration's pointer checked (null when refused)
void register_texture(int id, const nvn_tex* t, const nvn_view* v);
void register_sampler(int id, const nvn_samp_par* p);
bool texture_of(int id, nvn_tex* t, nvn_view* v, bool* has_view);
bool sampler_of(int id, nvn_samp_par* p);
bool lookups_locked();   // (RX_D3D12_LOCKED_LOOKUPS=1: texture_of, sampler_of and inplace_buffer take their locks each time)
uint64_t registrations_generation();   // changes whenever a texture id may resolve to another texture
uint32_t texture_version(int id);      // a texture id's registrations so far: changes whenever it may resolve to another
/// RX_D3D12_MEMOS, as the replay's list has it (d3d_draw.cpp list_switches sets it at each list; HOS_AB may flip it): 1
/// program_for's memo of the programs asked for, 2 texture_answer's of each texture id's answer, 4 texture_srv's of what each
/// texture id found, 8 graphics_pipeline's of the last draws' pipelines, 16 stage_samplers' of each stage's last sampler
/// table, 32 the recorder's proxy's of what its list holds (d3d_recorder.cpp ListMemo); 63 (all) unless set
extern std::atomic<int> memos_now;
uint64_t sampler_generation();         // changes whenever a sampler id may resolve to other parameters
/// The bound compute program's storage buffer table in c0 (its offset; count and where its c0 layout ends)
uint32_t compute_ssbo_table(const State& s, uint32_t* count, uint32_t* layout_end);
/// The bound compute program's own texture and image slots (later ones hold other passes' bindings)
void cs_slot_counts(const State& s, uint32_t* tex, uint32_t* img);
/// (d3d_shader.cpp prepare_program) While a compute program of the shader list is translated on this thread, nothing bound:
/// its control section, which c0's layout is read from in place of the bound program's (null: done)
void cs_layout_assume(const uint8_t* control);
/// (the same) Whether c0's word at offset begins an entry of that layout's uniform or storage buffer table: a buffer's address
/// in play
bool cs_assumed_buffer_word(uint32_t offset);
/// One word of a driver constant bank (c0 / c2) as the NVN driver lays it out for the bound state
uint32_t driver_bank_word(const State& s, int bank, int stage, uint32_t offset);
void driver_bank_fill(const State& s, int bank, int stage, uint8_t* d, uint32_t n);

// ---- d3d_shader.cpp (d3d_shader.h has the rest; it needs Eden's headers first) ----
void program_released(const nvn_prog* p);   // (any thread) the game freed a program: its translations go

// ---- d3d_memory.cpp: the game's memory pools as the GPU sees them ----
uint64_t pool_start(uint64_t gpu);   // the start of the memory pool gpu is in (0: none)
uint64_t pool_end(uint64_t gpu);     // its end (0: none)
/// (replay_mu) Guest memory as the op stream's place sees it: the game's memory with the uniform buffer updates the GPU's
/// timeline has not written yet on top (the snapshots of what the game wrote for its next frames already: later)
void ub_read(uint64_t gpu, void* out, size_t n);
/// (replay_mu) The buffer that holds guest memory at gpu in place (docs/d3d12.md section 5): its pool's pages opened as a heap of
/// their own with one buffer placed over them, at the pool's first use. *offset: gpu's in the buffer; *avail: the bytes from gpu to
/// its end. null: none (an address outside the game's pools or in a virtual pool's, or a pool that did not open). The buffer is
/// in COMMON between command lists (a buffer's state decays there) and is promoted at its first use in one.
/// need: the bytes the caller binds from there, written: whether a shader writes them (a pool opened in parts opens what of them
/// it had left out: pool_grow). RX_D3D12_NO_INPLACE=1: none
/// kBareNeed | n: a bare pointer, which the shader reads on from, up to n bytes, as far as the pool is there: a pool in
/// parts is made one buffer that far when there is room (pool_widen); without room, what its part holds
constexpr uint64_t kBareNeed = 1ull << 63;
ID3D12Resource* inplace_buffer(uint64_t gpu, uint64_t* offset, uint64_t* avail, uint64_t need = 1, bool written = false);
/// (replay_mu) Whether buf, a buffer inplace_buffer gave for guest memory [lo, hi), is still the one of a pool the game has: a
/// pool freed leaves its buffer until it closes (pools_present), and a pool made again at the same start, no larger, before then
/// takes it again
bool inplace_current(ID3D12Resource* buf, uint64_t lo, uint64_t hi);
/// (replay_mu) the game's pools in the page table's windows opened in place, those that came since the last call: the page table
/// reaches them all
void pools_open_all();
/// (replay_mu, at each present after draws_frame_end) The pools opened in place the game freed since retired, and those retired
/// long enough closed: 30 s after (2 s while the system memory DXGI counts is past 85 % of its budget), once the GPU passed them.
/// RX_D3D12_KEEP_RETIRED=1: kept for the session, as before; =0: closed without the wait. A line every 600 presents
void pools_present(int64_t number);
/// (d3d_draw.cpp, replay_mu) A pool opened in place closing, its entries gone now: false while a live copy holds its buffer or
/// its VRAM mirror is not given up yet (asked again at a later present); else its homes given up and its mirror forgotten.
/// Closed (the GPU passed the list open then): what the lists knew of its buffer forgotten, before it is released
bool pool_closing(ID3D12Resource* buf);
void pool_closed(ID3D12Resource* buf);
/// (d3d_present.cpp) the system memory DXGI counts the process's (its non-local segment), and its budget; false: unknown
bool system_memory_use(uint64_t* used, uint64_t* budget);
/// (d3d_present.cpp) the video memory DXGI counts the process's (its local segment), and its budget; false: unknown
bool video_memory_use(uint64_t* used, uint64_t* budget);
/// (d3d_texture.cpp) the process's memory as RX_D3D12_HARD_LIMIT_MB's thread last counted it, MB; 0 with no limit set: not counted
uint64_t process_memory_mb();
/// (d3d_texture.cpp; any thread) As that, counted now (some 50 ms), with the heaps' free memory given back first
uint64_t memory_recount_mb();
/// (d3d_texture.cpp) RX_D3D12_HARD_LIMIT_MB, 0 with none
uint64_t memory_limit_mb();
/// (d3d_texture.cpp; any thread) how near the process is to RX_D3D12_HARD_LIMIT_MB, 0 to 3 (d3d_pressure.h pressure_level)
int memory_level();
/// (d3d_texture.cpp; replay_mu) Before something that large is made: whether it stays within RX_D3D12_HARD_LIMIT_MB, what the
/// renderer only keeps in case let go first; counted as made when it does. what: for the log. Always, with no limit set
bool memory_room(uint64_t bytes, const char* what, bool target = false);
bool stand_in_room(uint64_t bytes);
bool texture_fits(uint64_t bytes);
/// (d3d_fog.cpp) The fog the game's settings ask for, at each present
void fog_present();
/// (d3d_draw.cpp) guest memory's page table: its entries (null: there is none); a raw view of `bytes` of buf from `offset`, at a
/// slot of its own, for entries to point into (its heap index; -1: none, the slots are used up or there is no table); views made
uint64_t* page_table();
int64_t page_view(ID3D12Resource* buf, uint64_t offset, uint64_t bytes);
/// A page view's slot given back as its pool closes (no entry points at it): a null view written there, and the slot taken
/// again once the GPU passed the list open then; those given back and free or cooling
void page_view_free(int64_t slot);
int64_t page_views_free();
/// the CPU's copy of the page table's entries, written beside them (null: no table; the table is write-combined, slow to read);
/// (RX_D3D12_MIRROR_PAGES) the twin's entries over [lo, hi) made again from it
uint64_t* page_table_shadow();
void page_table_shadow_commit(uint64_t first, uint64_t count);
bool page_table_shadow_committed(uint64_t index, uint64_t* end_index);
void mirror_pages_range(uint64_t lo, uint64_t hi);
int64_t page_views_used();
/// (RX_D3D12_BLOCKS) the program whose shader counts the threads that start each block of its entry point (0: none); the pointer,
/// as Mesa reads one, to the first word of the buffer it counts into (d3d_draw.cpp; 0: there is none); the blocks' label ids in
/// their words' order, as d3d_shader.cpp patched them in (none yet: empty)
uint64_t blocks_key();
uint64_t blocks_base();
std::vector<uint32_t> blocks_labels();
constexpr uint32_t kBlocksCounted = 65536 - 128;   // (the blocks' words; after them, a word per wave width, 0-127)
/// (RX_D3D12_PROBE) the values stored, kProbeThreads words each, kProbeUnset where a thread stored none; the pointer to the first,
/// as Mesa reads one (0: no buffer); the probes as d3d_shader.cpp placed them, in their slots' order (kind 'u', 'i', 'f' or 'b';
/// 0: not placed)
constexpr uint32_t kProbeThreads = 16384, kProbesMax = 16, kProbeUnset = 0xDEADBEEFu;
struct Probe {
    uint32_t id;
    char kind;
};
uint64_t probe_base();
std::vector<Probe> blocks_probes();
/// (any thread) whether guest memory [lo, hi) is in a pool opened in place, or one being opened: the host keeps such pages committed
/// when the game frees them (MkwVkRenderer.guest_imported), as a heap over decommitted pages would fault the GPU.
/// Where the pools have copies (copy_pools_on) nothing holds the pages, and the host gives them back
bool inplace_covers(uint64_t lo, uint64_t hi);
/// (replay_mu) How much of guest memory [lo, hi) one buffer opened for the GPU holds now: nothing is opened for the question
buffer_copy::Held inplace_held(uint64_t lo, uint64_t hi);
/// (replay_mu) Whether one buffer holds the bytes for a write of the GPU's. A part of an opened pool that was left out of it (zeros:
/// RX_D3D12_COPY_SKIP_ZERO) opens now, as for a shader's write; a pool the GPU never used does not
bool inplace_for_write(uint64_t lo, uint64_t hi);
/// (replay_mu) Whether a uniform update not in memory yet is over any of [lo, hi)
bool ub_late(uint64_t lo, uint64_t hi);
/// (the retire thread) What the GPU copied or cleared, marked for the write watch as the CPU's own writes are: a texture there is uploaded
/// again, and a mirror filled again
void memory_touch(uint64_t lo, uint64_t hi);
/// (replay_mu) NOP_UPDATE_UB: n bytes the timeline writes at dst for fence value `value`, seen by ub_read until that value counts as
/// replayed (the retire thread wrote them to memory by then)
void ub_update(uint64_t value, uint64_t dst, uint64_t n, const void* data);
/// (replay_mu) The pages the CPU wrote since the last collection (the host's soft write watch) stamped with a new generation: each
/// submit, before its replay
void memory_collect_written();
// ---- the pools' copies, where the GPU cannot use guest memory in place (an Xbox Series S: d3d_copy_pools.h) ----
/// (mkwvk_init, the device made) Whether they are needed, tried once; the host as the back end uses it from then on: its reads,
/// writes and pointers know the copies. RX_D3D12_COPY_POOLS=1: always, 0: never
const MkwVkHost* copy_pools_decide(const MkwVkHost* h);
bool copy_pools_on();
void copy_pools_collected(uint32_t before);        // (replay_mu) what the CPU wrote since collection `before`, into the copies
/// (replay_mu) copy_pools_mark for a copy or clear the CPU could make as well: false, and nothing marked, where the third copies it needs
/// would leave the shaders' writes too few
bool copy_pools_mark_spare(uint64_t lo, uint64_t hi);
void copy_pools_mark(uint64_t lo, uint64_t hi);    // (replay_mu) the open list's work may write guest memory [lo, hi)
void copy_pools_retired(uint64_t value);           // (the retirer) the GPU passed `value`: what it wrote, into guest memory
void copy_pools_present();                         // (replay_mu, each present) the large ranges are due a look
void copy_pools_idle();                            // (the retirer, the game told) some of the large ranges it writes, the same way
void homes_collected(uint32_t before);   // (d3d_draw.cpp) its writes copied into the VRAM mirrors
uint32_t memory_generation();   // (replay_mu) the newest collection's generation
/// (replay_mu) Whether the CPU wrote a page of [guest, guest + size) in a collection after generation gen
bool memory_written_since(uint64_t guest, uint64_t size, uint32_t gen);
/// (replay_mu) The same for storage at a GPU address: from 1 TB a virtual pool's, each 64 KiB page through its mapping now
bool storage_written_since(uint64_t gpu, uint64_t size, uint32_t gen);
/// (replay_mu) The runs [lo, hi) of guest memory's [guest, guest + size) in pages the CPU wrote after generation gen, in order
void memory_written_runs(uint64_t guest, uint64_t size, uint32_t gen, std::vector<std::pair<uint64_t, uint64_t>>* runs);
bool memory_watched();   // (the host has a write watch: the CPU's writes are seen)
/// Where the virtual pool pages of [gpu, gpu + size) are mapped now, as one number (0 below 1 TB: the guest's own addresses)
uint64_t storage_mapping(uint64_t gpu, uint64_t size);
uint32_t vmap_generation();   // changes with every mapping of a virtual pool's pages (0: the host does not say)

// ---- d3d_picture_watch.cpp: is the picture white, black or no number, and where on its way? ----
/// (replay_mu, once the game's upscale is drawn) The scene it took and what came of it, in a frame to look at
void picture_watch_scene(const nvn_tex& scene, const nvn_tex& upscaled);
bool picture_watch_looks();                      // (replay_mu) whether this frame is looked at
void picture_watch_exposure(float exposure);     // what the game's last pass brightens it by
/// (replay_mu) Whether a pool's parts stayed apart for want of room in the last seconds while a shader reads on past one (pool_widen)
bool pools_read_short();
/// (replay_mu, a present, the lists open) What is shown: src's w x h texels at x, y
void picture_watch_shown(Target* src, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
/// (replay_mu, a present, its lists sent: the GPU is past them at `value`) The looks that are done, told where something is wrong
void picture_watch_present(int64_t number, uint64_t value);

// ---- d3d_replay.cpp: the op stream, the fences, the queues' waits ----
extern std::mutex replay_mu;   // submits, presents and CPU signals, one at a time (the Vulkan back end's sync_order_mu)
void replay_start();           // its threads (start)
// (replay_mu) While one lives, with RX_D3D12_REPLAY_PIN=1, its thread runs on the core the host keeps from the game's threads;
// the outermost one pins, nested ones count
struct ReplayPin {
    ReplayPin();
    ~ReplayPin();
    ReplayPin(const ReplayPin&) = delete;
    ReplayPin& operator=(const ReplayPin&) = delete;
};
uint64_t push_value();         // (replay_mu) the next fence value: one a submit, one a present
// (replay_mu) work for the timeline at value, which the GPU ends at gpu: after runs once the GPU got there and everything
// before value retired, then value counts as replayed
void retire_add(uint64_t value, uint64_t gpu, std::function<void()> after);
void force_parked();           // (replay_mu) a queue stopped at a wait goes on past it (a present, a long wait)
/// (replay_mu, held by lk) a present: the queues stopped at a wait go on, held for first (RX_D3D12_HOLD_MS), then forced
void present_hold(std::unique_lock<std::mutex>& lk);
void present_anchor();         // (replay_mu) the counters' timestamps are scaled from this present on
int64_t draws_skipped();
int64_t draws_recorded();   // (draws seen in the op stream, drawn or not: frame_info)
int64_t dispatches_recorded();   // (dispatches recorded, not left out: the FPS counter's Dev line Dispatches)
bool draw_share_export(const char* from, std::string* out_path, size_t* out_fresh);   // (Save my pipeline list in the menu)

void submit(const uint64_t* handles, int n, uint64_t queue);
uint64_t fence_now();
uint64_t fence_of(uint64_t queue);
uint64_t pushed_now();
uint64_t replayed_now();
int wait_for(uint64_t fence, uint64_t timeout_ns);
void finish();
void event_signal(uint64_t gpu, uint32_t value);
// The game's registrations, made at once or kept while a CPU signal's replay is left to the watcher (RX_D3D12_SIGNAL_THREAD)
void texture_registration(int id, const nvn_tex* t, const nvn_view* v);
void sampler_registration(int id, const nvn_samp_par* p);

/// Where the replay's time goes: what a game thread waits for while its submit is replayed. Each kind is timed where it is done
/// (amount: its bytes, when it has some); the replay's runs as a whole in run(). Every 5 s that had new programs or pipelines, or
/// a second of replay, one line says how the replay's time split (a stall in the game is one of these lines). kWorkFront,
/// kWorkEmit and kWorkDxil are the parts of kWorkTranslate's time, a stage each: Eden's front end (which reads the bound state
/// and guest memory), its SPIR-V, and Mesa's DXIL. Translations' back halves and pipelines are made on the workers
/// (d3d_jobs.cpp): kWorkWaitProgram and kWorkWaitPipeline are the replay's waits for them, and kWorkLeftPending,
/// kWorkLeftDispatch and kWorkLeftMesh count the draws, dispatches and mesh draws left out while theirs were made (no time).
/// kWorkStored: graphics and compute pipelines made from the pipeline store's blobs, which kWorkPipeline and kWorkCompute leave
/// out (and the frame trace's pipelines_ms with them: the driver compiles nothing for them). kWorkRemade: the store's graphics
/// pipelines made again from their shaders on the idle lane, which nothing waits for (out of pipelines_ms too). kWorkPoolOpen:
/// the game's memory pools opened in place (d3d_memory.cpp open_pool, amount their bytes), refused ones too. kWorkAhead: the
/// replay's looks along the op stream ahead of a wait for a translation (d3d_replay.cpp translate_ahead), and kWorkAheadMaking
/// counts the programs it found being translated (its own started among them; no time). kWorkDxilSame: the stages that took
/// the DXIL Mesa made of the same SPIR-V and stage in this run (d3d_shader.cpp to_dxil's memo), its time their waits for one
/// being made on another thread, amount its bytes
enum Work {
    kWorkTranslate, kWorkPipeline, kWorkCompute, kWorkRingWait, kWorkStorage, kWorkInplace, kWorkUpload, kWorkAstc,
    kWorkAstcGpu, kWorkCacheRead, kWorkFront, kWorkEmit, kWorkDxil, kWorkWaitProgram, kWorkWaitPipeline, kWorkLeftPending,
    kWorkLeftDispatch, kWorkLeftMesh, kWorkStored, kWorkRemade, kWorkSlotWait, kWorkSend, kWorkPresentLock, kWorkPresent,
    kWorkMenu, kWorkFrameEnd, kWorkCollect, kWorkPoolOpen, kWorkAhead, kWorkAheadMaking, kWorkDxilSame, kWorkN
};
inline bool work_is_count(int k) {
    return k == kWorkLeftPending || k == kWorkLeftDispatch || k == kWorkLeftMesh || k == kWorkAheadMaking;
}
void work_add(Work kind, int64_t ns, int64_t amount = 0);
void work_add_n(Work kind, int64_t n, int64_t ns, int64_t longest, int64_t amount);   // (n of them at once)
/// Each kind's sums since the start (its time, count and amount) and the replay's runs' time: the frame trace takes their
/// differences at each present (d3d_present.cpp, RX_VK_FRAME_TRACE)
struct WorkTotals {
    int64_t ns[kWorkN]{}, n[kWorkN]{}, amount[kWorkN]{};
    int64_t replay = 0;
    /// (the frame trace's, run_detail_on) the replay's runs: how many; the time the replaying thread ran on a CPU in them (its
    /// cycles, QueryThreadCycleTime, over the time stamp counter's, times the run's time); the runs' time begun on a core of a
    /// kind slower than the CPU's fastest (a hybrid CPU's efficiency cores); the runs' time on the watcher
    int64_t runs = 0, replay_cpu = 0, replay_slow = 0, replay_watcher = 0;
    /// each kind's time on the replaying thread inside its runs (run's ReplayPin), less a job it ran in a wait for it (the wait
    /// counts that): the work done in place, the performance summary's (d3d_menu_stubs.cpp)
    int64_t in_replay[kWorkN]{};
};
WorkTotals work_totals();
/// (d3d_present.cpp frame_trace_open, once) the replay's runs measured for the frame trace from now on: WorkTotals' run detail
void run_detail_on();
/// (replay_mu) d3d_draw.cpp's storage buffers in place since the last call, into kWorkInplace (work_report, before its line)
void inplace_flush();
/// (replay_mu) d3d_draw.cpp's rings since the last call, for work_report's line: what each handed out, its waits for the GPU
/// to free some and the sends of the open list to free some; the sampler heaps taken in turn
std::string rings_line();
/// (replay_mu, after each op) The open list goes to the GPU once it holds RX_D3D12_SEND_EVERY (256) draws and dispatches, so
/// the GPU runs a long submit's work while the rest of it is recorded. Sent only at each submit's end, the GPU waited for the
/// whole of it and then the CPU for the GPU: at the save, 41 ms of recording and 45 ms of GPU work a frame, in turn
void send_if_long();
/// (replay_mu; d3d_replay.cpp) A draw, a mesh draw or a dispatch the replay runs waits for its program's translation, or for its
/// pipeline: the op stream after it is read on, and each later draw's and dispatch's program not translated is started now, so that
/// the workers make them side by side while the replay waits, and (RX_D3D12_PIPES_AHEAD) the pipelines of those that are. Nothing
/// outside an op the replay runs. RX_D3D12_TRANSLATE_AHEAD=0: nothing
void translate_ahead();
bool pipes_ahead();   // (RX_D3D12_PIPES_AHEAD=1, the console's)
int64_t drawn_unsent();   // (replay_mu) the draws and dispatches recorded since the open list was last sent
int64_t work_clock();   // (steady) nanoseconds

// ---- d3d_pipestore.cpp: the pipeline store (docs/d3d12.md section 3.7) ----
/// A pipeline's key in the store: what made it, the same in every run (d3d_draw.cpp pipe_key)
struct PipeKey {
    uint64_t a = 0, b = 0;
    bool operator==(const PipeKey& o) const { return a == o.a && b == o.b; }
};
enum class MadeAhead { kMade, kHad, kKept, kRefused, kLost };   // (kHad: nothing to do; kKept: the store has it; kLost: the device is gone)
/// (any thread) The driver's blob of the pipeline an earlier run made with key, into blob. false: the store has none (or is off)
/// draw: a graphics pipeline's
bool pipestore_find(const PipeKey& key, std::vector<uint8_t>& blob, bool draw);
/// (any thread) pso's blob kept for the next runs, under key: once, unless again (the driver refused the blob kept, which this
/// one replaces)
void pipestore_add(const PipeKey& key, ID3D12PipelineState* pso, bool draw, bool again = false);
/// (any thread) Whether it keeps what is made; whether graphics pipelines too (on trial: RX_D3D12_PIPELINE_STORE=2);
/// whether those are made again from their shaders later (Intel's draw faster so; the console's memory has no room for a second); whether it has key's
/// for the game to read (draw: as above; the file may hold draws' from before their trial was lost)
bool pipestore_on();
/// (d3d_share_trial.cpp, in the launcher's Precompile) RX_D3D12_SHARE_TRIAL=1: once a driver, whether it opens a file mapping as a heap, which the
/// log says. false: the device is lost
bool share_trial();
bool pipestore_draws();
bool pipestore_remakes();
bool pipestore_has(const PipeKey& key, bool draw);
/// (Precompile) Whether over a quarter of its file is left
bool pipestore_roomy();
/// (a worker, Precompile) d's pipeline made and kept on the disk alone, unless it is there
MadeAhead pipestore_make(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);
/// (any thread) One was made from its blob in ns: said now and then, and with RX_D3D12_PIPELINE_STORE=2 many slow ones put the store off
void pipestore_loaded(int64_t ns);
/// (the launcher's Precompile, no job running; RX_D3D12_PIPELINE_STORE=2) Whether this driver takes the store, tried once with these
/// and kept (d3d_storetrial.h). false: the device is gone, and the next start goes without the store
bool pipestore_trial(const std::vector<D3D12_COMPUTE_PIPELINE_STATE_DESC>& compute, const std::vector<D3D12_GRAPHICS_PIPELINE_STATE_DESC>& draws);
struct Program;
/// (d3d_draw.cpp) pipestore_trial with these compute programs' first stages, and the draws of these mesh programs' records
bool pipelines_trial(const std::vector<std::shared_ptr<const Program>>& programs);
/// (any thread) The device is lost: counted against the store when it was used on trial in this run
void pipestore_lost();
/// (d3d_draw.cpp) What makes a pipeline, the same in every run
PipeKey pipe_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);
PipeKey pipe_key(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d);
/// (any thread; RX_D3D12_WARM_COMPUTE) The pipelines earlier runs took long to make are made ahead on the idle lane, from the first
/// call with the root signatures on
void warm_begin(ID3D12RootSignature* compute, ID3D12RootSignature* graphics);
/// (any thread) Their list opened, with nothing made: how many there are. 0 as well where the switch is off (warm_on)
size_t warm_open(ID3D12RootSignature* compute, ID3D12RootSignature* graphics);
bool warm_on();
/// (any thread, after warm_open) The i-th of them made here, for the game to take; or a compute pipeline of any program
/// later: one of those that take longest (warm_last) is not made, and *later set
MadeAhead warm_make(size_t i, bool* later = nullptr);
MadeAhead warm_make(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d);
/// (a worker, Precompile) A draw's pipeline, held for the game: where the disk keeps none (pipestore_make)
MadeAhead warm_make(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);
/// (a worker) The pipeline made ahead for key, waited for while it is being made. false: none, the caller makes it
bool warm_take(const PipeKey& key, ID3D12RootSignature* root, Ref<ID3D12PipelineState>& out);
/// (any thread) Memory is short: those the game has not asked for go, the slow ones only when told to
void warm_drop(bool slow_too);
/// (any thread) Some of those too large to be made again near the limit, which the others leave (pressure_large_go)
void warm_drop_large();
/// (any thread) A render target has no room: the quick ones go, or once they are gone eight of the slow ones. false: there are none
bool warm_give();
/// (a worker) d's pipeline took ns to make: what makes it kept for the next run when that was long
void warm_add(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d, int64_t ns);
void warm_add(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, int64_t ns);
/// (d3d_draw.cpp) The root signatures every pipeline is made with, as serialized, hashed: in the store's stamp
uint64_t roots_hash();

// ---- d3d_jobs.cpp: the workers ----
/// Threads that make what draws need while the replay goes on: translations' back halves (SPIR-V, Mesa's DXIL) and pipelines
/// (docs/d3d12.md section 3.6). A job runs once, on a worker or on the thread that waits for it first when no worker has
/// started it (the Vulkan back end's jobs_wait). RX_D3D12_WORKERS=0: none, each job made where it is pushed
struct Job;
using JobRef = std::shared_ptr<Job>;
/// Queued, oldest first, but the pipelines nothing waits for by what the picture misses most (job_asked); urgent: ahead of the others (a dispatch's pipeline). Run at once with no workers. program: whose pipeline
/// it makes, for jobs_tick. small: a pipeline of kSmallPipe bytes at most, made beside the large ones near the memory's limit. bytes: its DXIL's (0: not known)
JobRef job_push(std::function<void()> run, bool urgent = false, uint64_t program = 0, bool small = false, size_t bytes = 0);
JobRef job_here(std::function<void()> run);   // run now, on this thread, and done
/// (d3d_stall.cpp, once a second) A worker whose job does not end (RX_D3D12_STUCK_S seconds; 0: never) is replaced by another
void jobs_tick();
/// The idle lane: run on a worker when no job is queued, two at a time at most, at the lowest priority; nothing waits for it.
/// Run at once with no workers
void job_push_idle(std::function<void()> run);
bool job_done(const JobRef& j);           // it has run: what it made can be read (null: a job of none, done)
void job_wait(const JobRef& j);           // done when it returns: run here if no worker has started it
/// As job_wait, so many seconds at most, and then never run here (0: without end, as job_wait): whether it is done. small: made on a
/// thread of its own when no worker is free within a second
bool job_wait_most(const JobRef& j, int seconds, bool small = false);
/// Whether j is a large pipeline nothing begins for now, for want of memory (RX_D3D12_LARGE_HOLD): a wait for it gets nothing
bool job_held(const JobRef& j);
void* thread_handle();                    // (d3d_device.cpp) this thread's own handle, which other threads may use
bool job_wait_for(const JobRef& j, int ms);   // whether it is done within ms; never run here (jobs_wait_for)
void job_hurry(const JobRef& j);          // ahead of the jobs queued, as an urgent one, if no thread has started it
void job_asked(const JobRef& j);          // a draw is left out for want of what it makes: the most asked for goes first
bool job_run_in_wait();                   // this thread runs a job it waits for (job_wait's): its work is the wait's
bool jobs_starved();                      // large pipelines wait for memory (RX_D3D12_LARGE_HOLD): what can be spared goes
size_t jobs_waiting();                    // those no worker has started
int jobs_running();                       // shaders and pipelines being made now, those past 60 s not counted
int job_workers();                        // the workers started (-1: none yet, the first push starts them)
void job_workers_set(int n);              // so many from now on, a job being made finished first; 0: as in the game

// ---- d3d_present.cpp: the swapchain, the window, shots ----
bool present_start(void* hwnd);
void present_stop();   // a start that failed: the swapchain, its buffers, XeSS-FG's and XeLL's contexts let go, the window too
void present_resize(int width, int height);
void present(const nvn_tex* t, const int crop[4]);
void frame_info(int64_t* presents, int64_t* draws, int* width, int* height);
int shot(const char* path, int64_t after, void (*done)(void* ctx, int64_t present, int ok), void* ctx);

}  // namespace d3d

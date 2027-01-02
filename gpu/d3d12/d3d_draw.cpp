// (longshot) The Direct3D 12 back end's draws and dispatches (docs/d3d12.md, section 4). M2: a draw takes the bound program's
// variant (d3d_shader.cpp), a pipeline for it and the fixed-function state (d3d_pipeline.cpp), and copies of what it reads:
//
//  - Root signature, one for graphics and one for compute: Eden's push block as root constants (b0, space 30), Mesa's runtime data
//    (b0, space 31), then per stage four descriptor tables, one per register class, each from register 0 of the class's space
//    (kClassSpace) and unbounded (tier 3).
//  - Descriptors: per draw and stage, the CBVs, SRVs and UAVs its registers take, in a shader-visible ring; the samplers in
//    tables of their own, shared by every draw that has the same ones.
//  - Constant buffers, vertex and index buffers: copies in an upload ring, made at the replay (uniform buffers through the
//    updates the stream has not written to memory yet: d3d_memory.cpp ub_read). The pools opened in place come later.
//  - Textures: views of the render target or the uploaded texture d3d_texture.cpp gives for the handle (texture_srv); images:
//    views of the render target at their address (texture_uav). Storage buffers: raw UAVs of the game's memory pools opened in
//    place (d3d_memory.cpp inplace_buffer), else of snapshots of the guest memory they name, in a ring in the GPU upload heap
//    (storage_view). Texel buffers: null views for now.
//  - A compute pass that does not run here and writes an image larger than what it samples (the movie's upscale network): a
//    linear upscale in its place (upscale_stub, as the Vulkan back end's).
//  - ASTC textures: decoded on the GPU by the Vulkan back end's decoder (astc_decode, for d3d_texture.cpp's upload_astc).
//  - Mesh draws: Eden's compute fallback (mesh_one): the task and mesh stages as compute dispatches that write records, drawn by a
//    vertex stage made for them.
//
// Everything a draw takes from the rings it takes before it records anything: taking may send the open list to the GPU.
#include "d3d_crumbs.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"   // (the push block's layout)

#include "d3d_shader.h"
#include "d3d_pointer_table.h"

#include "d3d_dxil_features.h"
#include "d3d_draw.h"
#include "d3d_bare_draw.h"
#include "d3d_cachefile.h"
#include "d3d_clear_rect.h"
#include "d3d_drawlist.h"
#include "d3d_recorder.h"
#include "d3d_pipeline.h"
#include "d3d_seen_programs.h"
#include "d3d_settings.h"
#include "d3d_framegen.h"
#include "d3d_target_habit.h"
#include "d3d_temporal.h"
#include "d3d_pressure.h"   // (PipeWaits, kSmallPipe)
#include "d3d_retry.h"
#include "d3d_stall.h"
#include "d3d_unwritten.h"
#include "d3d_draw_indirect.h"
#include "d3d_effects.h"
#include "d3d_upscale.h"
#include "d3d_world.h"
#include "d3d_draw_depths.h"
#include "d3d_handle_table.h"
#include "d3d_mesh_lists.h"
#include "d3d_pipe_variety.h"
#include "d3d_whys.h"
#include "d3d_actor_motion.h"
#include "../vk/upscale_route.h"

#include "spirv_to_dxil.h"   // (the runtime data's layout)

#include "../vk/shaders/clear_f_frag_spv.h"      // (clear_color_masked's shaders, the Vulkan back end's)
#include "../vk/shaders/clear_i_frag_spv.h"
#include "../vk/shaders/clear_u_frag_spv.h"
#include "../vk/shaders/clear_vert_spv.h"
#include "../vk/shaders/movie_upscale_comp_spv.h"   // (upscale_stub's shaders, the Vulkan back end's)
#include "../vk/shaders/taau_upscale_comp_spv.h"
#include "../vk/host_shaders/astc_decoder_comp_spv.h"   // (astc_decode's, the Vulkan back end's decoder)
#include "shaders/actor_motion_frag_spv.h"   // (d3d_actor_motion_gpu.inc's)
#include "shaders/actor_motion_vert_spv.h"
#include "shaders/back_diff_comp_spv.h"                 // (back_diffs')
#include "shaders/fragment_raster_test_comp_spv.h"      // (the diagnostic fragment rasteriser pass)
#include "shaders/fragment_bin_test_comp_spv.h"         // (its triangle-to-tile binning pass)
#include "shaders/fragment_resolve_test_comp_spv.h"     // (the diagnostic e40 resolve)
#include "shaders/fragment_resolve_2d_test_comp_spv.h"  // (the diagnostic 2D blended resolve)
#include "shaders/fragment_resolve_2d_overwrite_test_comp_spv.h"  // (the 2D blend-off resolve)
#include "shaders/fragment_resolve_2d_add_test_comp_spv.h"        // (the 2D additive resolve)
#include "shaders/fragment_resolve_2d_array_overwrite_test_comp_spv.h"  // (the 2D-array / cubemap blend-off resolve)
#include "d3d_pages.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <immintrin.h>   // (_mm_sfence: page_view)
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace d3d {

std::atomic<int> memos_now{63};   // (RX_D3D12_MEMOS: list_switches)

namespace {

constexpr uint32_t kRuntimeWords = 12;            // (dxil_spirv_vertex_runtime_data: 36 bytes; the compute one: 28)
constexpr uint64_t kUploadBytes = 128ull << 20;   // the upload ring (was 256 MB: halved; the ring wraps, the renderer waits for the GPU)
constexpr uint32_t kViews = 500000;               // shader-visible CBV / SRV / UAV descriptors
constexpr uint32_t kSamplers = 2048;              // (the most a shader-visible sampler heap holds)
constexpr uint32_t kSamplerHeaps = 4;             // (sampler heaps the tables go round: sampler_table)
constexpr uint64_t kMaxCopy = 64ull << 20;        // (a vertex or index buffer's copy, at most)
constexpr uint64_t kStorageBytes = 64ull << 20;   // the storage ring: storage buffers' snapshots, in the GPU upload heap
constexpr uint64_t kStorageCap = 1ull << 20;      // (a storage buffer's snapshot, at most)
constexpr uint64_t kBounceBytes = 128ull << 20;   // the bounce ring, in VRAM (was 256 MB: halved; the bounce is rarely used)
constexpr uint64_t kHomesBelow = 1ull << 40;      // (a home's range: below NVN's virtual pools, whose pages move)
static_assert(kPagesEnd == kHomesBelow);   // (inplace_buffer opens no pool from there on)
// (the save bounces ~43 MB a frame: in 32 MB the replay waited for the GPU twice a frame, ~20 ms, CPU and GPU in turn)
// (storage_bare) a bare pointer's binding: to its pool's end, at most 1 MB when written, else as far as a raw view reaches (2^27
// words) for a table's entry and 8 MB for a pointer argument, as the Vulkan back end binds them
constexpr uint64_t kBareWritten = 1ull << 20, kBareArgRead = 8ull << 20, kBareTableRead = (1ull << 29) - (64ull << 10);
constexpr uint64_t kNone = ~0ull;
constexpr UINT kTables = 4;                       // per stage: CBV, SRV, UAV, sampler (the root parameters from 2)
// (view heap slot 0: a null raw UAV. Mesa lowers a SPIR-V pointer to ResourceDescriptorHeap[address >> 32] read at its low 32
// bits. Slots 1 and 2: the mesh draws' records and payload buffers, which their stages reach through pointers too. Slot 3: guest
// memory's page table, whose pointer the push block holds: Eden's shaders follow a pointer no bound buffer holds through it. From
// slot 4, the views its entries point into, of the pools opened in place (page_view). After them, RX_D3D12_BLOCKS's counts,
// the sets of three views the homes are compared through as they go back (back_diffs: kDiffSets, taken in turn), a mesh
// batch's: each slot's records, then the batch's payloads (RX_D3D12_MESH_BATCH, mesh_batch_emit), and the page table's twin over
// the VRAM mirrors (RX_D3D12_MIRROR_PAGES) with the mirrors' views its entries point into, one a pool view of a pool with a mirror
constexpr uint64_t kRecordsView = 1, kPayloadView = 2, kPagesView = 3, kPoolViews = 4, kPoolViewsMax = 8192;
constexpr uint64_t kBlocksView = kPoolViews + kPoolViewsMax, kProbeView = kBlocksView + 1;
constexpr uint64_t kDiffViews = kProbeView + 1, kDiffSets = 2048;
constexpr uint64_t kBatchViews = kDiffViews + 3 * kDiffSets, kBatchSlots = 16;
constexpr uint64_t kMirrorPagesView = kBatchViews + kBatchSlots + 1, kMirrorViews = kMirrorPagesView + 1, kMirrorViewsMax = 4096;
constexpr uint64_t kWrapViews = kMirrorViews + kMirrorViewsMax;
constexpr uint64_t kPrivateDepthViews = kWrapViews + 4;
constexpr uint64_t kMaxPrivateDepths = 16;
constexpr uint64_t kReservedViews = kPrivateDepthViews + kMaxPrivateDepths * 4;
constexpr uint64_t kBlocksMax = 65536;   // (RX_D3D12_BLOCKS: the blocks counted, a word each, and the wave widths: kBlocksCounted)

// (8 bytes at a time, each mixed in with MurmurHash3's two multiplies: the keys of the pipelines and the sampler tables, which
// live in memory only. A byte at a time, with a multiply after each, they took 8.9 % of the replay threads' time on the CPU
// standing still in Castle Town's market: a table of 27 samplers 1071 ns, where this takes 188; tests/test_d3d12_draw_hash.py)
uint64_t hash_bytes(const void* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    const uint8_t* b = (const uint8_t*)p;
    const auto mix = [&h](uint64_t k) {
        k *= 0x87c37b91114253d5ull;
        k = k << 31 | k >> 33;
        k *= 0x4cf5ad432745937full;
        h ^= k;
        h = (h << 27 | h >> 37) * 5 + 0x52dce729;
    };
    for (; n >= 8; b += 8, n -= 8) {
        uint64_t k;
        std::memcpy(&k, b, 8);
        mix(k);
    }
    if (n) {   // (the last bytes, their count in the top byte: keys of 1 to 7 zero bytes differ)
        uint64_t k = 0;
        std::memcpy(&k, b, n);
        mix(k ^ (uint64_t)n << 56);
    }
    return h;
}

bool hex_key_list_has(const char* s, uint64_t key) {
    while (*s) {
        while (*s == ',' || *s == ' ' || *s == '\t') s++;
        if (!*s) break;
        char* end = nullptr;
        const uint64_t v = strtoull(s, &end, 16);
        if (end == s) break;
        if (v == key) return true;
        s = end;
    }
    return false;
}
template <class T>
uint64_t hash_of(const T& v, uint64_t h) {
    return hash_bytes(&v, sizeof v, h);
}

// ---------------------------------------------------------------- rings

/// Space taken in order, and given back once the GPU passed the work that took it. Offsets are virtual (they wrap at size)
struct Ring {
    uint64_t size = 0;
    uint64_t head = 0, tail = 0;
    std::deque<std::pair<uint64_t, uint64_t>> marks;   // (head at a flush, the timeline value that frees what is before it)
    // (rings_line's window: units handed out, waits for the GPU to free some and their time, the open list sent to free some)
    int64_t taken = 0, waits = 0, wait_ns = 0, sends = 0;

    /// n units aligned to align (a block never wraps): its offset in the ring, or kNone
    uint64_t alloc(uint64_t n, uint64_t align) {
        if (!n || n > size) return kNone;
        for (;;) {
            if (dev.lost) return kNone;
            uint64_t at = (head + align - 1) / align * align;
            if (at % size + n > size) at = (at / size + 1) * size;
            if (at + n - tail <= size) {
                head = at + n;
                taken += (int64_t)n;
                return at % size;
            }
            const uint64_t done = dev.fence->GetCompletedValue();
            bool freed = false;
            while (!marks.empty() && marks.front().second <= done) {
                tail = marks.front().first;
                marks.pop_front();
                freed = true;
            }
            if (freed) continue;
            if (!marks.empty()) {   // (the oldest work that holds it)
                const int64_t t0 = work_clock();
                gpu_wait(marks.front().second, true);
                const int64_t ns = work_clock() - t0;
                work_add(kWorkRingWait, ns);
                waits++, wait_ns += ns;
                continue;
            }
            // (all of it the open list's: the list goes to the GPU, and then it is waited for)
            sends++;
            cmd_flush();
            if (marks.empty()) return kNone;
        }
    }
    void flushed(uint64_t value) {
        if (marks.empty() || marks.back().first != head) marks.push_back({head, value});
    }
};

Ring upload, views, storage, bounce;
Ring upload_vram;   // (RX_D3D12_UPLOAD_VRAM's: made when the switch is on or HOS_AB names it, with a GPU upload heap)
Ref<ID3D12Resource> upload_buf;
Ref<ID3D12Resource> upload_vram_buf;   // (GPU upload heap: VRAM the CPU writes through resizable BAR)
Ref<ID3D12Resource> storage_buf;   // (GPU upload heap: the CPU writes it, the shaders read it through raw UAVs)
Ref<ID3D12Resource> bounce_buf;    // (a DEFAULT heap: copies from the pools and back, raw UAVs; storage_view)
Ref<ID3D12Resource> home_buf;      // (a DEFAULT heap: the bounce's homes, HomeSet)
Ref<ID3D12Resource> shadow_buf;    // (a DEFAULT heap as large: each home as its pool has it, at the same offset; back_diffs)
uint64_t homes_bytes();            // (RX_D3D12_BOUNCE_HOMES, with the homes)
void homes_made(uint64_t bytes);
Ref<ID3D12Resource> pages_buf;     // (guest memory's page table, in the GPU upload heap: the CPU writes its entries)
uint64_t* pages_cpu = nullptr;
uint64_t pool_views_used = 0;      // (made, of kPoolViewsMax: page_view)
// (RX_D3D12_MIRROR_PAGES) the page table's twin, in the GPU upload heap: a page's entry is the page table's, but into its pool's
// VRAM mirror where the pool has one and no GPU work wrote the page (mirror_pages_range). With it, each pool view's buffer and
// range (page_view) with its mirror's view, when there is one. A draw's push block points at the twin when its list's switch
// is on (push_block)
Ref<ID3D12Resource> mirror_pages_buf;
uint64_t* mirror_pages_cpu = nullptr;
// (the page table's entries as the CPU wrote them, beside the table, which is in the GPU upload heap: write-combined, slow to read
// back. Reserved with VirtualAlloc and committed on demand so untouched windows cost no RAM: d3d_memory.cpp pages_map/pages_unmap)
uint64_t* pages_shadow = nullptr;
uint64_t pages_shadow_bytes = 0;
uint64_t pages_shadow_committed_bytes = 0;
uint32_t views_cap = kViews;
struct PoolView {
    ID3D12Resource* buf = nullptr;
    uint64_t offset = 0, bytes = 0;
    uint64_t mirror = 0;   // (the view slot of the same bytes of the pool's mirror; 0: none)
    // (not 0: the twin keeps the pool until the GPU passed this value, the list open when the mirror's view was written. A
    // list that began before may hold the slot's old view in a GPU cache line it read for a neighbour: mirror_pages_due)
    uint64_t mirror_at = 0;
};
std::vector<PoolView> pool_views;   // (by slot - kPoolViews)
// (the pool views given back as their pools closed, page_view_free: taken again once all kPoolViewsMax were made and the GPU passed
// the list open when their null view was written, as a list in flight may hold a slot's old view in a GPU cache line it read for a
// neighbour, mirror_pages_due)
std::vector<uint64_t> pool_views_free;
std::vector<std::pair<uint64_t, uint64_t>> pool_views_cooling;   // (the open list's value then, the slot)
// (mirrors made whose views the twin takes once the GPU passed `at`: their guest ranges, mirror_pages_due)
struct TwinDue {
    uint64_t at, lo, hi;
};
std::vector<TwinDue> mirror_twin_due;
std::vector<uint64_t> mirror_views_free;   // (slots from kMirrorViews no entry points into)
std::vector<std::pair<uint64_t, uint64_t>> mirror_views_dying;   // (a slot given up, free once the GPU passed this timeline value)
uint64_t mirror_views_made = 0;   // (of kMirrorViewsMax)
// (RX_D3D12_BLOCKS: the counts the patched shader adds to, at view slot kBlocksView; and their copies before and after the draw
// log's frame's first dispatch of the program, which draw_log_after reads once the GPU ran it)
Ref<ID3D12Resource> blocks_buf, blocks_seen;
const uint32_t* blocks_seen_map = nullptr;
// (RX_D3D12_PROBE: the values the patched shader stores, at view slot kProbeView; filled with kProbeUnset from probe_fill before
// that dispatch, copied to probe_seen after it)
Ref<ID3D12Resource> probe_buf, probe_fill, probe_seen;
const uint32_t* probe_seen_map = nullptr;
constexpr uint64_t kProbeBytes = (uint64_t)kProbesMax * kProbeThreads * 4;
bool blocks_copied = false;
int blocks_number = 0;
uint8_t* storage_cpu = nullptr;
uint8_t* upload_cpu = nullptr;
D3D12_GPU_VIRTUAL_ADDRESS upload_va = 0;
uint8_t* upload_vram_cpu = nullptr;
D3D12_GPU_VIRTUAL_ADDRESS upload_vram_va = 0;
Ref<ID3D12DescriptorHeap> view_heap, samp_heaps[kSamplerHeaps];
ID3D12DescriptorHeap* samp_heap = nullptr;   // (the sampler heap in use: samp_cpu and samp_gpu are its start)
UINT view_step = 0, samp_step = 0;
D3D12_CPU_DESCRIPTOR_HANDLE view_cpu{}, samp_cpu{};
D3D12_GPU_DESCRIPTOR_HANDLE view_gpu{}, samp_gpu{};
Ref<ID3D12RootSignature> root_graphics, root_compute;
std::atomic<ID3D12RootSignature*> early_root{nullptr};   // (root_compute once setup made it: pipelines_early's, on the workers)
uint64_t root_hashes[2];   // (make_root's: the graphics and the compute root signature's bytes hashed, for the pipeline store)
Ref<ID3D12Resource> constants_buf;   // (the unset attributes' (0, 0, 0, 1), as float, unsigned and signed)
D3D12_CPU_DESCRIPTOR_HANDLE null_rtv{};
bool ready = false, given_up = false;
uint64_t flushes = 0;          // (sends of the open list: the heaps and root signatures are set again on the next one)
uint64_t heaps_set_at = ~0ull, graphics_root_at = ~0ull, compute_root_at = ~0ull;
// (set_pso, set_topology) the pipeline and the primitive topology the open list has, set when the flushes count was the _at one:
// a draw or a dispatch that wants the ones the list has records neither again (SetPipelineState: the replay's dearest call)
ID3D12PipelineState* pso_set = nullptr;
D3D12_PRIMITIVE_TOPOLOGY topology_set = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
uint64_t pso_at = ~0ull, topology_at = ~0ull;
int64_t st_pso_sets = 0, st_pso_kept = 0;   // (rings_line's window: pipelines set, and kept as the list had them)
uint64_t copied_at = ~0ull;    // (the flushes count of the list a copy was recorded on since its last draw: copy_split)
int64_t st_splits = 0, st_splits_bare = 0;   // (rings_line's window: lists sent before a draw for a copy, of draws with no global memory)
// (replay_mu) The open list is being sent on the way (OnTheWay: copy_split, send_if_long), at no submit's end, stop at a wait or
// present: nothing waits for its fence, and the CPU writes nothing the next list reads before it is recorded
// (draws_list_closing, RX_D3D12_KEEP_LIVE)
bool on_the_way = false;
// (rings_line's window) lists sent on the way, the homes kept live past them (RX_D3D12_KEEP_LIVE), the draws' geometry over a
// live copy (copied from guest memory: geometry_in_place)
int64_t st_lists_on_the_way = 0, st_kept_live = 0, st_geo_live = 0;
int64_t st_idle_sends = 0;   // (rings_line's window: lists sent on the way for an idle GPU, RX_D3D12_SEND_IDLE)
struct OnTheWay {
    OnTheWay() { on_the_way = true; }
    ~OnTheWay() { on_the_way = false; }
    OnTheWay(const OnTheWay&) = delete;
    OnTheWay& operator=(const OnTheWay&) = delete;
};

std::atomic<int64_t> st_drawn{0}, st_no_program{0}, st_no_pipeline{0}, st_other{0}, st_sampler_resets{0}, st_stubbed{0};
std::atomic<int64_t> st_mesh_fallback{0};   // (mesh draws drawn: rings_line's)
// (rings_line's window) mesh batches recorded, their members, why each ended (mesh_batch_emit); the mesh draws the fallback drew
// on their own while batches were on, for a stage that writes memory or targets in other states
enum BatchEnd { kEndOther, kEndTargets, kEndFull, kEndPayload, kBatchEnds };
int64_t st_batches = 0, st_batched = 0, st_batch_ends[kBatchEnds]{}, st_alone_writes = 0, st_alone_states = 0;
std::atomic<int64_t> st_pending{0};   // (left out while their program or pipeline was made)
int64_t st_colour_feedback = 0;   // (draws that sample a colour target at the level they write into it: rings_line's window)
int64_t st_table_live = 0, st_table_all = 0;   // (handle tables' elements that are the game's, and all: d3d_handle_table.h)
int64_t st_colour_copied = 0;     // (those that sampled a copy of it: RX_D3D12_FEEDBACK_COPY)

/// (replay_mu) The switches HOS_AB may flip within a run (host/hos_ab.c, asked through host->ab_value), read
/// once a command list (flushes): RX_D3D12_WHOLE_CBUFS, RX_D3D12_SEND_EVERY, RX_D3D12_UPLOAD_VRAM, RX_D3D12_MIRRORS,
/// RX_D3D12_POINTER_MARKS, RX_D3D12_STORE_MARKS, RX_D3D12_BACK_MARKS, RX_D3D12_KEEP_LIVE, RX_D3D12_SEND_IDLE,
/// RX_D3D12_GP_TABLE_DRAWS and RX_D3D12_MEMOS. A list's draws all see one value, so
/// what it keeps for
/// its later draws (BankCache, CbufCopy: nothing
/// past the list) is made under one. The environment's values with no A/B, in its warm-up and on side 0, and from a host without
/// ab_value
struct ListSwitches {
    uint64_t list = ~0ull;
    bool whole_cbufs = false;
    int send_every = 256;
    bool upload_vram = false;
    bool mirrors = true;   // (RX_D3D12_MIRRORS, on unless =0: where its reads go, mirror_read)
    bool pointer_marks = false;  // (RX_D3D12_POINTER_MARKS=1: the pointer tables' pools' marks, gpu_wrote)
    bool store_marks = true;     // (RX_D3D12_STORE_MARKS, a diagnosis, on unless =0: the marks of stages that store global memory)
    bool back_marks = true;      // (RX_D3D12_BACK_MARKS, a diagnosis, on unless =0: the marks of live copies going back written)
    bool keep_live = false;      // (RX_D3D12_KEEP_LIVE=1: the bounce's homes live past the list when it is sent on the way)
    int send_idle = 0;           // (RX_D3D12_SEND_IDLE=n: the list sent once it holds n draws while the GPU is idle; 0 never)
    int gp_draws = 0;            // (RX_D3D12_GP_TABLE_DRAWS, with RX_D3D12_GP_TABLE=3: 0 the rule, 1 every draw searches, 2 every
                                 // draw reads the table alone, push_block)
    int memos = 63;              // (RX_D3D12_MEMOS: memos_now)
};
const ListSwitches& list_switches() {
    static const bool whole = env_on("RX_D3D12_WHOLE_CBUFS"), vram = env_on("RX_D3D12_UPLOAD_VRAM");
    static const int every = getenv("RX_D3D12_SEND_EVERY") ? std::max(0, atoi(getenv("RX_D3D12_SEND_EVERY"))) : 256;
    static const bool mirror = env_int("RX_D3D12_MIRRORS", 1) != 0, pointers = env_int("RX_D3D12_POINTER_MARKS", 0) != 0;
    static const bool stores = env_int("RX_D3D12_STORE_MARKS", 1) != 0, backs = env_int("RX_D3D12_BACK_MARKS", 1) != 0;
    // (with the recorder on, RX_D3D12_RECORDER's default: the list sent once it holds 12 draws while the GPU is idle,
    // docs/d3d12.md section 6. The homes go back at every list's end unless RX_D3D12_KEEP_LIVE=1: kept live past a list
    // sent on the way, one could stay live past a submit's end with no list open, and nothing sent it back before the
    // retirer said the submit was done; section 5.1)
    static const bool recorder = env_int("RX_D3D12_RECORDER", 1) != 0;
    static const bool keep = env_int("RX_D3D12_KEEP_LIVE", 0) != 0;
    static const int idle = std::max(0, env_int("RX_D3D12_SEND_IDLE", recorder ? 12 : 0));
    static const int gp_draws = std::min(2, std::max(0, env_int("RX_D3D12_GP_TABLE_DRAWS", 0)));
    static const int memos = env_int("RX_D3D12_MEMOS", 63) & 63;
    static ListSwitches w;
    if (w.list != flushes) {
        const bool ab = host && host->ab_value;
        w.list = flushes;
        w.whole_cbufs = ab ? host->ab_value("RX_D3D12_WHOLE_CBUFS", whole) != 0 : whole;
        w.send_every = ab ? std::max(0, host->ab_value("RX_D3D12_SEND_EVERY", every)) : every;
        w.upload_vram = ab ? host->ab_value("RX_D3D12_UPLOAD_VRAM", vram) != 0 : vram;
        w.mirrors = ab ? host->ab_value("RX_D3D12_MIRRORS", mirror) != 0 : mirror;
        w.pointer_marks = ab ? host->ab_value("RX_D3D12_POINTER_MARKS", pointers) != 0 : pointers;
        w.store_marks = ab ? host->ab_value("RX_D3D12_STORE_MARKS", stores) != 0 : stores;
        w.back_marks = ab ? host->ab_value("RX_D3D12_BACK_MARKS", backs) != 0 : backs;
        w.keep_live = ab ? host->ab_value("RX_D3D12_KEEP_LIVE", keep) != 0 : keep;
        w.send_idle = ab ? std::max(0, host->ab_value("RX_D3D12_SEND_IDLE", idle)) : idle;
        w.gp_draws = ab ? std::min(2, std::max(0, host->ab_value("RX_D3D12_GP_TABLE_DRAWS", gp_draws))) : gp_draws;
        w.memos = (ab ? host->ab_value("RX_D3D12_MEMOS", memos) : memos) & 63;
        memos_now.store(w.memos, std::memory_order_relaxed);
    }
    return w;
}

// (the VRAM mirrors: below)
bool mirrors_wanted();

/// Whether setup makes the page table's twin over the VRAM mirrors (RX_D3D12_MIRROR_PAGES): the switch on (unless =0), or HOS_AB
/// flipping it, with the mirrors wanted. Never when shaders may store through the page table (RX_VK_FOLLOW_STORES): a store into a
/// mirror would not reach guest memory
bool mirror_pages_wanted() {
    static const bool v = [] {
        const char* ab = getenv("HOS_AB");
        const bool w = (env_int("RX_D3D12_MIRROR_PAGES", 1) != 0 || (ab && !strncmp(ab, "RX_D3D12_MIRROR_PAGES=", 22))) &&
                       !env_on("RX_VK_FOLLOW_STORES") && mirrors_wanted();
        return w;
    }();
    return v;
}

/// On unless RX_D3D12_MIRROR_PAGES=0: a draw's pointers that no bound buffer holds are followed through the page table's twin,
/// into the VRAM mirrors where their pages have them (measured, docs/d3d12.md section 5.2). Read once a list, so HOS_AB may flip
/// it; the twin is kept either way, and on a list whose RX_D3D12_MIRRORS is off the page table is read
bool mirror_pages_on() {
    static const bool env = env_int("RX_D3D12_MIRROR_PAGES", 1) != 0;
    static uint64_t at = ~0ull;
    static bool on = false;
    if (at != flushes) {
        at = flushes;
        const bool ab = host && host->ab_value;
        on = mirror_pages_cpu && list_switches().mirrors && (ab ? host->ab_value("RX_D3D12_MIRROR_PAGES", env) != 0 : env);
    }
    return on;
}
uint64_t mirror_mark(uint64_t lo, uint64_t hi);   // (guest memory GPU work writes: reads over it stay in place)
void mark_back(uint64_t lo, uint64_t hi);         // (a live copy going back written: back_mark, counted)
// (a storage buffer a stage may store through, marked before a view reads a mirror: mirror_mark, or pointer_mark)
void mark_view(const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k, uint64_t lo, uint64_t hi, uint64_t key);
void mirrors_collected(uint32_t before);      // (the CPU's writes a collection found, copied in)

/// Whether setup makes the upload ring in VRAM, RX_D3D12_UPLOAD_VRAM's: the switch on, or HOS_AB flipping it (its text starts
/// with the switch's name, host/hos_ab.c ab_parse), whichever side wants it
bool upload_vram_wanted() {
    const char* ab = getenv("HOS_AB");
    return env_on("RX_D3D12_UPLOAD_VRAM") || (ab && !strncmp(ab, "RX_D3D12_UPLOAD_VRAM=", 21));
}

/// Heap k of the samplers' takes the new tables (samp_cpu), and the lists bind it from the next one on (set_heaps)
void sampler_heap_use(uint32_t k) {
    samp_heap = samp_heaps[k].get();
    samp_cpu = cpu_start(samp_heap);
    samp_gpu = gpu_start(samp_heap);
}

// Buffers whose state the command lists change: the pools opened in place (storage buffers, indirect arguments) and the indirect
// arguments' copies. A buffer's state decays to COMMON when the command list it was used in has run, and its first use in the
// next promotes it without a barrier; a later use another way in the same list takes a transition, which also orders it after
// the earlier one (a pass's stores before the copy of the arguments it wrote)
struct BufferUse {
    uint64_t list = ~0ull;   // (the flushes count of the list the state is of)
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};
std::unordered_map<ID3D12Resource*, BufferUse> buffer_uses;
/// A pool a draw reads its indices and vertices from where they are (geometry_in_place): one read state for both, so that draw
/// after draw takes no transition
constexpr D3D12_RESOURCE_STATES kGeometryRead = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER;

/// The transition r's use in state `to` takes on the open list, its state kept as made: false when it takes none (its state
/// already, or its first use on the list, promoted from COMMON)
bool buffer_transition(ID3D12Resource* r, D3D12_RESOURCE_STATES to, D3D12_RESOURCE_BARRIER* out) {
    BufferUse& u = buffer_uses[r];
    if (u.list != flushes) u.list = flushes, u.state = D3D12_RESOURCE_STATE_COMMON;
    if (u.state == to) return false;
    const D3D12_RESOURCE_STATES from = u.state;
    u.state = to;
    if (from == D3D12_RESOURCE_STATE_COMMON) return false;
    const bool geo_storage = (from == kGeometryRead && to == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ||
                             (from == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && to == kGeometryRead);
    count_barriers(geo_storage ? kBarrierGeoStorage : kBarrierBuffer, 1);
    *out = D3D12_RESOURCE_BARRIER{};
    out->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    out->Transition.pResource = r;
    out->Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    out->Transition.StateBefore = from;
    out->Transition.StateAfter = to;
    return true;
}

void buffer_use(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b;
    if (buffer_transition(r, to, &b)) l->ResourceBarrier(1, &b);
}

/// buffer_use on the open list, asked for only when the use takes a transition: one that takes none leaves a mesh batch
/// waiting (cmd records it first)
void buffer_use_now(ID3D12Resource* r, D3D12_RESOURCE_STATES to) {
    const BufferUse* u = nullptr;
    if (const auto it = buffer_uses.find(r); it != buffer_uses.end() && it->second.list == flushes) u = &it->second;
    if (!u || u->state == to || u->state == D3D12_RESOURCE_STATE_COMMON) {   // (none: kept as buffer_use keeps it)
        D3D12_RESOURCE_BARRIER none;
        buffer_transition(r, to, &none);
        return;
    }
    if (ID3D12GraphicsCommandList* l = cmd()) buffer_use(l, r, to);
}

void blocks_copy(ID3D12GraphicsCommandList* l, int half) {
    buffer_use(l, blocks_buf.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
    l->CopyBufferRegion(blocks_seen.get(), half * kBlocksMax * 4, blocks_buf.get(), 0, kBlocksMax * 4);
    buffer_use(l, blocks_buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!probe_buf.get()) return;
    if (half == 0) {   // (RX_D3D12_PROBE: kProbeUnset everywhere before, the values after)
        buffer_use(l, probe_buf.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(probe_buf.get(), 0, probe_fill.get(), 0, kProbeBytes);
    } else {
        buffer_use(l, probe_buf.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(probe_seen.get(), 0, probe_buf.get(), 0, kProbeBytes);
    }
    buffer_use(l, probe_buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

// (RX_D3D12_LOG_DRAWS=<n>) the draws and dispatches recorded after the n-th present, RX_D3D12_LOG_DRAWS_MAX (400) at most: what
// each binds, and why one is left out; the frame's targets, clears and texture copies between them (d3d_replay.cpp)
std::atomic<int64_t> log_at{-2};   // (-2: not read yet)
std::atomic<int64_t> order_at{-1}; // (RX_D3D12_DRAW_ORDER_KEY: the frame after the key's draw)
std::atomic<int64_t> draw_log_trigger{-1}; // (RX_D3D12_LOG_DRAWS_KEY: the frame after the key's draw)
std::atomic<int> order_count{0};
int64_t log_frame() {
    if (int64_t t = draw_log_trigger.load(); t >= 0) return t;
    int64_t n = log_at.load();
    if (n == -2) {
        const char* e = getenv("RX_D3D12_LOG_DRAWS");
        n = e && *e ? (int64_t)atoll(e) : (int64_t)-1;
        log_at = n;
    }
    return n;
}
int log_max() {
    static const int n = [] {
        const char* e = getenv("RX_D3D12_LOG_DRAWS_MAX");
        return e && *e ? std::max(atoi(e), 1) : 0;
    }();
    return n ? n : 400;
}
thread_local std::string* dlog;       // (while a draw or a dispatch is logged: its textures, as they were bound)
thread_local const char* left_why;    // (why the last one was left out)
int logged_draws;                     // (replay_mu)
bool logging_now() {
    if (log_frame() < 0 || logged_draws >= log_max()) return false;
    int64_t p = 0;
    frame_info(&p, nullptr, nullptr, nullptr);
    return p == log_frame();
}
WhyCount left_whys;     // (left_out_why)
WhyCount left_lately;   // (left_out_lately)
bool left(std::atomic<int64_t>& counter, const char* why) {
    counter++, left_whys.note(why), left_lately.note(why);
    left_why = why;
    return false;
}
/// Left out while its program's back half or its pipeline is made on the workers: counted in work_report's line by kind (a draw,
/// may_leave_out; a dispatch, dispatch_pipe_ready; a mesh draw, mesh_pipes_ready)
bool left_pending(const char* why, Work kind = kWorkLeftPending) {
    work_add(kind, 0);
    return left(st_pending, why);
}

/// (the draw log) which of a program's stages reach guest memory through pointers outside their storage buffers (Eden's global
/// memory: through the guest pages, 0 here, so those loads read 0 and those stores are dropped)
void log_global_memory(const Program& p) {
    if (!dlog) return;
    std::string g;
    const auto add = [&](const std::vector<Stage>& stages) {
        for (const Stage& st : stages)
            if (st.info.uses_global_memory) g += " " + std::to_string(st.nvn_stage) + (st.info.stores_global_memory ? " (stores)" : "");
    };
    add(p.stages);
    add(p.mesh_cs);
    if (!g.empty()) *dlog += " global memory in NVN stages" + g + ";";
}

// (a slot of the view ring)
D3D12_CPU_DESCRIPTOR_HANDLE view_at(uint64_t slot) { return {view_cpu.ptr + (SIZE_T)(slot + kReservedViews) * view_step}; }
D3D12_GPU_DESCRIPTOR_HANDLE view_gpu_at(uint64_t slot) { return {view_gpu.ptr + (slot + kReservedViews) * view_step}; }

/// n bytes of the upload ring: where the CPU writes them, and their GPU address (null: none). A draw's constants, vertices and
/// indices: from the ring in VRAM on a list of RX_D3D12_UPLOAD_VRAM's (list_switches), when there is one
uint8_t* upload_take(uint64_t n, uint64_t align, D3D12_GPU_VIRTUAL_ADDRESS* va) {
    const bool vram = upload_vram.size && list_switches().upload_vram;
    const uint64_t at = (vram ? upload_vram : upload).alloc(n, align);
    if (at == kNone) return nullptr;
    *va = (vram ? upload_vram_va : upload_va) + at;
    return (vram ? upload_vram_cpu : upload_cpu) + at;
}

// ---------------------------------------------------------------- setup

/// A root signature: the push block and Mesa's runtime data, then each stage's four tables, as set_stage_tables sets them. The
/// graphics one's stages: vertex, fragment; the compute one's: its one. Below shader model 6.6, last, the whole view heap as
/// one table: what the stages follow guest pointers through (d3d_pointer_table.h)
ID3D12RootSignature* make_root(bool compute) {
    D3D12_DESCRIPTOR_RANGE1 ranges[2][kTables]{};
    D3D12_ROOT_PARAMETER1 params[2 + 2 * kTables + 1]{};
    UINT n = 0;
    for (UINT space : {kPushSpace, kRuntimeSpace}) {
        D3D12_ROOT_PARAMETER1& p = params[n++];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        p.Constants.ShaderRegister = 0;
        p.Constants.RegisterSpace = space;
        p.Constants.Num32BitValues = space == kPushSpace ? kPushWords : kRuntimeWords;
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    const D3D12_SHADER_VISIBILITY vis[2] = {compute ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_VERTEX,
                                            D3D12_SHADER_VISIBILITY_PIXEL};
    const D3D12_DESCRIPTOR_RANGE_TYPE types[kTables] = {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                                       D3D12_DESCRIPTOR_RANGE_TYPE_UAV, D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER};
    for (int st = 0; st < (compute ? 1 : 2); st++)
        for (UINT c = 0; c < kTables; c++) {
            D3D12_DESCRIPTOR_RANGE1& r = ranges[st][c];
            r.RangeType = types[c];
            r.NumDescriptors = UINT_MAX;   // (unbounded: each draw's table is as long as its program needs)
            r.BaseShaderRegister = 0;
            r.RegisterSpace = kClassSpace[c];
            // (written per draw, and only the registers the program reads: none of them static. The constant buffers' data
            // left static, root signature 1.1's default, measured the same: docs/d3d12.md section 4)
            r.Flags = c == 3 ? D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE
                             : D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            r.OffsetInDescriptorsFromTableStart = 0;
            D3D12_ROOT_PARAMETER1& p = params[n++];
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p.DescriptorTable.NumDescriptorRanges = 1;
            p.DescriptorTable.pDescriptorRanges = &r;
            p.ShaderVisibility = vis[st];
        }
    D3D12_DESCRIPTOR_RANGE1 pointers{};
    if (!dev.caps.heap_indexed) {
        pointers.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        pointers.NumDescriptors = UINT_MAX;
        pointers.RegisterSpace = kPointerSpace;
        pointers.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
        D3D12_ROOT_PARAMETER1& p = params[n++];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p.DescriptorTable.NumDescriptorRanges = 1;
        p.DescriptorTable.pDescriptorRanges = &pointers;
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC d{};
    d.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    d.Desc_1_1.NumParameters = n;
    d.Desc_1_1.pParameters = params;
    d.Desc_1_1.Flags = compute ? D3D12_ROOT_SIGNATURE_FLAG_NONE
                               : D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                                     D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT;
    // (heap indexing: Mesa's lowered pointers, kReservedViews. Refused by an adapter below shader model 6.6)
    if (dev.caps.heap_indexed) d.Desc_1_1.Flags |= D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
    const char* kind = compute ? "compute" : "graphics";
    Ref<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeVersionedRootSignature(&d, blob.put(), err.put()))) {
        logf("d3d12: draws: the %s root signature does not serialize: %s", kind, err ? (const char*)err->GetBufferPointer() : "?");
        return nullptr;
    }
    root_hashes[compute] = hash_bytes(blob->GetBufferPointer(), blob->GetBufferSize());
    ID3D12RootSignature* rs = nullptr;
    if (!device_ok(dev.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rs)),
                   "CreateRootSignature"))
        return nullptr;
    name_object(rs, "the %s root signature", kind);
    return rs;
}

}  // namespace

bool roots_ready() {
    if (early_root.load(std::memory_order_acquire)) return true;
    depth_bias_bits = env_int("RX_D3D12_BIAS_BITS", 0);
    root_graphics.p = make_root(false);
    root_compute.p = make_root(true);
    if (!root_graphics || !root_compute) return false;
    early_root.store(root_compute.get(), std::memory_order_release);   // (pipelines_early's, on the workers)
    return true;
}

namespace {

/// Memory the CPU writes and the shaders read and write: the GPU upload heap, else (no resizable BAR, or the console) system
/// memory, written past the CPU's caches. RX_D3D12_NO_GPU_UPLOAD=1: as where there is none
D3D12_HEAP_PROPERTIES shared_heap() {
    static const bool upload = [] {
        D3D12_FEATURE_DATA_D3D12_OPTIONS16 o{};
        return !env_on("RX_D3D12_NO_GPU_UPLOAD") &&
               SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &o, sizeof o)) && o.GPUUploadHeapSupported;
    }();
    D3D12_HEAP_PROPERTIES p{};
    p.Type = upload ? D3D12_HEAP_TYPE_GPU_UPLOAD : D3D12_HEAP_TYPE_CUSTOM;
    if (!upload) p.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE, p.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    return p;
}

/// Whether the host can run a narrower wave than the guest's 32 lanes. RX_D3D12_FAKE_WAVES can exercise this gate on
/// a wider adapter.
bool narrow_wave() {
    return dev.caps.wave_min < 32;
}

bool setup() {
    if (ready) return true;
    if (given_up || dev.lost) return false;
    given_up = true;   // (until all of it stands)
    if (dev.caps.binding_tier < 3) {
        logf("d3d12: draws: resource binding tier %d: the unbounded tables need tier 3; nothing is drawn", dev.caps.binding_tier);
        return false;
    }
    // (Series S reports shader model 6.4: no 64-bit atomics on raw buffers. The Market shaders were measured to
    // translate at 6.4; 64-bit atomics would need a fallback if a program uses them. RX_D3D12_REQUIRE_SM66=1 keeps
    // the old stricter gate for comparison.)
    const uint32_t needed_sm = env_on("RX_D3D12_REQUIRE_SM66") ? 6u : 4u;
    if (dev.caps.shader_model_minor < needed_sm) {
        logf("d3d12: draws: shader model 6.%d: the draws need 6.%u; nothing is drawn", dev.caps.shader_model_minor, needed_sm);
        return false;
    }
    // (the guest's warps are 32 lanes. A narrower host wave cannot hold one: the stages that use guest warp operations
    // are left out until the compute rasteriser covers them, while the rest draw with the host rasteriser. A wider range
    // is accepted as partitioned guest warps (d3d_shader.cpp). RX_D3D12_STRICT_WAVES=1 requires exactly 32)
    const bool narrow = narrow_wave();
    const bool wider = dev.caps.wave_max > 32;
    if (env_on("RX_D3D12_STRICT_WAVES") && (narrow || wider)) {
        logf("d3d12: draws: waves of %u to %u lanes: RX_D3D12_STRICT_WAVES=1 needs exactly 32; nothing is drawn",
             dev.caps.wave_min, dev.caps.wave_max);
        return false;
    }
    if (narrow && !wave16_renderer_selected()) {
        logf("d3d12: draws: waves of %u to %u lanes: Direct3D 12 needs 32; the separate wave16 renderer is off; nothing is drawn",
             dev.caps.wave_min, dev.caps.wave_max);
        return false;
    }
    if (narrow)
        logf("d3d12: draws: waves of %u to %u lanes: the separate wave16 compute renderer is on",
             dev.caps.wave_min, dev.caps.wave_max);
    if (wider)
        logf("d3d12: draws: waves of %u to %u lanes: the guest's 32-lane warps are lowered as partitioned guest warps "
             "(RX_D3D12_STRICT_WAVES=1 refuses these adapters)",
             dev.caps.wave_min, dev.caps.wave_max);
    const uint64_t upload_bytes = (uint64_t)std::clamp(env_int("RX_D3D12_UPLOAD_MB", (int)(kUploadBytes >> 20)), 8, 512) << 20;
    const uint64_t storage_bytes = (uint64_t)std::clamp(env_int("RX_D3D12_STORAGE_MB", (int)(kStorageBytes >> 20)), 4, 256) << 20;
    const uint64_t bounce_bytes = (uint64_t)std::clamp(env_int("RX_D3D12_BOUNCE_MB", (int)(kBounceBytes >> 20)), 4, 512) << 20;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = upload_bytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(upload_buf.put())),
                   "CreateCommittedResource (the upload ring)"))
        return false;
    name_object(upload_buf.get(), "the upload ring");
    const D3D12_RANGE none{0, 0};
    if (!device_ok(upload_buf->Map(0, &none, reinterpret_cast<void**>(&upload_cpu)), "Map (the upload ring)")) return false;
    upload_va = upload_buf->GetGPUVirtualAddress();
    upload.size = upload_bytes;
    {   // (storage buffers: snapshots of the guest memory they name, which the shaders read through raw UAVs. A UAV needs a heap
        // the GPU may write, and the GPU upload heap (resizable BAR) is one the CPU writes too; without it, system memory the
        // GPU may write, which is the console's one memory)
        D3D12_FEATURE_DATA_D3D12_OPTIONS16 o16{};
        dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &o16, sizeof o16);
        {
            const D3D12_HEAP_PROPERTIES gp = shared_heap();
            D3D12_RESOURCE_DESC sd = rd;
            sd.Width = storage_bytes;
            sd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (SUCCEEDED(dev.dev->CreateCommittedResource(&gp, D3D12_HEAP_FLAG_NONE, &sd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(storage_buf.put()))) &&
                SUCCEEDED(storage_buf->Map(0, &none, reinterpret_cast<void**>(&storage_cpu))))
                storage.size = storage_bytes, name_object(storage_buf.get(), "the storage ring");
            else
                storage_buf.reset(), storage_cpu = nullptr;
        }
        if (!storage.size) logf("d3d12: draws: no memory the CPU and the GPU both write: the shaders' storage buffers read 0");
        // (RX_D3D12_UPLOAD_VRAM: a second upload ring there, for the lists that take a draw's constants, vertices and indices
        // from VRAM, as the Vulkan back end's streams are where the card has resizable BAR)
        if (upload_vram_wanted()) {
            D3D12_HEAP_PROPERTIES gp{};
            gp.Type = D3D12_HEAP_TYPE_GPU_UPLOAD;
            if (o16.GPUUploadHeapSupported &&
                SUCCEEDED(dev.dev->CreateCommittedResource(&gp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(upload_vram_buf.put()))) &&
                SUCCEEDED(upload_vram_buf->Map(0, &none, reinterpret_cast<void**>(&upload_vram_cpu)))) {
                upload_vram_va = upload_vram_buf->GetGPUVirtualAddress();
                upload_vram.size = upload_bytes;
                name_object(upload_vram_buf.get(), "the upload ring in VRAM");
                logf("d3d12: draws: RX_D3D12_UPLOAD_VRAM: an upload ring of %llu MB in VRAM (a GPU upload heap) for the lists "
                     "that take it", (unsigned long long)(upload_bytes >> 20));
            } else {
                upload_vram_buf.reset(), upload_vram_cpu = nullptr;
                logf("d3d12: draws: RX_D3D12_UPLOAD_VRAM: no GPU upload heap here: every list takes system memory");
            }
        }
    }
    {   // (the bounce ring: without it, storage buffers that atomics write stay in place)
        D3D12_HEAP_PROPERTIES dp{};
        dp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC bd = rd;
        bd.Width = bounce_bytes;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (SUCCEEDED(dev.dev->CreateCommittedResource(&dp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                       IID_PPV_ARGS(bounce_buf.put()))))
            bounce.size = bounce_bytes, name_object(bounce_buf.get(), "the bounce ring (storage buffers that atomics write)");
        bd.Width = homes_bytes();
        if (bd.Width && bounce.size &&
            SUCCEEDED(dev.dev->CreateCommittedResource(&dp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                       IID_PPV_ARGS(home_buf.put()))))
            homes_made(bd.Width), name_object(home_buf.get(), "the bounce's homes");
    }

    rd.Width = 256;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(constants_buf.put())),
                   "CreateCommittedResource (the attributes' constants)"))
        return false;
    {
        uint32_t* c = nullptr;
        if (!device_ok(constants_buf->Map(0, &none, reinterpret_cast<void**>(&c)), "Map (the attributes' constants)")) return false;
        const uint32_t words[12] = {0, 0, 0, 0x3F800000u, 0, 0, 0, 1, 0, 0, 0, 1};   // (float, unsigned, signed (0, 0, 0, 1))
        std::memcpy(c, words, sizeof words);
        constants_buf->Unmap(0, nullptr);
    }

    views_cap = (uint32_t)std::clamp(env_int("RX_D3D12_VIEWS", (int)kViews), 65536, (int)kViews);
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = views_cap;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(view_heap.put())), "CreateDescriptorHeap (views)")) return false;
    name_object(view_heap.get(), "the shaders' views");
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    hd.NumDescriptors = kSamplers;
    for (uint32_t k = 0; k < kSamplerHeaps; k++) {
        if (!device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(samp_heaps[k].put())), "CreateDescriptorHeap (samplers)"))
            return false;
        name_object(samp_heaps[k].get(), "the shaders' samplers (heap %u)", (unsigned)k);
    }
    view_step = dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    samp_step = dev.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    view_cpu = cpu_start(view_heap.get());
    view_gpu = gpu_start(view_heap.get());
    sampler_heap_use(0);
    views.size = views_cap - kReservedViews;
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        view_uav(nullptr, nullptr, &u, view_cpu);   // (slot 0)
    }
    // Guest memory's page table (gpu/vk/vk_memory.cpp memory_guest_pages; page_table_census.h's two windows): a 4 KB page's entry
    // is Mesa's pointer into a view of the pool opened in place that holds it (page_view); 0: none, and the shader reads 0 as
    // before. In the GPU upload heap, zeroed as it is made; d3d_memory.cpp writes a pool's entries when it opens, and they go back
    // to 0 when it closes, once the game freed it and nothing in flight reads them (pools_present). Without the entries of the last
    // window, NVN's virtual pools: none of those opens in place here, and a raw view reads 0 past its end. RX_D3D12_NO_FOLLOW=1: no table
    if (storage.size && !env_on("RX_D3D12_NO_FOLLOW")) {
        const D3D12_HEAP_PROPERTIES gp = shared_heap();
        D3D12_RESOURCE_DESC pd = rd;
        pd.Width = kPagesHeld * 8;
        pd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (SUCCEEDED(dev.dev->CreateCommittedResource(&gp, D3D12_HEAP_FLAG_NONE, &pd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                       IID_PPV_ARGS(pages_buf.put()))) &&
            SUCCEEDED(pages_buf->Map(0, &none, reinterpret_cast<void**>(&pages_cpu)))) {
            name_object(pages_buf.get(), "guest memory's page table");
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.Format = DXGI_FORMAT_R32_TYPELESS;
            u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            u.Buffer.NumElements = (UINT)(pd.Width / 4);
            u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            view_uav(pages_buf.get(), nullptr, &u, {view_cpu.ptr + (SIZE_T)kPagesView * view_step});
            pages_shadow_bytes = kPagesHeld * 8;
            pages_shadow = static_cast<uint64_t*>(VirtualAlloc(nullptr, (SIZE_T)pages_shadow_bytes, MEM_RESERVE, PAGE_READWRITE));
            pages_shadow_committed_bytes = 0;
            if (!pages_shadow)
                logf("d3d12: draws: could not reserve guest memory's shadow page table (%llu MB)",
                     (unsigned long long)(pages_shadow_bytes >> 20));
            logf("d3d12: draws: guest memory's page table made (%llu MB; shadow reserved on demand): shaders follow pointers into the pools opened in place",
                 (unsigned long long)(pd.Width >> 20));
            if (mirror_pages_wanted() &&
                SUCCEEDED(dev.dev->CreateCommittedResource(&gp, D3D12_HEAP_FLAG_NONE, &pd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(mirror_pages_buf.put()))) &&
                SUCCEEDED(mirror_pages_buf->Map(0, &none, reinterpret_cast<void**>(&mirror_pages_cpu)))) {
                name_object(mirror_pages_buf.get(), "guest memory's page table, over the VRAM mirrors");
                view_uav(mirror_pages_buf.get(), nullptr, &u,
                                                   {view_cpu.ptr + (SIZE_T)kMirrorPagesView * view_step});
                logf("d3d12: RX_D3D12_MIRROR_PAGES: the page table's twin made (%llu MB): pointers no bound buffer holds read the "
                     "VRAM mirrors where their pages have one and no GPU work wrote them",
                     (unsigned long long)(pd.Width >> 20));
            } else if (mirror_pages_wanted()) {
                mirror_pages_buf.reset(), mirror_pages_cpu = nullptr;
                logf("d3d12: RX_D3D12_MIRROR_PAGES: the page table's twin was not made: pointers read the pools");
            }
        } else {
            pages_buf.reset(), pages_cpu = nullptr;
            logf("d3d12: draws: no page table of guest memory: pointers in no bound buffer read 0");
        }
    }
    // (RX_D3D12_BLOCKS=<program key, hex>: d3d_shader.cpp blocks_patch has each block of that program's entry point add 1 to its
    // own word here as a thread starts it, through a pointer to view slot kBlocksView. A DEFAULT heap: atomics stay on the GPU)
    if (blocks_key()) {
        D3D12_HEAP_PROPERTIES dp{};
        dp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_HEAP_PROPERTIES bp{};
        bp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC cd = rd;
        cd.Width = kBlocksMax * 4;
        cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_RESOURCE_DESC sd = rd;
        sd.Width = 2 * kBlocksMax * 4;
        sd.Flags = D3D12_RESOURCE_FLAG_NONE;
        void* m = nullptr;
        const D3D12_RANGE all{0, (SIZE_T)sd.Width};
        if (SUCCEEDED(dev.dev->CreateCommittedResource(&dp, D3D12_HEAP_FLAG_NONE, &cd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                       IID_PPV_ARGS(blocks_buf.put()))) &&
            SUCCEEDED(dev.dev->CreateCommittedResource(&bp, D3D12_HEAP_FLAG_NONE, &sd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(blocks_seen.put()))) &&
            SUCCEEDED(blocks_seen->Map(0, &all, &m))) {
            blocks_seen_map = static_cast<const uint32_t*>(m);
            name_object(blocks_buf.get(), "RX_D3D12_BLOCKS's counts");
            name_object(blocks_seen.get(), "RX_D3D12_BLOCKS's counts, copied");
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.Format = DXGI_FORMAT_R32_TYPELESS;
            u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            u.Buffer.NumElements = (UINT)kBlocksMax;
            u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            view_uav(blocks_buf.get(), nullptr, &u, {view_cpu.ptr + (SIZE_T)kBlocksView * view_step});
            logf("d3d12: draws: RX_D3D12_BLOCKS: program %016llx's shader counts the threads that start each of its blocks",
                 (unsigned long long)blocks_key());
            if (getenv("RX_D3D12_PROBE")) {   // (and stores the values RX_D3D12_PROBE names, by thread)
                D3D12_HEAP_PROPERTIES up{};
                up.Type = D3D12_HEAP_TYPE_UPLOAD;
                D3D12_RESOURCE_DESC pd = rd;
                pd.Width = kProbeBytes;
                pd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                D3D12_RESOURCE_DESC fd = rd;
                fd.Width = kProbeBytes;
                fd.Flags = D3D12_RESOURCE_FLAG_NONE;
                void* fill = nullptr;
                void* seen = nullptr;
                const D3D12_RANGE whole{0, (SIZE_T)kProbeBytes};
                if (SUCCEEDED(dev.dev->CreateCommittedResource(&dp, D3D12_HEAP_FLAG_NONE, &pd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                               IID_PPV_ARGS(probe_buf.put()))) &&
                    SUCCEEDED(dev.dev->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &fd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                               nullptr, IID_PPV_ARGS(probe_fill.put()))) &&
                    SUCCEEDED(probe_fill->Map(0, &none, &fill)) &&
                    SUCCEEDED(dev.dev->CreateCommittedResource(&bp, D3D12_HEAP_FLAG_NONE, &fd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                               IID_PPV_ARGS(probe_seen.put()))) &&
                    SUCCEEDED(probe_seen->Map(0, &whole, &seen))) {
                    std::fill_n(static_cast<uint32_t*>(fill), kProbeBytes / 4, kProbeUnset);
                    probe_seen_map = static_cast<const uint32_t*>(seen);
                    name_object(probe_buf.get(), "RX_D3D12_PROBE's values");
                    D3D12_UNORDERED_ACCESS_VIEW_DESC pu{};
                    pu.Format = DXGI_FORMAT_R32_TYPELESS;
                    pu.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
                    pu.Buffer.NumElements = (UINT)(kProbeBytes / 4);
                    pu.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
                    view_uav(probe_buf.get(), nullptr, &pu, {view_cpu.ptr + (SIZE_T)kProbeView * view_step});
                } else {
                    probe_buf.reset(), probe_fill.reset(), probe_seen.reset(), probe_seen_map = nullptr;
                    logf("d3d12: draws: RX_D3D12_PROBE: no buffer for the values");
                }
            }
        } else {
            blocks_buf.reset(), blocks_seen.reset(), blocks_seen_map = nullptr;
            logf("d3d12: draws: RX_D3D12_BLOCKS: no buffer for the counts");
        }
    }

    if (!roots_ready()) return false;

    if (!rtv_heap.alloc(&null_rtv)) return false;
    D3D12_RENDER_TARGET_VIEW_DESC nd{};
    nd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    nd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    view_rtv(nullptr, &nd, null_rtv);
    given_up = false;
    ready = true;
    char storage_msg[64];
    snprintf(storage_msg, sizeof storage_msg, "a %llu MB ring in %s", (unsigned long long)(storage.size >> 20),
             shared_heap().Type == D3D12_HEAP_TYPE_GPU_UPLOAD ? "the GPU upload heap" : "system memory");
    logf("d3d12: draws: a %llu MB upload ring, %u views, %u heaps of %u samplers; storage buffers: %s",
         (unsigned long long)(upload.size >> 20), views_cap, kSamplerHeaps, kSamplers,
         storage.size ? storage_msg : "none");
    logf("d3d12: draws: the views' heap at GPU handle %#llx (%u bytes a view), the samplers' at %#llx (%u), the upload ring at GPU "
         "address %#llx", (unsigned long long)view_gpu.ptr, view_step, (unsigned long long)samp_gpu.ptr, samp_step,
         (unsigned long long)upload_va);
    return true;
}

// ---------------------------------------------------------------- samplers

struct SamplerTables {
    // (the samplers' contents -> the table's first slot, in the heap in use: an entry of an earlier round is none. Open
    // addressing, in twice as many entries as the heap has slots, never half full: an unordered_map's nodes, freed as the heaps
    // went round, were an allocation for each table made again, 8 to 11 times a second a heap of them in the market)
    static constexpr uint32_t kEntries = 2 * kSamplers;
    static_assert((kEntries & (kEntries - 1)) == 0, "the sampler tables' entries: a power of two");
    struct Entry {
        uint64_t h = 0, round = 0;   // (round: resets + 1 when made)
        uint32_t first = 0;
    } at[kEntries];
    /// The entry of the table whose contents hash to h, or the free one it goes in
    Entry* entry(uint64_t h) {
        for (uint64_t i = (h ^ h >> 32) & (kEntries - 1);; i = (i + 1) & (kEntries - 1))
            if (at[i].round != resets + 1 || at[i].h == h) return &at[i];
    }
    uint32_t next = 0;
    uint32_t heap = 0;                      // (the heap in use)
    uint64_t left_at[kSamplerHeaps] = {};   // (each heap's last list: the GPU may read its tables until it is past that)
    uint64_t resets = 0;                    // (the heaps taken in turn: the tables taken before are in the one left)
    uint64_t waits = 0;                     // (rings_line's window: the heaps taken once the GPU was past their last list)
    int64_t wait_ns = 0;                    // (and those waits, all told)
} samplers;

/// (rings_line) The samplers made and their border colours: each distinct one, and those of samplers that sample the border (an
/// address mode of BORDER), as the game gives them
struct BorderSeen {
    uint64_t made = 0, tables = 0;   // (samplers made, in that many tables)
    std::unordered_set<uint64_t> all, sampled;
    std::unordered_set<uint64_t> distinct;   // (each sampler made, by its contents)
} borders;

bool samples_border(const D3D12_SAMPLER_DESC& d) {
    return d.AddressU == D3D12_TEXTURE_ADDRESS_MODE_BORDER || d.AddressV == D3D12_TEXTURE_ADDRESS_MODE_BORDER ||
           d.AddressW == D3D12_TEXTURE_ADDRESS_MODE_BORDER;
}

/// RX_D3D12_BORDER_COLORS=unused|static (a diagnosis): 1 a sampler that samples no border is made with a zero colour; 2 and one
/// that does, with the nearest of transparent black, opaque black and opaque white; 0 the game's colours
int border_mode() {
    static const int m = [] {
        const char* e = getenv("RX_D3D12_BORDER_COLORS");
        const int v = !e || !*e ? 0 : !strcmp(e, "unused") ? 1 : !strcmp(e, "static") ? 2 : 0;
        if (e && *e)
            logf("d3d12: RX_D3D12_BORDER_COLORS=%s: %s", e,
                 v == 1   ? "a sampler that samples no border is made with a zero colour"
                 : v == 2 ? "a sampler that samples no border is made with a zero colour, one that does with a static one"
                          : "not a mode (unused or static): the game's colours");
        return v;
    }();
    return m;
}

void border_fix(D3D12_SAMPLER_DESC& d, int mode) {
    float* c = d.BorderColor;
    if (!samples_border(d)) {
        c[0] = c[1] = c[2] = c[3] = 0.0f;
        return;
    }
    if (mode < 2) return;
    static const float fixed[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1, 1}};
    int best = 0;
    float best_d = 0;
    for (int i = 0; i < 3; i++) {
        float dist = 0;
        for (int k = 0; k < 4; k++) {
            const float v = std::isfinite(c[k]) ? c[k] : 0.0f, e = v - fixed[i][k];
            dist += e * e;
        }
        if (!i || dist < best_d) best = i, best_d = dist;
    }
    std::memcpy(c, fixed[best], sizeof fixed[best]);
}

/// A table of n samplers: its first slot in the heap in use, the same table for the same samplers. A full heap goes to the GPU
/// with the open list, and the next one takes the tables (resets moves: the tables taken before are in the heap left, which
/// the lists after do not bind)
uint32_t sampler_table(const D3D12_SAMPLER_DESC* d, uint32_t n) {
    const D3D12_SAMPLER_DESC* game = d;
    std::vector<D3D12_SAMPLER_DESC> own;
    if (const int m = border_mode()) {
        own.assign(d, d + n);
        for (D3D12_SAMPLER_DESC& x : own) border_fix(x, m);
        d = own.data();
    }
    const uint64_t h = hash_bytes(d, sizeof *d * n, n);
    if (const SamplerTables::Entry* e = samplers.entry(h); e->round == samplers.resets + 1) return e->first;
    borders.made += n, borders.tables++;
    for (uint32_t k = 0; k < n; k++) {
        if (borders.distinct.size() < 1000000) borders.distinct.insert(hash_bytes(&d[k], sizeof d[k]));
        const uint64_t c = hash_bytes(game[k].BorderColor, sizeof game[k].BorderColor);
        if (borders.all.size() < 1000000) borders.all.insert(c);
        if (samples_border(game[k]) && borders.sampled.size() < 1000000) borders.sampled.insert(c);
    }
    // (full: the heaps go round. The heap left is read by the lists sent up to now, the open one last; the next is written
    // from its start once the GPU is past the last list that read it, three heaps ago, and the tables are made again in it as
    // they come. Used again from its start once the GPU was idle, the one heap stalled the replay and left the GPU idle: in
    // Castle Town's market, walking, 8 to 11 times a second, up to 265 ms of 5 s)
    if (samplers.next + n > kSamplers) {
        samplers.left_at[samplers.heap] = cmd_flush();
        samplers.heap = (samplers.heap + 1) % kSamplerHeaps;
        sampler_heap_use(samplers.heap);
        if (const uint64_t v = samplers.left_at[samplers.heap]; dev.fence && dev.fence->GetCompletedValue() < v) {
            const int64_t t0 = work_clock();
            gpu_wait(v, true);
            const int64_t ns = work_clock() - t0;
            work_add(kWorkRingWait, ns);
            samplers.wait_ns += ns;
            samplers.waits++;
        }
        samplers.next = 0;   // (and the entries made before are an earlier round's: none)
        samplers.resets++;
        st_sampler_resets++;
    }
    const uint32_t first = samplers.next;
    samplers.next += n;
    for (uint32_t k = 0; k < n; k++) view_sampler(&d[k], {samp_cpu.ptr + (SIZE_T)(first + k) * samp_step});
    *samplers.entry(h) = {h, samplers.resets + 1, first};   // (found again: the heap may have gone round since the look above)
    return first;
}

D3D12_SAMPLER_DESC default_sampler() {
    D3D12_SAMPLER_DESC d{};
    d.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    d.AddressU = d.AddressV = d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    d.MaxAnisotropy = 1;
    d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    d.MaxLOD = D3D12_FLOAT32_MAX;
    return d;
}

// ---------------------------------------------------------------- views

D3D12_SRV_DIMENSION srv_dimension(Shader::TextureType t, bool ms) {
    switch (t) {
    case Shader::TextureType::Color1D: return D3D12_SRV_DIMENSION_TEXTURE1D;
    case Shader::TextureType::ColorArray1D: return D3D12_SRV_DIMENSION_TEXTURE1DARRAY;
    case Shader::TextureType::ColorArray2D: return ms ? D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY : D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    case Shader::TextureType::Color3D: return D3D12_SRV_DIMENSION_TEXTURE3D;
    case Shader::TextureType::ColorCube: return D3D12_SRV_DIMENSION_TEXTURECUBE;
    case Shader::TextureType::ColorArrayCube: return D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
    case Shader::TextureType::Buffer: return D3D12_SRV_DIMENSION_BUFFER;
    default: return ms ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
    }
}
D3D12_UAV_DIMENSION uav_dimension(Shader::TextureType t) {
    switch (t) {
    case Shader::TextureType::Color1D: return D3D12_UAV_DIMENSION_TEXTURE1D;
    case Shader::TextureType::ColorArray1D: return D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
    case Shader::TextureType::ColorArray2D: case Shader::TextureType::ColorCube: case Shader::TextureType::ColorArrayCube:
        return D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    case Shader::TextureType::Color3D: return D3D12_UAV_DIMENSION_TEXTURE3D;
    case Shader::TextureType::Buffer: return D3D12_UAV_DIMENSION_BUFFER;
    default: return D3D12_UAV_DIMENSION_TEXTURE2D;
    }
}
// doc: docs/d3d12.md#43-what-a-draw-sets-again
/// The views a frame's tables make again and again (a storage buffer's raw UAV, a uniform buffer's CBV, a null view): each made
/// once in a CPU-only heap and copied into the view ring where a table wants it. A copy (CopyDescriptorsSimple) takes about 6 ns
/// where Intel's driver takes 30 to 75 to make one; a market frame made 5,692 storage views of 189 buffers. A view of a resource
/// is kept for the open list alone, made again after its send (by then its resource may be gone and another at its address); a
/// null view for good. The slots are a hash table, one key a slot: a key that takes another's slot is a miss, never a wrong
/// view. RX_D3D12_VIEW_CACHE=0: each made in place
constexpr uint32_t kCachedViews = 8192;   // (a power of two)
constexpr uint64_t kKeptForGood = ~0ull;  // (ViewCache::Entry::list: a null view's)
struct ViewKey {
    uint64_t a = 0, b = 0, c = 0;   // (a: the kind, and a field; 0 0 0: no key)
    bool operator==(const ViewKey& o) const { return a == o.a && b == o.b && c == o.c; }
};
struct ViewCache {
    Ref<ID3D12DescriptorHeap> heap;
    D3D12_CPU_DESCRIPTOR_HANDLE start{};
    struct Entry {
        ViewKey k;
        uint64_t list = 0;   // (the flushes count of the list it was made on; kKeptForGood: any list's)
    };
    std::vector<Entry> e;
    bool tried = false;
} view_cache;
int64_t st_views_copied = 0, st_views_made = 0;   // (rings_line's window: the view cache's copies, and the views it made)

bool view_cache_on() {
    static const bool on = env_int("RX_D3D12_VIEW_CACHE", 1) != 0;
    if (!on) return false;
    if (!view_cache.tried) {
        view_cache.tried = true;
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kCachedViews;
        if (device_ok(dev.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(view_cache.heap.put())), "CreateDescriptorHeap (views kept)")) {
            name_object(view_cache.heap.get(), "the views kept (the view cache)");
            view_cache.start = cpu_start(view_cache.heap.get());
            view_cache.e.assign(kCachedViews, {});
        }
    }
    return view_cache.heap.get() != nullptr;
}

/// The view `key` names at `at`: copied from the cache when it holds it for the open list (for good: for_good), else made by
/// make(handle) in the key's slot of the cache and copied from there
template <class F>
void cached_view(const ViewKey& key, bool for_good, D3D12_CPU_DESCRIPTOR_HANDLE at, F&& make) {
    if (!view_cache_on()) {
        make(at);
        return;
    }
    const uint64_t h = (key.a * 0x9E3779B97F4A7C15ull ^ key.b * 0xC2B2AE3D27D4EB4Full ^ key.c * 0x165667B19E3779F9ull) >> 51;
    static_assert(kCachedViews == 1u << (64 - 51), "the hash's bits are the cache's slots");
    ViewCache::Entry& e = view_cache.e[h];
    const D3D12_CPU_DESCRIPTOR_HANDLE slot{view_cache.start.ptr + (SIZE_T)h * view_step};
    if (!(e.k == key && (e.list == flushes || e.list == kKeptForGood))) {
        make(slot);
        e.k = key;
        e.list = for_good ? kKeptForGood : flushes;
        st_views_made++;
    } else {
        st_views_copied++;
    }
    view_copy(1, at, slot, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

/// A buffer's raw UAV at `at` (storage_view's), through the view cache
void raw_uav(ID3D12Resource* r, const D3D12_UNORDERED_ACCESS_VIEW_DESC& u, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    const ViewKey k{1 | (uint64_t)u.Buffer.NumElements << 8, (uint64_t)(uintptr_t)r, u.Buffer.FirstElement};
    cached_view(k, false, at, [&](D3D12_CPU_DESCRIPTOR_HANDLE to) { view_uav(r, nullptr, &u, to); });
}

/// A uniform buffer's CBV at `at` (stage_tables'), through the view cache: a null one (va 0) for good
void cbv_at(D3D12_GPU_VIRTUAL_ADDRESS va, uint32_t size, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    const D3D12_CONSTANT_BUFFER_VIEW_DESC c{va, va ? size : 0};
    cached_view({2, c.BufferLocation, c.SizeInBytes}, !va, at,
                [&](D3D12_CPU_DESCRIPTOR_HANDLE to) { view_cbv(&c, to); });
}

void null_srv_make(D3D12_CPU_DESCRIPTOR_HANDLE at, D3D12_SRV_DIMENSION dim, DXGI_FORMAT f) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = f;
    d.ViewDimension = dim;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    switch (dim) {
    case D3D12_SRV_DIMENSION_TEXTURE1D: d.Texture1D.MipLevels = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURE1DARRAY: d.Texture1DArray.MipLevels = 1, d.Texture1DArray.ArraySize = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURE2DARRAY: d.Texture2DArray.MipLevels = 1, d.Texture2DArray.ArraySize = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY: d.Texture2DMSArray.ArraySize = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURE3D: d.Texture3D.MipLevels = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURECUBE: d.TextureCube.MipLevels = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY: d.TextureCubeArray.MipLevels = 1, d.TextureCubeArray.NumCubes = 1; break;
    case D3D12_SRV_DIMENSION_TEXTURE2D: d.Texture2D.MipLevels = 1; break;
    case D3D12_SRV_DIMENSION_BUFFER: break;
    default: break;
    }
    view_srv(nullptr, &d, at);
}
void null_srv(D3D12_CPU_DESCRIPTOR_HANDLE at, D3D12_SRV_DIMENSION dim, DXGI_FORMAT f) {
    cached_view({3, (uint64_t)dim, (uint64_t)f}, true, at, [&](D3D12_CPU_DESCRIPTOR_HANDLE to) { null_srv_make(to, dim, f); });
}
void null_uav(D3D12_CPU_DESCRIPTOR_HANDLE at, D3D12_UAV_DIMENSION dim, DXGI_FORMAT f, bool raw) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = raw ? DXGI_FORMAT_R32_TYPELESS : f;
    d.ViewDimension = dim;
    if (dim == D3D12_UAV_DIMENSION_BUFFER && raw) d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    if (dim == D3D12_UAV_DIMENSION_TEXTURE1DARRAY) d.Texture1DArray.ArraySize = 1;
    if (dim == D3D12_UAV_DIMENSION_TEXTURE2DARRAY) d.Texture2DArray.ArraySize = 1;
    if (dim == D3D12_UAV_DIMENSION_TEXTURE3D) d.Texture3D.WSize = 1;
    cached_view({4 | (uint64_t)raw << 8, (uint64_t)dim, (uint64_t)d.Format}, true, at,
                [&](D3D12_CPU_DESCRIPTOR_HANDLE to) { view_uav(nullptr, nullptr, &d, to); });
}

/// A texture's view for the handle the draw binds (false: none, a null view goes there): what d3d_texture.cpp holds for its
/// registration, in the shader's dimension. Its upload, if it needs one, goes on the open list before the draw. several: whether the
/// draw sees more than one of its levels (the Anisotropic filtering row's is for those: sampler_key)
bool texture_view(const State&, uint32_t h, const Shader::TextureDescriptor& d, D3D12_CPU_DESCRIPTOR_HANDLE at, bool* several) {
    nvn_tex t;
    nvn_view v;
    bool has_view = false;
    const int id = (int)(h & 0xFFFFF);
    const uint32_t version = texture_version(id);   // (before the copy: a registration after it makes the memo's next look a miss)
    if (!texture_of(id, &t, &v, &has_view)) {
        if (dlog) *dlog += " tex ?;";
        return false;
    }
    uint32_t level = 0, levels = 0;
    view_levels((uint32_t)std::max<int64_t>(t.d.levels, 1), has_view ? &v : nullptr, &level, &levels);
    *several = levels > 1;
    const bool ok = texture_srv(&t, has_view ? &v : nullptr, srv_dimension(d.type, d.is_multisample), at, dlog ? -1 : id, version, true);
    if (dlog) {
        char b[128];
        snprintf(b, sizeof b, " tex %#llx %ux%u fmt %#x%s %s;", (unsigned long long)t.gpu, t.d.width, t.d.height, (unsigned)t.d.format,
                 has_view && v.set_format ? " (view fmt)" : "", ok ? "ok" : "NULL");
        *dlog += b;
    }
    return ok;
}

/// The DXGI format of an image format a shader names (Typeless: none, the texture's own)
DXGI_FORMAT image_format(Shader::ImageFormat f) {
    switch (f) {
    case Shader::ImageFormat::R8_UINT: return DXGI_FORMAT_R8_UINT;
    case Shader::ImageFormat::R8_SINT: return DXGI_FORMAT_R8_SINT;
    case Shader::ImageFormat::R16_UINT: return DXGI_FORMAT_R16_UINT;
    case Shader::ImageFormat::R16_SINT: return DXGI_FORMAT_R16_SINT;
    case Shader::ImageFormat::R32_UINT: return DXGI_FORMAT_R32_UINT;
    case Shader::ImageFormat::R32G32_UINT: return DXGI_FORMAT_R32G32_UINT;
    case Shader::ImageFormat::R32G32B32A32_UINT: return DXGI_FORMAT_R32G32B32A32_UINT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

/// A storage image's view for the handle the draw or dispatch binds (false: none, a null view goes there)
bool image_view(uint32_t h, const Shader::ImageDescriptor& d, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    nvn_tex t;
    nvn_view v;
    bool has_view = false;
    if (!texture_of((int)(h & 0xFFFFF), &t, &v, &has_view)) return false;
    ImageUse u;
    u.dim = uav_dimension(d.type);
    u.as = image_format(d.format);
    u.integer = d.is_integer;
    u.written = d.is_written, u.read = d.is_read;
    const bool ok = texture_uav(&t, has_view ? &v : nullptr, u, at);
    if (dlog) {
        char b[128];
        snprintf(b, sizeof b, " img %#llx %ux%u fmt %#x %s;", (unsigned long long)t.gpu, t.d.width, t.d.height, (unsigned)t.d.format,
                 ok ? "ok" : "NULL");
        *dlog += b;
    }
    return ok;
}

/// One stage's descriptors: its CBV, SRV and UAV tables (one block of the view ring) and its sampler table
struct Tables {
    uint64_t first = 0;        // (the block's first slot)
    uint32_t n[kClasses]{};    // (each class's registers)
    uint32_t samplers = 0;     // (the sampler table's first slot)
};

/// A constant buffer of the stage, copied into the upload ring: c0 / c2 the driver's banks, c1 the program's own constants, c3..
/// its uniform buffers. false: the ring has no room (va 0: nothing bound there, a null view)

// doc: docs/d3d12.md#41-what-a-draw-copies
/// How many bytes of constant buffer `index` the stage reads: the IR's count, and a global fallback's descriptor words, which
/// are read past it (gpu/vk/vk_draw.cpp uniform_range). 0: no count (the whole buffer)
uint32_t cbuf_used(const Stage& st, uint32_t index) {
    const Shader::Info& info = st.info;
    uint32_t used = index < info.constant_buffer_used_sizes.size() ? info.constant_buffer_used_sizes[index] : 0;
    if (info.uses_global_memory)
        for (const auto& d : info.storage_buffers_descriptors)
            if (d.cbuf_index == index) used = std::max<uint32_t>(used, d.cbuf_offset + d.count * 16u);
    return used;
}

uint64_t home_frame;   // (the presents so far: a home's age)

/// (replay_mu) The last of each driver bank and stage the open list holds: its place in the upload ring and its bytes. A bank
/// of the same bindings takes that place again: a graphics stage's c2 is made from its textures, samplers and images and its
/// c0 from its storage buffers, so they stand while those do (State tex_gen, ssbo_gen); compute's, task's and mesh's while
/// nothing was bound anew (bind_gen, and compute's grid). One made again that comes out the same takes it too. The ring's
/// room goes back with the list that took it, so nothing is kept past a list (flushes)
struct BankCache {
    const State* s = nullptr;
    uint64_t gen = 0, list = ~0ull;
    D3D12_GPU_VIRTUAL_ADDRESS va = 0;
    uint32_t n = 0, grid[3]{};   // (n: the bytes made for gen, all of them checked)
    uint8_t bytes[kBankBytes];
};
BankCache bank_cache[2][kNvnStages];
int64_t st_banks_made = 0, st_banks_kept = 0, st_banks_same = 0;   // (rings_line's window)

/// A driver bank (c0 / c2) of the stage: as much as the stage reads of it, made from the bound state, or the open list's copy
/// (BankCache). RX_D3D12_WHOLE_CBUFS=1: all 0xA00 bytes (list_switches); RX_D3D12_NO_BANK_CACHE=1: made and copied for each
/// draw
bool driver_bank(const State& s, const Stage& st, uint32_t index, D3D12_GPU_VIRTUAL_ADDRESS* va, uint32_t* size) {
    static const bool no_cache = env_on("RX_D3D12_NO_BANK_CACHE");
    const bool whole = list_switches().whole_cbufs;
    const int stage = std::clamp(st.nvn_stage, 0, kNvnStages - 1);
    const uint32_t n = whole ? kBankBytes : std::clamp<uint32_t>((cbuf_used(st, index) + 15) & ~15u, 16, kBankBytes);
    BankCache& c = bank_cache[index == 2][stage];
    const uint64_t gen = stage > 4 ? s.bind_gen : index == 2 ? s.tex_gen[stage] : s.ssbo_gen[stage];
    const bool here = !no_cache && c.s == &s && c.list == flushes && c.n >= n &&
                      (stage != 5 || !std::memcmp(c.grid, s.grid, sizeof c.grid));
    if (here && gen && c.gen == gen) {
        st_banks_kept++;
        *va = c.va, *size = n;
        return true;
    }
    uint8_t bank[kBankBytes];   // (made in cached memory, then copied: the ring is write-combined)
    driver_bank_fill(s, (int)index, st.nvn_stage, bank, n);
    if (here && !std::memcmp(c.bytes, bank, n)) {   // (the same: kept for gen as far as checked)
        st_banks_kept++, st_banks_same++;
        c.gen = gen, c.n = n;
        *va = c.va, *size = n;
        return true;
    }
    uint8_t* p = upload_take((n + 255) & ~255u, 256, va);
    if (!p) return false;
    std::memcpy(p, bank, n);
    *size = n;
    st_banks_made++;
    c.s = &s, c.gen = gen, c.list = flushes, c.va = *va, c.n = n;
    std::memcpy(c.grid, s.grid, sizeof c.grid);
    std::memcpy(c.bytes, bank, n);
    return true;
}

// doc: docs/d3d12.md#41-what-a-draw-copies
/// (replay_mu) The open list's copies of the game's uniform buffers, by address and size (the Vulkan back end's ub_snap_slot,
/// RX_VK_UB_SNAP_DEDUP): a draw that binds a range a draw of the same list copied is given that copy, while no CPU write was
/// collected over it since (storage_written_since), no write of the op stream fell on it since (a uniform update, a buffer
/// copy or clear: cbuf_stream_write), no buffer copy, clear or event word of an earlier submit landed on it since (the
/// retirer makes those once the GPU passed the work before them, while later lists are recorded: cbuf_retired_note), and, in
/// a virtual pool, no page of it was mapped elsewhere since. By size as well as address: an address is bound with different
/// sizes (each stage's used size of it). The ring's room goes back with its list, so a copy is given within its list only
/// (flushes). In Castle Town's market 91 % of the uniform buffers' bytes were copied again in the same list.
/// RX_D3D12_CBUF_DEDUP=0: a copy for every draw, as before; 2 (a test): a copy for every draw all the
/// same, each compared with the list's first copy of its range, the differences counted in the log
struct CbufCopy {
    uint64_t addr = 0, n = 0, list = ~0ull;
    size_t writes = 0;            // (the open list's stream writes when made or last checked: the ones after are looked at)
    uint32_t gen = 0, vmap = 0;   // (memory_generation and vmap_generation when made or last checked)
    uint64_t retired = 0;         // (retired_seq when made or last checked)
    D3D12_GPU_VIRTUAL_ADDRESS va = 0;
    std::vector<uint8_t> bytes;   // (RX_D3D12_CBUF_DEDUP=2: the first copy's contents)
};
constexpr size_t kCbufCopies = 4096;          // (a list in the market binds a few thousand distinct ranges at most)
constexpr uint64_t kVirtualPools = 1ull << 40;   // (NVN's virtual pools, host/nvn_native.c VBASE: their pages move)
std::vector<CbufCopy> cbuf_copies;
std::vector<std::pair<uint64_t, uint64_t>> cbuf_writes;   // (the op stream's writes in the open list, lo and hi)
uint64_t cbuf_writes_list = ~0ull;
int64_t st_cbuf_asked = 0, st_cbuf_given = 0, st_cbuf_differ = 0, st_cbuf_saved = 0;   // (rings_line's window)
int64_t st_cbuf_retired = 0;   // (copies not given again for a write the retirer made over them: rings_line's window)

// (any thread) The retirer's writes to guest memory, the last kRetiredWrites of them, numbered from 1 (retired_seq: the last)
struct RetiredWrite {
    uint64_t seq = 0, lo = 0, hi = 0;
};
constexpr uint64_t kRetiredWrites = 256;
std::mutex retired_mu;
RetiredWrite retired_writes[kRetiredWrites];
std::atomic<uint64_t> retired_seq{0};

/// (the retirer, once it made the write: d3d_replay.cpp apply) A buffer copy, clear or event word written to guest memory
/// once the GPU passed the work before it: the open lists' copies made before it over its bytes are not given again
void cbuf_retired_note(uint64_t dst, uint64_t n) {
    if (!n) return;
    std::lock_guard<std::mutex> g(retired_mu);
    const uint64_t s = retired_seq.load(std::memory_order_relaxed) + 1;
    retired_writes[s % kRetiredWrites] = {s, dst, dst + n};
    retired_seq.store(s, std::memory_order_release);
}

int cbuf_dedup_mode() {
    static const int mode = [] {
        const char* e = getenv("RX_D3D12_CBUF_DEDUP");
        return e && *e ? std::clamp(atoi(e), 0, 2) : 1;
    }();
    return mode;
}

/// The op stream's writes to guest memory in the open list
std::vector<std::pair<uint64_t, uint64_t>>& cbuf_writes_now() {
    if (cbuf_writes_list != flushes) cbuf_writes_list = flushes, cbuf_writes.clear();
    return cbuf_writes;
}

/// A write of the op stream to guest memory (homes_stream_write): the copies made before it over its bytes are not given again
void cbuf_stream_write(uint64_t dst, uint64_t n) {
    if (n) cbuf_writes_now().push_back({dst, dst + n});
}

/// Whether the open list's copy still holds what its range holds now
bool cbuf_copy_stands(CbufCopy& e) {
    if (e.addr >= kVirtualPools && vmap_generation() != e.vmap) return false;
    if (const uint32_t g = memory_generation(); g != e.gen) {
        if (storage_written_since(e.addr, e.n, e.gen)) return false;
        e.gen = g;
    }
    const auto& w = cbuf_writes_now();
    if (w.size() - e.writes > 64) return false;   // (many since: copied again rather than looked through)
    for (size_t i = e.writes; i < w.size(); i++)
        if (w[i].first < e.addr + e.n && e.addr < w[i].second) return false;
    e.writes = w.size();
    if (const uint64_t r = retired_seq.load(std::memory_order_acquire); r != e.retired) {
        if (r - e.retired > kRetiredWrites) return false;   // (more than the ring keeps)
        std::lock_guard<std::mutex> g(retired_mu);
        for (uint64_t s = e.retired + 1; s <= r; s++) {
            const RetiredWrite& x = retired_writes[s % kRetiredWrites];
            if (x.seq != s || (x.lo < e.addr + e.n && e.addr < x.hi)) {   // (written over meanwhile, or over the range)
                st_cbuf_retired++;
                return false;
            }
        }
        e.retired = r;
    }
    return true;
}

/// The slot of (addr, n): *hit when it holds the open list's copy of the range and that copy stands; else the slot to fill
/// (null: 16 probes found neither the range nor a slot of another list)
CbufCopy* cbuf_copy_slot(uint64_t addr, uint64_t n, bool* hit) {
    *hit = false;
    if (cbuf_copies.empty()) cbuf_copies.resize(kCbufCopies);
    uint64_t h = (addr ^ n * 0x9E3779B97F4A7C15ull) * 0xBF58476D1CE4E5B9ull;
    h ^= h >> 31;
    for (size_t i = 0; i < 16; i++) {
        CbufCopy& e = cbuf_copies[(h + i) & (kCbufCopies - 1)];
        if (e.list != flushes) return &e;
        if (e.addr != addr || e.n != n) continue;
        *hit = cbuf_copy_stands(e);
        return &e;
    }
    return nullptr;
}

bool constant_buffer(const State& s, const Stage& st, uint32_t index, D3D12_GPU_VIRTUAL_ADDRESS* va, uint32_t* size) {
    *va = 0, *size = 0;
    if (index == 0 || index == 2) return driver_bank(s, st, index, va, size);
    if (index == 1) {
        if (st.c1.empty()) return true;
        const uint64_t n = std::min<uint64_t>(st.c1.size(), 65536);
        uint8_t* p = upload_take((n + 255) & ~255ull, 256, va);
        if (!p) return false;
        std::memcpy(p, st.c1.data(), n);
        *size = (uint32_t)n;
        return true;
    }
    if (index >= 3 && index < 3 + 16 && st.nvn_stage >= 0 && st.nvn_stage < kNvnStages) {
        const nvn_p_bind_buf& u = s.ubo[st.nvn_stage][index - 3];
        if (!u.addr) return true;
        const bool whole = list_switches().whole_cbufs;   // (RX_D3D12_WHOLE_CBUFS; else as far as the stage reads: cbuf_used)
        const uint64_t bound = u.size ? std::min<uint64_t>(u.size, 65536) : 65536;
        const uint32_t used = whole ? 0 : cbuf_used(st, index);
        const uint64_t n = used ? std::min<uint64_t>(std::max<uint32_t>(used, 16), bound) : bound;
        static const int dedup = cbuf_dedup_mode();   // (the open list's copy of the range: cbuf_copy_slot)
        bool hit = false;
        CbufCopy* e = dedup ? cbuf_copy_slot(u.addr, n, &hit) : nullptr;
        st_cbuf_asked++;
        if (hit && dedup == 1) {
            st_cbuf_given++, st_cbuf_saved += (int64_t)n;
            *va = e->va, *size = (uint32_t)n;
        } else {
            uint8_t* p = upload_take((n + 255) & ~255ull, 256, va);
            if (!p) return false;
            const uint64_t retired = retired_seq.load(std::memory_order_acquire);   // (before the read: one landing during it counts)
            if (dedup == 2) {   // (read into cached memory, then copied: the ring is write-combined)
                thread_local std::vector<uint8_t> now;
                now.resize(n);
                ub_read(u.addr, now.data(), n);
                std::memcpy(p, now.data(), n);
                if (hit) {
                    st_cbuf_given++;
                    if (e->bytes.size() != n || std::memcmp(e->bytes.data(), now.data(), n)) {
                        static int told;
                        if (st_cbuf_differ++, told++ < 8) {
                            size_t first = n, differ = 0;   // (where, and how many of its bytes)
                            for (size_t i = 0; i < n && i < e->bytes.size(); i++)
                                if (e->bytes[i] != now[i]) first = std::min(first, i), differ++;
                            logf("d3d12: uniform copies (check): %#llx+%#llx differs from the list's first copy of it: %zu bytes "
                                 "from +%#zx", (unsigned long long)u.addr, (unsigned long long)n, differ, first);
                        }
                    }
                } else if (e) {
                    e->bytes.assign(now.begin(), now.end());
                }
            } else {
                ub_read(u.addr, p, n);
            }
            *size = (uint32_t)n;
            if (e && !hit) {
                e->addr = u.addr, e->n = n, e->list = flushes, e->va = *va, e->gen = memory_generation();
                e->vmap = u.addr >= kVirtualPools ? vmap_generation() : 0;
                e->writes = cbuf_writes_now().size();
                e->retired = retired;
            }
        }
        if (dlog) {
            float f[8]{};
            ub_read(u.addr, f, std::min<uint64_t>(sizeof f, n));
            char b[200];
            snprintf(b, sizeof b, " s%d c%u %#llx+%#llx%s (%g %g %g %g %g %g %g %g);", st.nvn_stage, index, (unsigned long long)u.addr,
                     (unsigned long long)u.size, hit && dedup == 1 ? " the list's copy" : "", f[0], f[1], f[2], f[3], f[4], f[5],
                     f[6], f[7]);
            *dlog += b;
        }
        return true;
    }
    return true;
}

// The bounce: a dispatch whose stage has atomics on storage buffers (Eden's float adds are compare-and-swap loops: DXIL has no
// float atomic add) runs each written storage buffer of a pool opened in place, bounce_cap() at most and overlapping no other of
// the stage, on a copy in VRAM, copied from the pool before it. In place, every try of a loop is a round trip across PCIe to
// system memory while thousands of waves contend for the same words: the game's luminance sums took 172 and 37 ms of a 230 ms frame
// so (docs/d3d12.md section 5). RX_D3D12_NO_ATOMIC_BOUNCE=1: in place.
//
// The copy stays live after its dispatch: the range's memory is the copy until it goes back to its pool (live_back). The next
// dispatches that bounce the range, and the storage buffers and indirect arguments inside it, use the copy; it goes back once
// something could reach the pool there instead (live_prepare): a storage buffer or indirect arguments over part of it, a stage
// with global memory that binds no storage buffer holding all of it (its pointers find a bound buffer first, and the pool
// through the page table else), the watches, and the end of the open list: the CPU learns what the GPU did from the lists'
// fences, so whatever waits for one finds the pools as the GPU left them (draws_list_closing).
// At the save the same ranges were bounced up to 9 times in a row, copied in and back each time: 39 MB each way a frame, 12.4
// ms of the GPU's 45. The copy back writes the range whole: a word the CPU wrote in it meanwhile is lost (the game writes what
// the GPU uses once its fence passed). RX_D3D12_LIVE_BOUNCE=0: back after each dispatch

/// A range of guest memory whose live copy is in the bounce ring (no D3D12 here: tests/test_d3d12_live_bounce.py runs it)
struct LiveRange {
    uint64_t lo, hi;     // (the range in guest memory)
    void* pool;          // (its pool's buffer)
    uint64_t pool_off;   // (lo's offset in it)
    uint64_t at;         // (its copy's offset in buf)
    void* buf = nullptr;   // (the copy's buffer: null the bounce ring, else the homes')
    bool dirty = true;     // (a view of it was written, or may have been: it goes back to its pool)
    bool fresh = false;    // (made live for the draw being taken: it stays live past a list sent on the way (copy_split),
                           // the take made again on the next list uses it; live_settle once the draw is drawn or left out)
};

/// The live copies: no two over the same byte
struct LiveSet {
    std::vector<LiveRange> v;

    /// The live copy that holds all of [lo, hi), or null
    const LiveRange* holding(uint64_t lo, uint64_t hi) const {
        for (const LiveRange& r : v)
            if (r.lo <= lo && hi <= r.hi) return &r;
        return nullptr;
    }
    LiveRange* holding(uint64_t lo, uint64_t hi) {
        for (LiveRange& r : v)
            if (r.lo <= lo && hi <= r.hi) return &r;
        return nullptr;
    }
    /// A new live copy of [lo, hi): false when one is over part of it already (live_prepare sends those back first)
    bool add(const LiveRange& r) {
        for (const LiveRange& o : v)
            if (o.lo < r.hi && r.lo < o.hi) return false;
        v.push_back(r);
        return true;
    }
    /// The copies over any of [lo, hi) taken out into out (their copies back are the caller's)
    void take_over(uint64_t lo, uint64_t hi, std::vector<LiveRange>* out) {
        take_if([&](const LiveRange& r) { return r.lo < hi && lo < r.hi; }, out);
    }
    /// The copies over part of [lo, hi) and not holding all of it, taken out
    void take_part(uint64_t lo, uint64_t hi, std::vector<LiveRange>* out) {
        if (!holding(lo, hi)) take_over(lo, hi, out);
    }
    /// The copies that none of held's ranges (lo, hi) holds all of, taken out
    void take_unheld(const std::vector<std::pair<uint64_t, uint64_t>>& held, std::vector<LiveRange>* out) {
        take_if([&](const LiveRange& r) {
            for (const auto& h : held)
                if (h.first <= r.lo && r.hi <= h.second) return false;
            return true;
        }, out);
    }
    template <class F>
    void take_if(F&& which, std::vector<LiveRange>* out) {
        size_t kept = 0;
        for (size_t i = 0; i < v.size(); i++) {
            if (which(v[i])) out->push_back(v[i]);
            else v[kept++] = v[i];
        }
        v.resize(kept);
    }
};

// The bounce's homes: a range's copy in VRAM stays when its live copy goes back to the pool, so the next draw or dispatch with a
// storage buffer inside the range takes it again before its views are bound (home_take, from live_prepare), with only the pages
// the CPU wrote since copied in (memory_written_runs). At the save the game turns between 2 or 3 sets of the buffers its atomics write, 55 ranges and 60 MB a
// frame, all of them bounced in one of the 3 frames before; of the 69 MB copied in a frame, the CPU had written 0.12 MB since
// the range's copy before. A home is the range's memory only while it is live (LiveSet): out of the open list the pool holds
// all of it, the home all but the pages the CPU wrote since its generation. A storage buffer written in place over part of a
// home gives the home up (the pool changes under it). RX_D3D12_BOUNCE_HOMES=<MB> (256; 0: none, the bounce ring alone)

/// VRAM for the homes: blocks taken first fit, each given back once the GPU passed the last list that used it (no D3D12 here:
/// tests/test_d3d12_bounce_homes.py runs it)
struct HomeHeap {
    static constexpr uint64_t kNo = ~0ull, kAlign = 256;
    uint64_t size = 0;
    std::map<uint64_t, uint64_t> free;               // (offset: bytes; kAlign multiples, no two touching)
    std::vector<std::array<uint64_t, 3>> pending;    // (timeline value, offset, bytes): free once the GPU passed the value

    void reset(uint64_t n) {
        size = n & ~(kAlign - 1), free.clear(), pending.clear();
        if (size) free[0] = size;
    }
    /// n bytes: their offset, or kNo
    uint64_t take(uint64_t n) {
        n = (n + kAlign - 1) & ~(kAlign - 1);
        for (auto it = free.begin(); it != free.end(); ++it) {
            if (it->second < n) continue;
            const uint64_t at = it->first, left = it->second - n;
            free.erase(it);
            if (left) free[at + n] = left;
            return at;
        }
        return kNo;
    }
    /// n bytes at `at` given back once the GPU passed `value`
    void give(uint64_t at, uint64_t n, uint64_t value) { pending.push_back({value, at, (n + kAlign - 1) & ~(kAlign - 1)}); }
    /// What the GPU passed (done) free again
    void reclaim(uint64_t done) {
        size_t kept = 0;
        for (size_t i = 0; i < pending.size(); i++) {
            if (pending[i][0] > done) pending[kept++] = pending[i];
            else put(pending[i][1], pending[i][2]);
        }
        pending.resize(kept);
    }
    void put(uint64_t at, uint64_t n) {   // (joined to the free blocks it touches)
        auto next = free.lower_bound(at);
        if (next != free.end() && at + n == next->first) n += next->second, next = free.erase(next);
        if (next != free.begin()) {
            const auto prev = std::prev(next);
            if (prev->first + prev->second == at) {
                prev->second += n;
                return;
            }
        }
        free[at] = n;
    }
};

/// A range's home (no D3D12 here)
struct Home {
    uint64_t lo, hi;      // (the range in guest memory)
    void* pool;           // (its pool's buffer)
    uint64_t pool_off;    // (lo's offset in it)
    uint64_t at;          // (its offset in the homes' buffer)
    uint32_t gen = 0;     // (the CPU's writes the collections stamped up to this generation are in it)
    uint64_t busy = 0;    // (the timeline value of the last list that used it)
    uint64_t used = 0;    // (the frame that last took it)
    bool live = false;    // (a live copy of the open list's)
};

/// The homes: no two over the same byte (no D3D12 here: tests/test_d3d12_bounce_homes.py runs it)
struct HomeSet {
    std::map<uint64_t, Home> m;   // (by lo)
    HomeHeap heap;

    /// The home that holds all of [lo, hi), or null
    Home* holding(uint64_t lo, uint64_t hi) {
        auto it = m.upper_bound(lo);
        if (it == m.begin()) return nullptr;
        --it;
        return hi <= it->second.hi ? &it->second : nullptr;   // (it->first <= lo)
    }
    /// The homes over any of [lo, hi): their lo
    std::vector<uint64_t> over(uint64_t lo, uint64_t hi) const {
        std::vector<uint64_t> out;
        auto it = m.upper_bound(lo);
        if (it != m.begin()) --it;
        for (; it != m.end() && it->first < hi; ++it)
            if (lo < it->second.hi) out.push_back(it->first);
        return out;
    }
    /// The home at lo given up, its room back once the GPU passed its last list (not a live one)
    void drop(uint64_t lo) {
        const auto it = m.find(lo);
        if (it == m.end() || it->second.live) return;
        heap.give(it->second.at, it->second.hi - it->second.lo, it->second.busy);
        m.erase(it);
    }
    /// A new home for [lo, hi), over no other, its room taken: while there is none, the home used least lately that is not live
    /// and that the GPU passed (done) gives up its own. Null: no room
    Home* make(uint64_t lo, uint64_t hi, void* pool, uint64_t pool_off, uint64_t frame, uint64_t done) {
        if (!heap.size || hi <= lo || hi - lo > heap.size || !over(lo, hi).empty()) return nullptr;
        for (;;) {
            heap.reclaim(done);
            const uint64_t at = heap.take(hi - lo);
            if (at != HomeHeap::kNo) {
                Home& h = m[lo];
                h = Home{lo, hi, pool, pool_off, at};
                h.used = frame;
                return &h;
            }
            const Home* victim = nullptr;
            for (const auto& [k, h] : m)
                if (!h.live && h.busy <= done && (!victim || h.used < victim->used)) victim = &h;
            if (!victim) return nullptr;
            drop(victim->lo);
        }
    }
    /// The homes no frame took in the last `keep` given up
    void stale(uint64_t frame, uint64_t keep) {
        std::vector<uint64_t> old;
        for (const auto& [lo, h] : m)
            if (!h.live && h.used + keep < frame) old.push_back(lo);
        for (uint64_t lo : old) drop(lo);
    }
};

HomeSet homes;      // (replay_mu)

/// RX_D3D12_BOUNCE_HOMES=<MB>: the homes' VRAM (256; 0: none)
uint64_t homes_bytes() {
    static const uint64_t n = (uint64_t)std::clamp(env_int("RX_D3D12_BOUNCE_HOMES", 256), 0, 4096) << 20;
    return n;
}

void homes_made(uint64_t bytes) { homes.heap.reset(bytes); }

LiveSet live;       // (replay_mu) the open list's live copies
/// Whether a live copy is over any of [lo, hi): the pool there is not what the GPU wrote
bool live_over(uint64_t lo, uint64_t hi) {
    for (const LiveRange& r : live.v)
        if (r.lo < hi && lo < r.hi) return true;
    return false;
}
bool bounce_here;   // (storage_view may bounce: a dispatch's tables are being taken)
// (a draw's, this program's: storage_view may bounce into a home, and the copies made live for it are fresh until it is drawn
// or left out (live_settle); null: none, or RX_D3D12_NO_DRAW_BOUNCE=1)
const Program* bounce_draw;
int fresh_n;   // (the live copies made fresh since the last live_settle)
int64_t live_back_bytes, live_in_bytes;   // (rings_line's window: the bytes copied back, and in)
// (rings_line's window: the bytes back_diffs compared, its waits for a set of views, the homes it left whole for want of one)
int64_t st_diffed_bytes, st_diff_waits, st_diff_whole;

/// RX_D3D12_LIVE_BOUNCE: 1 the copies stay live (above); 0 each goes back after its dispatch; 2 (to measure) live, and global
/// memory sends none back
int live_mode() {
    static const int m = std::clamp(env_int("RX_D3D12_LIVE_BOUNCE", 1), 0, 2);
    return m;
}

/// A storage buffer bounced, at most (RX_D3D12_BOUNCE_CAP_MB, 16): a larger one stays in place. At the save the dispatches
/// whose atomics write 6 to 15 MB took 15 ms of the GPU's 42 in place and under 1 on their copies, which took 11 ms more:
/// 37 ms, 21.4 fps against 19.7 at 4 MB
uint64_t bounce_cap() {
    static const uint64_t cap = (uint64_t)std::clamp(env_int("RX_D3D12_BOUNCE_CAP_MB", 16), 0, 128) << 20;
    return cap;
}

/// The buffer that holds a live copy
ID3D12Resource* copy_buf(const LiveRange& r) { return r.buf ? static_cast<ID3D12Resource*>(r.buf) : bounce_buf.get(); }

// (below) The homes in out a view wrote compared with their shadows on the GPU, and the blocks that differ written to their pools;
// diffed[i]: out[i] went back so. back_diff_ready: the comparison's pipeline and the shadows made (once, before the first home)
void back_diffs(ID3D12GraphicsCommandList* l, const std::vector<LiveRange>& out, std::vector<uint8_t>& diffed);
bool back_diff_ready();

/// (a home's copy in, or its copy back whole, just recorded) [at, at + n) of the homes' buffer copied to the same place in their
/// shadows: the home as its pool has it
void shadow_copy(ID3D12GraphicsCommandList* l, uint64_t at, uint64_t n) {
    if (!shadow_buf) return;
    buffer_use(l, home_buf.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
    buffer_use(l, shadow_buf.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyBufferRegion(shadow_buf.get(), at, home_buf.get(), at, n);
}

/// The live copies in out back to their pools, those whose views were written: a home compared with its shadow, as far as the
/// views changed it (back_diffs), the others copied there whole, with one transition of each copy's buffer for them all; the
/// pools left as unordered access again (the page table's pointers reach them with no transition of their own), the copies'
/// buffers too (other copies still live). Their homes stay, no longer live. l: the open list, or null when none of out was
/// written (nothing is recorded then)
void live_back(ID3D12GraphicsCommandList* l, std::vector<LiveRange>& out) {
    if (out.empty()) return;
    static std::vector<uint8_t> diffed;   // (replay_mu) each of out: compared, not copied whole
    diffed.assign(out.size(), 0);
    bool dirty = false;
    for (const LiveRange& r : out) dirty |= r.dirty;
    if (dirty) {
        if (mirrors_wanted())   // (the VRAM mirrors: what goes back is GPU work's)
            for (const LiveRange& r : out)
                if (r.dirty) mark_back(r.lo, r.hi);
        for (const LiveRange& r : out)
            if (r.dirty) copy_pools_mark(r.lo, r.hi);
        diag_aside("the bounce: copies back to the pools");
        back_diffs(l, out, diffed);
        for (size_t i = 0; i < out.size(); i++)
            if (out[i].dirty && !diffed[i]) buffer_use(l, copy_buf(out[i]), D3D12_RESOURCE_STATE_COPY_SOURCE);
        for (size_t i = 0; i < out.size(); i++) {
            const LiveRange& r = out[i];
            if (!r.dirty || diffed[i]) continue;
            ID3D12Resource* pool = static_cast<ID3D12Resource*>(r.pool);
            buffer_use(l, pool, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(pool, r.pool_off, copy_buf(r), r.at, r.hi - r.lo), list_copied();
            if (r.buf) shadow_copy(l, r.at, r.hi - r.lo);   // (its shadow: what went back)
            live_back_bytes += (int64_t)(r.hi - r.lo);
        }
        for (size_t i = 0; i < out.size(); i++)
            if (out[i].dirty && !diffed[i])
                buffer_use(l, static_cast<ID3D12Resource*>(out[i].pool), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        for (size_t i = 0; i < out.size(); i++)
            if (out[i].dirty && !diffed[i]) buffer_use(l, copy_buf(out[i]), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        diag_aside_end();
    }
    for (size_t i = 0; i < out.size(); i++) {   // (its home: the pool's again, busy until this list has run)
        const LiveRange& r = out[i];
        if (!r.buf) continue;
        Home* h = homes.holding(r.lo, r.hi);
        if (!h || h->lo != r.lo) continue;
        h->live = false;
        h->busy = dev.signaled + 1;   // (the open list's value: cmd_flush signals it)
        // (copied whole: the pool is the home now, but for what the CPU writes after. Compared: the pool keeps what the CPU wrote
        // since the take in the blocks the views left, which the home does not have: the take's generation stays, and the next
        // take copies those pages in)
        if (r.dirty && !diffed[i]) h->gen = memory_generation();
    }
    out.clear();
}

/// The homes on: VRAM for them, and the CPU's writes seen
bool homes_on() { return homes.heap.size && home_buf && memory_watched(); }

/// A home that is not live made a live copy (replay_mu; live_prepare), the pages the CPU wrote since its generation copied in.
/// Its live copy, or null: a live copy over part of it (none: those over a home are made after it gives up the homes they
/// overlap, by the storage buffers written in place there, and homes after the live copies over them went back). l: the open
/// list, or null: asked for here only when the take records something (a mesh batch waiting stays so otherwise: most takes
/// copy nothing in, 83 % of the batches' ends at the save spot on 2026-11-21 before)
LiveRange* home_take(ID3D12GraphicsCommandList* l, Home& h) {
    for (const LiveRange& r : live.v)
        if (r.lo < h.hi && h.lo < r.hi) return nullptr;
    std::vector<std::pair<uint64_t, uint64_t>> runs;
    memory_written_runs(h.lo, h.hi - h.lo, h.gen, &runs);
    if (!runs.empty() && !l && !(l = cmd())) return nullptr;
    if (!runs.empty()) {
        ID3D12Resource* pool = static_cast<ID3D12Resource*>(h.pool);
        diag_aside("the bounce: copies into VRAM");
        buffer_use(l, pool, D3D12_RESOURCE_STATE_COPY_SOURCE);
        buffer_use(l, home_buf.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        for (const auto& [a, b] : runs) {
            l->CopyBufferRegion(home_buf.get(), h.at + (a - h.lo), pool, h.pool_off + (a - h.lo), b - a), list_copied();
            live_in_bytes += (int64_t)(b - a);
        }
        for (const auto& [a, b] : runs) shadow_copy(l, h.at + (a - h.lo), b - a);
        buffer_use(l, home_buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        buffer_use(l, pool, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        diag_aside_end();
    }
    if (!live.add({h.lo, h.hi, h.pool, h.pool_off, h.at, home_buf.get(), false, bounce_draw != nullptr})) return nullptr;
    fresh_n += bounce_draw != nullptr;
    h.gen = memory_generation(), h.live = true, h.used = home_frame;
    return &live.v.back();
}

/// Every live copy back to its pool but the fresh ones: a draw's, taken again on the next list when this one is sent on the
/// way (copy_split, a ring full), which finds them live. Sent back, a copy the draw's copies in made would be made again on
/// the next list, which would then be sent too, four times, and the draw left out
void live_back_all(ID3D12GraphicsCommandList* l) {
    if (live.v.empty()) return;
    std::vector<LiveRange> out;
    if (!fresh_n) out.swap(live.v);
    else live.take_if([](const LiveRange& r) { return !r.fresh; }, &out);
    live_back(l, out);
}

/// (a draw's end, drawn or left out) The copies made fresh for it are like the others again: they go back at the list's end. Its
/// views wrote them only when it was drawn (a fresh copy is written by no draw or dispatch before)
void live_settle(bool drawn) {
    if (!fresh_n) return;
    fresh_n = 0;
    for (LiveRange& r : live.v)
        if (r.fresh) r.fresh = false, r.dirty = r.dirty && drawn;
}

int64_t st_bounced, st_bounced_draws;

/// A storage buffer's range in guest memory (element k of descriptor d), from the 16-byte aligned base the translated shader
/// addresses it from (HostTranslateInfo::min_ssbo_alignment); false: none bound
bool storage_range(const State& s, const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k, uint64_t* addr,
                   uint64_t* size) {
    const uint32_t off = d.cbuf_offset + k * 16;
    *addr = stage_cbuf_word(s, st, d.cbuf_index, off) | (uint64_t)stage_cbuf_word(s, st, d.cbuf_index, off + 4) << 32;
    *size = stage_cbuf_word(s, st, d.cbuf_index, off + 8);
    return *addr != 0;
}

/// (gpu/vk/vk_draw.cpp, the same rules for the same entries) A storage buffer table's entry that is a bare pointer (its size word
/// 0, as the game's culling setup keeps them), or a pointer argument of a program whose accesses pick among pointers at run time
/// (Info::native_global_bounds: the word after it is no NVN size, unless it looks like one): bound to its pool's end, kBareWritten
/// at most when the shader writes it (the culling passes' group counts), else kBareTableRead for a table's entry (the game's froxel
/// fog finds its light probes ~130 MB past one) and kBareArgRead for an argument. The shaders take the binding's length as the
/// end. *bare: the size is a guess past the real buffer (the mesh pointer table's regions too)
void storage_bare(const State& s, const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k, uint64_t addr,
                  uint64_t* size, bool* bare) {
    *bare = d.cbuf_index == 0 && d.cbuf_offset == 0x880 && d.count == 3;
    const bool table = d.count > 1 && !*size;
    const bool arg = st.info.native_global_bounds && d.count == 1 && d.cbuf_index != 0;
    if ((!table && !arg) || !addr || (addr & 3)) return;
    const uint64_t end = pool_end(addr);
    if (end <= addr) return;
    const uint32_t off = d.cbuf_offset + k * 16;
    if (arg && *size && !stage_cbuf_word(s, st, d.cbuf_index, off + 12) && *size <= end - addr) return;   // (a size, it seems)
    *size = std::min<uint64_t>(end - addr, d.is_written ? kBareWritten : table ? kBareTableRead : kBareArgRead) & ~3ull;
    *bare = true;
}

/// A storage buffer's range as it is bound: storage_range's, a bare pointer's to its pool's end (storage_bare). false: nothing is
/// bound (none named, or a table's entry past its end: whatever the constant buffer holds there, bound only when it looks like a
/// buffer, as on Vulkan)
bool storage_bound(const State& s, const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k, uint64_t* addr,
                   uint64_t* size, bool* bare) {
    if (!storage_range(s, st, d, k, addr, size)) return false;
    storage_bare(s, st, d, k, *addr, size, bare);
    return d.count == 1 || (*size && *size <= (256ull << 20) && host->gpu_guest(*addr & ~15ull));
}

/// No other storage buffer of the stage overlaps [lo, hi): a bounced one's stores would not reach the other's view. A draw's
/// (bounce_draw): none of any stage of its program, and no other stage with global memory, whose pointers would reach the pool
bool bounce_alone(const State& s, const Stage& st, const Shader::StorageBufferDescriptor& self, uint32_t self_k, uint64_t lo,
                  uint64_t hi) {
    const auto alone_in = [&](const Stage& t) {
        for (const auto& d : t.info.storage_buffers_descriptors)
            for (uint32_t k = 0; k < std::max(1u, d.count); k++) {
                uint64_t addr = 0, size = 0;
                bool bare = false;
                if ((&d == &self && k == self_k) || !storage_bound(s, t, d, k, &addr, &size, &bare)) continue;
                if ((addr & ~15ull) < hi && lo < addr + std::max<uint64_t>(size, 1)) return false;
            }
        return true;
    };
    if (!bounce_draw) return alone_in(st);
    for (const Stage& t : bounce_draw->stages)
        if (!alone_in(t) || (&t != &st && t.info.uses_global_memory)) return false;
    return true;
}

/// A storage buffer's words in place: from its 16-byte aligned base, `bytes` from there (a size past its pool's end, avail: to
/// the end; a raw view's elements are at most 2^27)
uint64_t inplace_words(uint64_t bytes, uint64_t avail) {
    const uint64_t n = std::max<uint64_t>((bytes + 3) & ~3ull, 16);
    return std::max<uint64_t>(std::min<uint64_t>(std::min(n, avail) / 4, 1ull << 27), 1);
}

/// The bytes of a binding of n that its pool must hold in one piece: a bare pointer's size is a guess far past its buffer. One a
/// shader only reads is read anywhere up to there (storage_bare): kBareNeed, as much of it as there is room for
uint64_t bind_need(uint64_t n, bool bare, bool written) {
    return !bare ? n : written ? std::min(n, kBareWritten) : kBareNeed | n;
}

/// The range of guest memory storage_view binds in place for element k of descriptor d, [lo, hi); false: none in place
bool inplace_range(const State& s, const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k, uint64_t* lo,
                   uint64_t* hi) {
    uint64_t addr = 0, size = 0, offset = 0, avail = 0;
    bool bare = false;
    if (!storage_bound(s, st, d, k, &addr, &size, &bare)) return false;
    const uint64_t base = addr & ~15ull;
    if (!inplace_buffer(base, &offset, &avail, bind_need(size + (addr - base), bare, d.is_written), d.is_written)) return false;
    *lo = base, *hi = base + inplace_words(size + (addr - base), avail) * 4;
    return true;
}

/// Before a draw or a dispatch takes its views (replay_mu): the homes holding all of a storage buffer it binds in place go live
/// (home_take), then the live copies it must find in their pools go back there. Those over part of a storage buffer it binds in
/// place, or of its indirect arguments [args, args + args_n); those that a stage with global memory binds no storage buffer
/// holding all of (RX_D3D12_LIVE_BOUNCE=2: none of these). Its views inside a live copy then use the copy (storage_view), and the others overlap none. A home goes live here
/// only: taken for one view in storage_view, its range could be over part of a view the program took before, which would then
/// be bound to the pool while the copy is that memory
void live_prepare(const State& s, const Program& p, uint64_t args, uint64_t args_n) {
    if (mirrors_wanted()) {   // (the VRAM mirrors: what the program writes, marked before any of its views reads a mirror)
        const auto mark = [&](const Stage& st) {
            for (const auto& d : st.info.storage_buffers_descriptors) {
                if (!d.is_written && !st.info.stores_global_memory) continue;   // (as storage_view: what it may store through)
                for (uint32_t k = 0; k < std::min(std::max(1u, d.count), 64u); k++) {
                    uint64_t lo = 0, hi = 0;
                    if (inplace_range(s, st, d, k, &lo, &hi)) mark_view(st, d, k, lo, hi, p.key);
                }
            }
        };
        for (const Stage& st : p.stages) mark(st);
        for (const Stage& st : p.mesh_cs) mark(st);
    }
    const bool takes = !homes.m.empty() && homes_on();
    if (live.v.empty() && !takes) return;
    // (the open list asked for only where a home goes live with pages copied in, or a written copy goes back: a mesh batch
    // waiting stays so otherwise)
    ID3D12GraphicsCommandList* l = nullptr;
    static std::vector<std::array<uint64_t, 3>> views;   // (lo, hi, its stage's number)
    static std::vector<uint8_t> global;                  // (each stage: global memory whose pointers reach the pools)
    views.clear(), global.clear();
    const auto stage = [&](const Stage& st) {
        for (size_t i = 0; i < st.info.storage_buffers_descriptors.size() && i < st.ssbo_reg.size(); i++) {
            const uint16_t reg = st.ssbo_reg[i];
            if (reg == Stage::kNoReg) continue;
            const auto& d = st.info.storage_buffers_descriptors[i];
            for (uint32_t k = 0; k < std::max(1u, d.count) && reg + k < st.count[kUav]; k++) {
                uint64_t lo = 0, hi = 0;
                if (inplace_range(s, st, d, k, &lo, &hi)) views.push_back({lo, hi, global.size()});
            }
        }
        global.push_back(st.info.uses_global_memory && live_mode() != 2);
    };
    for (const Stage& st : p.stages) stage(st);
    for (const Stage& st : p.mesh_cs) stage(st);
    if (takes)   // (the rules below send it back when they must)
        for (const auto& v : views)
            if (!live.holding(v[0], v[1]))
                if (Home* h = homes.holding(v[0], v[1]); h && !h->live)
                    home_take(l, *h);   // (l null: it asks for the list when it copies)
    if (live.v.empty()) return;
    // (kept, as views and global: made for each draw while a copy was live, they were 4 allocations a draw)
    static std::vector<LiveRange> out;                       // (the copies sent back)
    static std::vector<std::pair<uint64_t, uint64_t>> held;   // (a stage's views)
    out.clear();
    if (args_n) live.take_part(args, args + args_n, &out);
    for (const auto& v : views) live.take_part(v[0], v[1], &out);
    for (size_t g = 0; g < global.size(); g++) {
        if (!global[g]) continue;
        held.clear();
        for (const auto& v : views)
            if (v[2] == g) held.push_back({v[0], v[1]});
        live.take_unheld(held, &out);
    }
    if (out.empty()) return;
    bool written = false;   // (none: they go back with nothing recorded, live_back)
    for (const LiveRange& r : out) written |= r.dirty;
    if (!written || l || (l = cmd())) live_back(l, out);
}

/// Indirect arguments at [addr, addr + n): from the live copy that holds them, when one does (live_prepare sent back any over
/// part of them)
void live_source(uint64_t addr, uint64_t n, ID3D12Resource** src, uint64_t* off) {
    if (const LiveRange* r = live.holding(addr, addr + n)) *src = copy_buf(*r), *off = r->at + (addr - r->lo);
}

/// The views made in place since work_report's last line, added to kWorkInplace in one go there (inplace_flush): a work_add a
/// view took work_mu 150 000 times a second in Zora's River. One view in 16 is timed, its time counted for 16 (two clock reads
/// a view were a tenth of the views' time)
struct {
    int64_t n = 0, ns = 0, longest = 0, bytes = 0;
} inplace_tally;   // (replay_mu)
bool inplace_timed() { return (inplace_tally.n & 15) == 0; }
void inplace_count(int64_t ns, int64_t bytes) {   // (ns < 0: not timed)
    inplace_tally.n++, inplace_tally.bytes += bytes;
    if (ns >= 0) inplace_tally.ns += 16 * ns, inplace_tally.longest = std::max(inplace_tally.longest, ns);
}

// doc: docs/d3d12.md#52-vram-mirrors
// ---------------------------------------------------------------- VRAM mirrors (RX_D3D12_MIRRORS)
// A copy in VRAM of each pool opened in place whose memory a draw's indices or vertices, or a storage buffer no stage writes,
// read: those reads then stay on the card instead of crossing PCIe. In the GPU upload heap (resizable BAR), so the CPU keeps
// them in step itself: a mirror is filled from guest memory as it is made (mirrors_make, at a present), and the pages the CPU
// wrote are copied in as each submit's writes are collected (mirrors_collected), before that submit's work is recorded. No
// copy, barrier or command list of the GPU's. GPU work still writes the pools in place, and they stay what the CPU reads; the
// pages it writes are marked as its work is recorded (mirror_mark: a storage buffer a stage may store through, a live copy
// going back), and a read over a marked page stays in place, so no read takes a mirror older than its pool. The open list's
// switch (list_switches: HOS_AB may flip it) says where its reads go; the mirrors are made and kept in step whenever either
// side wants them (mirrors_wanted). A pool the game frees leaves its buffer opened in place until it closes (d3d_memory.cpp
// pools_present), and its mirror is given up within 8 presents (mirrors_make): no collection looks at those pages any more,
// and the game puts other data there. A pool made again at the same start, no larger, before it closes takes the same buffer,
// and its first read wants a new mirror. As it closes its mirror is forgotten (pool_closing): a buffer made later at the same
// address would find it
struct Mirror {
    Ref<ID3D12Resource> buf;   // (null: none now)
    uint8_t* cpu = nullptr;    // (buf, mapped)
    uint64_t lo = 0, hi = 0;   // (the guest range its pool's buffer holds, from the buffer's start)
    uint64_t marks = 0;        // (marks_gen when `marked` was found)
    bool marked = false;       // (a mark of either set is over a page of it)
    bool wanted = true;        // (a read asked for it while it had none: made at a present with room for it)
    bool refused = false;      // (refused for room, counted once: made once there is room)
    bool failed = false;       // (the device did not make it: never asked again)
    bool waiting = false;      // (in mirrors_waiting)
    std::vector<uint64_t> sums;   // (RX_D3D12_MIRROR_AUDIT: each page's sum as the CPU last wrote it in)
    std::vector<uint8_t> read;    // (RX_D3D12_MIRROR_AUDIT: the pages a read took the mirror for)
};
std::unordered_map<ID3D12Resource*, Mirror> mirrors;   // (replay_mu) a pool's buffer -> its mirror
// (replay_mu) The nodes the walks pass: those with a mirror (each collection's, each present's give-up, the audit's), and those
// wanting one (each present's). A pool a read reached keeps its node until it closes, so most nodes are those of the pools the
// game freed in the last 30 s (d3d_memory.cpp pools_close), or in the whole session with RX_D3D12_KEEP_RETIRED=1
std::vector<std::pair<ID3D12Resource*, Mirror*>> mirrors_held, mirrors_waiting;
// (RX_D3D12_MIRROR_AUDIT) pages of guest memory that differed from their sums, looked at again once the CPU's writes were next
// collected (mirrors_audit); a mirror forgotten takes its own with it (mirror_forget)
struct MirrorSuspect {
    Mirror* m;      // (a node of mirrors)
    uint64_t page;
    uint32_t gen;   // (memory_generation when it differed)
};
std::vector<MirrorSuspect> mirror_suspects;
std::map<uint64_t, uint64_t> gpu_pages;   // (replay_mu) the guest memory GPU work writes, in 4 KB pages: disjoint, lo -> hi
// (replay_mu) the whole pools the pointer tables (c0+0x880, d3d_bank.cpp pointer_table) of stages that may store through them
// name, marked apart as gpu_pages are: unless RX_D3D12_POINTER_MARKS=1 a list takes the mirrors over them, as Vulkan binds those
// pools, the GPU's (vk_draw.cpp: bare, not written back)
std::map<uint64_t, uint64_t> pointer_pages;
// (replay_mu, RX_D3D12_STORE_MARKS: a diagnosis) the storage buffers and table entries a stage that stores global memory binds
// (each counts as written: translate_program.cpp AddNVNStorageBuffers), marked apart as gpu_pages are: =0 leaves them out of
// where a list's reads go, which may then read a mirror older than what GPU work wrote there. What exact marks would buy
std::map<uint64_t, uint64_t> store_pages;
// (replay_mu, RX_D3D12_BACK_MARKS: a diagnosis) the ranges of the live copies that went back written (live_back), marked apart
// as gpu_pages are: =0 leaves them out of where a list's reads go, which may then read a mirror older than what went back. What
// sending them back to the mirrors too would buy
std::map<uint64_t, uint64_t> back_pages;
uint64_t marks_gen = 1;                   // (replay_mu) moved on each time a set of marks grows
struct {
    int64_t made = 0, refused = 0, synced = 0, geo = 0, ssbo = 0, kept = 0, dropped = 0;   // (since mirrors_line's last line)
} mst;   // (replay_mu)
int64_t sysmem_reads = 0;   // (replay_mu) reads of geometry and storage buffers left in the pools in system memory, ever (diag_draw_done)
// (replay_mu; mirrors_make's line every 600 presents) the census of the reads: draws' geometry read in place, and the storage
// buffers each kind of stage binds in place, by where each went: its pool's mirror, a copy in VRAM (a live copy, the bounce),
// or its pool for one of seven reasons (the stage writes it, the stage stores global memory, a stage that writes it marked a
// page of it, only a live copy that went back marked it, only a pointer table's pool is marked over it, only a stage that stores
// global memory marked it, or no mirror there: none yet, refused, or the list's switch off)
enum ReadKind { kReadGeometry, kReadGraphics, kReadCompute, kReadMesh, kReadKinds };
enum ReadWhere {
    kInMirror, kInCopy, kInPlaceWritten, kInPlaceStores, kInPlaceMarked, kInPlaceBackMarks, kInPlacePointers, kInPlaceStoreMarks,
    kInPlaceNoMirror, kReadWheres
};
struct ReadCount {
    int64_t n = 0;
    uint64_t bytes = 0;
};
struct {
    ReadCount reads[kReadKinds][kReadWheres];
} read_counts;
void read_census(int kind, int where, uint64_t bytes) {
    ReadCount& c = read_counts.reads[kind][where];
    c.n++, c.bytes += bytes;
}
// (replay_mu; mirrors_make's line every 600 presents) the census of the marks: the bytes each added, by the kind of stage and
// why: a storage buffer the stage writes, of a stage that stores no global memory (its own stores); one a stage that stores
// global memory binds, which those stores may reach; a table's entry; a pointer table's whole pool; a live copy going back
// (kind kReadGeometry: no stage)
enum MarkCause { kMarkWritten, kMarkStores, kMarkTable, kMarkPointers, kMarkBack, kMarkCauses };
struct {
    uint64_t bytes[kReadKinds][kMarkCauses]{}, ever[kReadKinds][kMarkCauses]{};
} mark_counts;
void mark_count(int kind, int cause, uint64_t added) {
    mark_counts.bytes[kind][cause] += added, mark_counts.ever[kind][cause] += added;
}

/// RX_D3D12_MIRROR_AUDIT=1 (a check, mirrors_audit)
bool mirror_audit_on() {
    static const bool on = env_on("RX_D3D12_MIRROR_AUDIT");
    return on;
}

/// (the audit) A sum of n bytes (a page, 4096), 8 at a time: a page that changed has another
uint64_t page_sum(const uint8_t* p, uint64_t n = 4096) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001b3ull, h ^= h >> 29;
    }
    for (uint64_t i = n & ~7ull; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/// [a, b) of guest memory into mirror m. With the audit, a page at a time through a buffer of its own, whose sum is the
/// page's as the mirror got it (the game may write the page meanwhile: the next collection finds that write)
void mirror_fill(Mirror& m, uint64_t a, uint64_t b) {
    const uint8_t* const g = host->guest_base();
    if (!mirror_audit_on() || m.sums.empty()) {
        std::memcpy(m.cpu + (a - m.lo), g + a, b - a);
        return;
    }
    alignas(64) static uint8_t page[4096];
    for (uint64_t p = a; p < b;) {
        const uint64_t q = std::min(b, (p & ~0xFFFull) + 4096), i = (p - m.lo) >> 12;
        std::memcpy(page, g + p, q - p);
        std::memcpy(m.cpu + (p - m.lo), page, q - p);
        if (p == (p & ~0xFFFull) && q - p == 4096 && i < m.sums.size()) m.sums[i] = page_sum(page);
        else if (i < m.sums.size()) m.sums[i] = 0;   // (part of a page: summed whole at the audit's look)
        p = q;
    }
}

/// The pages of [lo, hi) added to the marks `set` (disjoint ranges of whole pages, lo -> hi, those that touch merged): the bytes
/// it did not hold
uint64_t mark_pages(std::map<uint64_t, uint64_t>& set, uint64_t lo, uint64_t hi) {
    lo &= ~0xFFFull, hi = (hi + 0xFFF) & ~0xFFFull;
    auto it = set.upper_bound(lo);
    if (it != set.begin()) {
        const auto before = std::prev(it);
        if (before->second >= hi) return 0;   // (marked already)
        if (before->second >= lo) it = before;   // (one that reaches lo: merged with it)
    }
    const uint64_t mlo = lo, mhi = hi;
    uint64_t had = 0;   // (of [mlo, mhi), held before)
    while (it != set.end() && it->first <= hi) {
        const uint64_t a = std::max(it->first, mlo), b = std::min(it->second, mhi);
        had += a < b ? b - a : 0;
        lo = std::min(lo, it->first), hi = std::max(hi, it->second);
        it = set.erase(it);
    }
    set.emplace(lo, hi);
    return mhi - mlo - had;
}

/// Whether a mark of `set` is over a page of [lo, hi)
bool marked_in(const std::map<uint64_t, uint64_t>& set, uint64_t lo, uint64_t hi) {
    const auto it = set.upper_bound(lo);
    if (it != set.begin() && std::prev(it)->second > lo) return true;
    return it != set.end() && it->first < hi;
}

/// Whether GPU work's own marks (gpu_pages, store_pages and back_pages, not the pointer tables' pools') are over a page of
/// [lo, hi), whatever the list's switches: the audit's and the mirrors'
bool gpu_marked(uint64_t lo, uint64_t hi) {
    return marked_in(gpu_pages, lo, hi) || marked_in(store_pages, lo, hi) || marked_in(back_pages, lo, hi);
}

/// Whether the mirrors are made and kept: unless RX_D3D12_MIRRORS=0, or HOS_AB flipping it (whichever side wants them)
bool mirrors_wanted() {
    static const bool v = [] {
        const char* ab = getenv("HOS_AB");
        const bool w = env_int("RX_D3D12_MIRRORS", 1) != 0 || (ab && !strncmp(ab, "RX_D3D12_MIRRORS=", 17));
        if (w)
            logf("d3d12: RX_D3D12_MIRRORS: the pools a draw's geometry or a read-only storage buffer reads get a copy in VRAM, in "
                 "the GPU upload heap, kept in step by the CPU; the pages GPU work writes are read in place");
        return w;
    }();
    return v;
}

/// The pages of [lo, hi) marked as GPU work's: a read over one of them stays in place from now on. The bytes it added
uint64_t mirror_mark(uint64_t lo, uint64_t hi) {
    if (!mirrors_wanted() || lo >= hi) return 0;
    const uint64_t added = mark_pages(gpu_pages, lo, hi);
    if (added) {
        marks_gen++;
        mirror_pages_range(lo, hi);   // (RX_D3D12_MIRROR_PAGES: these pages' pointers read the pools from now on)
    }
    return added;
}

/// (RX_D3D12_POINTER_MARKS) The pages of [lo, hi), a pointer table's whole pool, marked apart: a read over one of them stays in
/// place in the lists whose switch is on (gpu_wrote). The page table's twin leaves them out (mirror_pages_range). The bytes it
/// added
uint64_t pointer_mark(uint64_t lo, uint64_t hi) {
    if (!mirrors_wanted() || lo >= hi) return 0;
    const uint64_t added = mark_pages(pointer_pages, lo, hi);
    if (added) marks_gen++;
    return added;
}

/// (RX_D3D12_STORE_MARKS, a diagnosis) The pages of [lo, hi), a storage buffer or a table's entry of a stage that stores global
/// memory, marked apart: a read over one of them stays in place in the lists whose switch is on (gpu_wrote). The page table's
/// twin keeps them (mirror_pages_range). The bytes it added
uint64_t store_mark(uint64_t lo, uint64_t hi) {
    if (!mirrors_wanted() || lo >= hi) return 0;
    const uint64_t added = mark_pages(store_pages, lo, hi);
    if (added) {
        marks_gen++;
        mirror_pages_range(lo, hi);
    }
    return added;
}

/// (RX_D3D12_BACK_MARKS, a diagnosis) The pages of [lo, hi), a live copy that went back written, marked apart: a read over one of
/// them stays in place in the lists whose switch is on (gpu_wrote). The page table's twin keeps them (mirror_pages_range). The
/// bytes it added
uint64_t back_mark(uint64_t lo, uint64_t hi) {
    if (!mirrors_wanted() || lo >= hi) return 0;
    const uint64_t added = mark_pages(back_pages, lo, hi);
    if (added) {
        marks_gen++;
        mirror_pages_range(lo, hi);
    }
    return added;
}

/// A live copy going back to its pool written (live_back): its range marked as GPU work's (back_pages), and counted
void mark_back(uint64_t lo, uint64_t hi) { mark_count(kReadGeometry, kMarkBack, back_mark(lo, hi)); }

/// Whether GPU work writes any page of [lo, hi): a mark of gpu_pages over it, or of pointer_pages, store_pages or back_pages in a
/// list that keeps those (RX_D3D12_POINTER_MARKS=1; RX_D3D12_STORE_MARKS, RX_D3D12_BACK_MARKS: on unless =0)
bool gpu_wrote(uint64_t lo, uint64_t hi) {
    if (list_switches().pointer_marks && marked_in(pointer_pages, lo, hi)) return true;
    if (list_switches().store_marks && marked_in(store_pages, lo, hi)) return true;
    if (list_switches().back_marks && marked_in(back_pages, lo, hi)) return true;
    const auto it = gpu_pages.upper_bound(lo);
    if (it != gpu_pages.begin() && std::prev(it)->second > lo) return true;
    return it != gpu_pages.end() && it->first < hi;
}

/// (the census) Why a read of [lo, hi) left in place with a mirror to read stayed there: a stage's own marks that writes it, a
/// live copy's that went back, a pointer table's pool's, a stage's that stores global memory, or none (no mirror, or the list
/// takes none)
ReadWhere marked_where(uint64_t lo, uint64_t hi) {
    if (marked_in(gpu_pages, lo, hi)) return kInPlaceMarked;
    if (list_switches().back_marks && marked_in(back_pages, lo, hi)) return kInPlaceBackMarks;
    if (list_switches().pointer_marks && marked_in(pointer_pages, lo, hi)) return kInPlacePointers;
    if (list_switches().store_marks && marked_in(store_pages, lo, hi)) return kInPlaceStoreMarks;
    return kInPlaceNoMirror;
}

/// Element k of storage buffer descriptor d, [lo, hi) of its pool, which stage st (of program `key`, 0: not named) may store
/// through, marked as GPU work's before a view reads a mirror (live_prepare, storage_view): one of a pointer table's whole pools
/// (c0+0x880, d3d_bank.cpp pointer_table: memory the stage reaches through pointers, which its global stores may reach) apart,
/// in pointer_pages (RX_D3D12_POINTER_MARKS), and those of a stage that stores global memory in store_pages (RX_D3D12_STORE_MARKS).
/// The bytes each mark adds counted by why, the first 40 logged
void mark_view(const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k, uint64_t lo, uint64_t hi, uint64_t key) {
    const bool pointers = d.cbuf_index == 0 && d.cbuf_offset == 0x880 && d.count == 3, stores = st.info.stores_global_memory;
    const uint64_t added = pointers ? pointer_mark(lo, hi) : stores ? store_mark(lo, hi) : mirror_mark(lo, hi);
    if (!added) return;
    const int kind = st.nvn_stage >= 6 ? kReadMesh : st.nvn_stage == 5 ? kReadCompute : kReadGraphics;
    mark_count(kind, pointers ? kMarkPointers : d.count > 1 ? kMarkTable : stores ? kMarkStores : kMarkWritten, added);
    static int told;
    if (told++ < 40)
        logf("d3d12: marks: program %#llx's NVN stage %d marks c%u+%#x, entry %u (%s%s%s): %.2f MB bound, %.2f MB new",
             (unsigned long long)key, st.nvn_stage, (unsigned)d.cbuf_index, (unsigned)d.cbuf_offset, k,
             pointers ? "a pointer table's pool" : d.count > 1 ? "a table's entry" : "a storage buffer",
             d.is_written ? ", written" : "", stores ? ", its stage stores global memory" : "", (double)(hi - lo) / 1048576.0,
             (double)added / 1048576.0);
}

/// (RX_D3D12_MIRROR_PAGES) A free view slot for a mirror (from kMirrorViews), those given up taken back once the GPU passed the
/// list that may read them; -1: none left
int64_t mirror_view_take() {
    if (!mirror_views_dying.empty()) {
        const uint64_t done = dev.fence->GetCompletedValue();
        size_t kept = 0;
        for (const auto& d : mirror_views_dying)
            if (d.first > done) mirror_views_dying[kept++] = d;
            else mirror_views_free.push_back(d.second);
        mirror_views_dying.resize(kept);
    }
    if (!mirror_views_free.empty()) {
        const uint64_t s = mirror_views_free.back();
        mirror_views_free.pop_back();
        return (int64_t)s;
    }
    return mirror_views_made < kMirrorViewsMax ? (int64_t)(kMirrorViews + mirror_views_made++) : -1;
}

/// (RX_D3D12_MIRROR_PAGES, mirrors_make) Pool `pool`'s mirror m made (each of the pool's views gets a view of the same bytes of
/// the mirror) or given up (those views go, free again once the GPU passed the open list): then the twin's entries over it
void mirror_pages_mirror(ID3D12Resource* pool, const Mirror& m, bool made) {
    if (!mirror_pages_cpu) return;
    bool changed = false, waiting = false;
    for (PoolView& v : pool_views) {
        if (v.buf != pool) continue;
        if (made && !v.mirror && m.buf && v.offset + v.bytes <= m.hi - m.lo) {
            const int64_t s = mirror_view_take();
            if (s < 0) {
                static bool told;
                if (!told) told = true, logf("d3d12: RX_D3D12_MIRROR_PAGES: no view left for a mirror: its pointers read the pool");
                break;
            }
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.Format = DXGI_FORMAT_R32_TYPELESS;
            u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            u.Buffer.FirstElement = v.offset / 4;
            u.Buffer.NumElements = (UINT)(v.bytes / 4);
            u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            view_uav(m.buf.get(), nullptr, &u, {view_cpu.ptr + (SIZE_T)s * view_step});
            v.mirror = (uint64_t)s, v.mirror_at = dev.signaled + 1, waiting = true;
        } else if (!made && v.mirror) {
            mirror_views_dying.push_back({dev.signaled + 1, v.mirror});
            v.mirror = 0, v.mirror_at = 0, changed = true;
        }
    }
    // (made: the twin takes the views at a present once the GPU passed the open list, mirror_pages_due. By then the recorder
    // made them too, RX_D3D12_RECORDER: they were handed to it before that list's signal)
    if (waiting) mirror_twin_due.push_back({dev.signaled + 1, m.lo, m.hi});
    if (changed) mirror_pages_range(m.lo, m.hi);
}

/// (RX_D3D12_MIRROR_PAGES, mirrors_make at each present) The twin's entries over the mirrors made whose views every list in
/// flight began after: D3D12 lets no descriptor change that work in flight may read, and a mirror's slot is one given up
/// before, whose old view (of a mirror released since) a list may hold in a GPU cache line it read for a neighbouring slot
void mirror_pages_due() {
    if (mirror_twin_due.empty()) return;
    const uint64_t done = dev.fence->GetCompletedValue();
    if (mirror_twin_due.front().at > done) return;   // (pushed in the order of the values sent)
    for (PoolView& v : pool_views)
        if (v.mirror_at && v.mirror_at <= done) v.mirror_at = 0;
    size_t kept = 0;
    for (const TwinDue& d : mirror_twin_due)
        if (d.at > done) mirror_twin_due[kept++] = d;
        else mirror_pages_range(d.lo, d.hi);
    mirror_twin_due.resize(kept);
}

/// Where a read of [lo, hi) of the pool whose buffer is `pool` (the guest range [plo, phi) from its start) goes: the pool's
/// mirror when the open list takes mirrors, the pool has one and GPU work writes no page of the range (counted in *n), else
/// the pool. A pool with none wants one, made at the next present (only the pools these reads reach are mirrored: the pools
/// opened in place are thousands, 7 GB)
ID3D12Resource* mirror_read(ID3D12Resource* pool, uint64_t plo, uint64_t phi, uint64_t lo, uint64_t hi, int64_t* n) {
    auto [it, fresh] = mirrors.try_emplace(pool);
    Mirror& m = it->second;
    if (fresh) m.lo = plo, m.hi = phi;
    if (!m.buf) {
        if (!m.waiting && !m.failed) m.waiting = true, mirrors_waiting.push_back({pool, &m});
        return m.wanted = true, pool;
    }
    if (!list_switches().mirrors) return pool;
    if (m.marks != marks_gen)
        m.marked = gpu_marked(m.lo, m.hi) || marked_in(pointer_pages, m.lo, m.hi),
        m.marks = marks_gen;
    if (m.marked && gpu_wrote(lo, hi)) return mst.kept++, pool;
    if (!m.read.empty() && hi > lo && lo >= m.lo)   // (the audit: the pages read through it)
        for (uint64_t p = (lo - m.lo) >> 12, e = std::min<uint64_t>(((hi - 1 - m.lo) >> 12) + 1, m.read.size()); p < e; p++)
            m.read[p] = 1;
    return (*n)++, m.buf.get();
}

/// (pool_closing) A pool's mirror node gone, with the audit's suspects in it and its place on the waiting list: its mirror was
/// given up before
void mirror_forget(std::unordered_map<ID3D12Resource*, Mirror>::iterator it) {
    const Mirror* m = &it->second;
    mirror_suspects.erase(std::remove_if(mirror_suspects.begin(), mirror_suspects.end(),
                                         [m](const MirrorSuspect& s) { return s.m == m; }),
                          mirror_suspects.end());
    // (waiting: refused for room, or past a present's 128 MB, as its pool closes before a give-up saw it freed: at once with
    // RX_D3D12_KEEP_RETIRED=0)
    if (m->waiting)
        mirrors_waiting.erase(std::remove_if(mirrors_waiting.begin(), mirrors_waiting.end(),
                                             [m](const std::pair<ID3D12Resource*, Mirror*>& w) { return w.second == m; }),
                              mirrors_waiting.end());
    mirrors.erase(it);
}

/// (memory_collect_written, through homes_collected: replay_mu) the pages the CPU wrote that this collection found, copied
/// into the mirrors over them
void mirrors_collected(uint32_t before) {
    if (!mirrors_wanted() || mirrors_held.empty()) return;
    static std::vector<std::pair<uint64_t, uint64_t>> runs;
    for (const auto& h : mirrors_held) {
        Mirror& m = *h.second;
        runs.clear();
        memory_written_runs(m.lo, m.hi - m.lo, before, &runs);
        for (const auto& [a, b] : runs) mirror_fill(m, a, b), mst.synced += (int64_t)(b - a);
    }
}

/// (RX_D3D12_MIRROR_AUDIT=1, a check) Both sides of each mirror against the sums its pages had as the CPU wrote them in
/// (mirror_fill), at each present:
///   - guest memory, 4 MB of it (but the pages GPU work's own marks hold: a pointer table's pool's are looked at, so a store
///     through one, which the pointer marks left out bet against, shows): a page that differs is looked at again after the CPU's
///     writes were next collected, and when it still differs and no collection found it written, the mirrors missed a write;
///   - the mirrors themselves, 64 KB of them (read back across PCIe: slow): a page that differs from its sum changed since the
///     CPU wrote it, so GPU work wrote the mirror.
/// The first 40 of each are logged, with whether a read took the mirror there
void mirrors_audit() {
    if (!mirror_audit_on() || mirrors.empty()) return;
    std::vector<MirrorSuspect>& suspects = mirror_suspects;
    static uint64_t at = 0, back_at = 0;   // (where the last looks ended: guest addresses)
    static int64_t pages = 0, differed = 0, missed = 0, missed_read = 0, outside = 0, outside_read = 0, sampled = 0,
                   changed = 0, changed_read = 0, dropped = 0, frames = 0;
    static int told_missed = 0, told_changed = 0;
    const uint8_t* const g = host->guest_base();
    alignas(64) static uint8_t back[4096];
    const auto known = [](const Mirror& m, uint64_t p) {   // (a page summed as part of one has no sum)
        const uint64_t i = (p - m.lo) >> 12;
        return i < m.sums.size() && m.sums[i] != 0;
    };
    const auto bytes = [](const Mirror& m, uint64_t p) { return std::min<uint64_t>(4096, m.hi - p); };
    const auto tell = [&](const char* what, const Mirror& m, uint64_t p, const char* whose) {   // (back holds the mirror's page)
        const uint64_t i = (p - m.lo) >> 12, n = bytes(m, p);
        uint64_t first = n, count = 0;
        bool zero = true;
        for (uint64_t b = 0; b < n; b++) {
            if (back[b] != g[p + b]) count++, first = std::min(first, b);
            zero = zero && !g[p + b];
        }
        uint64_t mw = 0, gw = 0;
        if (first < n) std::memcpy(&mw, back + (first & ~7ull), 8), std::memcpy(&gw, g + p + (first & ~7ull), 8);
        logf("d3d12: RX_D3D12_MIRROR_AUDIT: %s: page %llu of a mirror of %.1f MB (page %#llx): %s; %s; %s; %s; guest page %s; "
             "%llu bytes differ from the mirror's, the first at %#llx (mirror %016llx, guest memory %016llx)",
             what, (unsigned long long)i, (double)(m.hi - m.lo) / 1048576.0, (unsigned long long)p, whose,
             pool_start(p) ? "in a pool now" : "in no pool now (the game freed it)",
             i < m.read.size() && m.read[i] ? "read through the mirror" : "not read through it",
             gpu_marked(p, p + 4096)                    ? "marked GPU work's"
             : marked_in(pointer_pages, p, p + 4096) ? "in a pointer table's pool"
                                                     : "not marked",
             zero ? "zero" : "not zero", (unsigned long long)count,
             (unsigned long long)first, (unsigned long long)mw, (unsigned long long)gw);
    };
    // (guest memory: the suspects of earlier looks, which a collection since may have found written)
    std::vector<MirrorSuspect> still;
    for (const MirrorSuspect& s : suspects) {
        Mirror& m = *s.m;
        if (!known(m, s.page) || gpu_marked(s.page, s.page + 4096) ||
            m.sums[(s.page - m.lo) >> 12] == page_sum(g + s.page, bytes(m, s.page)))
            continue;
        if (memory_written_since(s.page, 4096, s.gen)) {   // (collected since, and differs again: written again)
            still.push_back({s.m, s.page, memory_generation()});
            continue;
        }
        if (memory_generation() == s.gen) {   // (no collection since: looked at again later)
            still.push_back(s);
            continue;
        }
        const uint64_t i = (s.page - m.lo) >> 12;
        if (!pool_start(s.page)) {   // (outside the game's pools now: not GPU memory, and no read of a pool reaches it)
            outside++, outside_read += m.read[i], m.sums[i] = 0;
            continue;
        }
        missed++;
        missed_read += m.read[i];
        if (told_missed < 40) {
            told_missed++;
            std::memcpy(back, m.cpu + (s.page - m.lo), bytes(m, s.page));   // (across PCIe: 40 pages in all)
            tell("missed", m, s.page, "guest memory changed with no write found");
        }
        m.sums[i] = 0;   // (counted once: looked at again once the CPU's next write of it is copied in)
    }
    suspects.swap(still);
    if (suspects.size() > 2048) dropped += (int64_t)suspects.size() - 2048, suspects.resize(2048);
    std::vector<Mirror*> order;   // (the mirrors in the order of their guest addresses)
    for (const auto& h : mirrors_held)
        if (!h.second->sums.empty()) order.push_back(h.second);
    if (order.empty()) return;
    std::sort(order.begin(), order.end(), [](const Mirror* a, const Mirror* b) { return a->lo < b->lo; });
    // (the next pages from *cursor on, round again from the first mirror past the last: look(m, p) for each)
    const auto walk = [&](uint64_t* cursor, uint64_t left, const auto& look) {
        for (int round = 0; round < 2 && left; round++) {
            for (Mirror* m : order) {
                if (m->hi <= *cursor) continue;
                for (uint64_t p = std::max(*cursor, m->lo); p < m->hi && left; p += 4096, left--) {
                    *cursor = p + 4096;
                    look(*m, p);
                }
                if (!left) break;
            }
            if (left) *cursor = 0;
        }
    };
    walk(&at, 1024, [&](Mirror& m, uint64_t p) {   // (guest memory: 4 MB)
        pages++;
        if (!known(m, p) || gpu_marked(p, p + 4096) || m.sums[(p - m.lo) >> 12] == page_sum(g + p, bytes(m, p))) return;
        differed++;
        suspects.push_back({&m, p, memory_generation()});
    });
    walk(&back_at, 16, [&](Mirror& m, uint64_t p) {   // (the mirrors: 64 KB, read back across PCIe)
        if (!known(m, p)) return;
        sampled++;
        std::memcpy(back, m.cpu + (p - m.lo), bytes(m, p));
        if (page_sum(back, bytes(m, p)) == m.sums[(p - m.lo) >> 12]) return;
        changed++;
        changed_read += m.read[(p - m.lo) >> 12];
        if (told_changed < 40) told_changed++, tell("changed", m, p, "the mirror changed since the CPU wrote it (GPU work wrote it)");
    });
    if (++frames % 600 == 0)
        logf("d3d12: RX_D3D12_MIRROR_AUDIT: guest memory: %lld pages compared, %lld differed as they were looked at, %lld missed "
             "writes (%lld in pages read through a mirror), %lld suspects dropped unchecked; %lld more outside the game's pools now "
             "(%lld of them read through a mirror before); the "
             "mirrors: %lld pages read back, %lld changed since the CPU wrote them (%lld in pages read through them)",
             (long long)pages, (long long)differed, (long long)missed, (long long)missed_read, (long long)dropped,
             (long long)outside, (long long)outside_read, (long long)sampled, (long long)changed, (long long)changed_read);
}

/// (a present: replay_mu) The mirrors of pools the game freed given up, then the mirrors wanted since made, 128 MB of them at
/// most a present (the rest at the next), each filled from guest memory as the CPU has it (the pages GPU work writes are read
/// in place); RX_D3D12_MIRROR_MB of them held at once, and none where the card has no GPU upload heaps. Then the audit's
/// look, and mirrors_line's every 600 presents
void mirrors_make() {
    if (!mirrors_wanted() || !ready || dev.lost || mirrors.empty()) return;
    static const uint64_t cap = (uint64_t)std::max(0, env_int("RX_D3D12_MIRROR_MB", 1536)) << 20;
    static const bool heap = [] {
        D3D12_FEATURE_DATA_D3D12_OPTIONS16 o{};
        const bool v = SUCCEEDED(dev.dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &o, sizeof o)) &&
                       o.GPUUploadHeapSupported;
        if (!v) logf("d3d12: RX_D3D12_MIRRORS: this card has no GPU upload heaps (resizable BAR off?): no mirrors, reads in place");
        return v;
    }();
    uint8_t* const g = host->guest_base();
    if (!heap || !g) return;
    mirror_pages_due();   // (RX_D3D12_MIRROR_PAGES: the twin takes the views of mirrors made at earlier presents)
    static int64_t made_all = 0, refused_all = 0, dropped_all = 0;
    static uint64_t held = 0;   // (the bytes of the mirrors there are)
    // (given up: the buffer released once the GPU passed the open list, which may read it: the open list's timeline value)
    static std::vector<std::pair<uint64_t, ID3D12Resource*>> dying;
    // (looked for every 8 presents when the game's pools changed: a lookup a mirror, of hundreds, under replay_mu. A mirror
    // kept a little longer is no harm: no read takes it, and a pool made again at its start finds it in step once its
    // pages' marks are collected again)
    static uint32_t maps_seen = 0;
    static uint64_t presents = 0;
    if (const uint32_t maps = host->maps_generation(); ++presents % 8 == 0 && (!maps || maps != maps_seen)) {
        maps_seen = maps;
        // (one waiting, refused for room or past a present's 128 MB: not made for a pool the game freed, off the list below.
        // Wanted again, as a mirror given up is, by the first read of a pool made again over the same buffer)
        for (const auto& [pool, m] : mirrors_waiting)
            if (m->wanted && !inplace_current(pool, m->lo, m->hi)) m->wanted = false;
        size_t kept = 0;
        for (const auto& h : mirrors_held) {
            Mirror& m = *h.second;
            if (inplace_current(h.first, m.lo, m.hi)) {
                mirrors_held[kept++] = h;
                continue;
            }
            m.wanted = false;
            mirror_pages_mirror(h.first, m, false);   // (RX_D3D12_MIRROR_PAGES: its pointers read the pool again)
            dying.push_back({dev.signaled + 1, m.buf.p});
            m.buf.p = nullptr, m.cpu = nullptr;
            m.sums.clear(), m.read.clear();
            held -= m.hi - m.lo, dropped_all++, mst.dropped += (int64_t)(m.hi - m.lo);
        }
        mirrors_held.resize(kept);
    }
    if (!dying.empty()) {
        const uint64_t done = dev.fence->GetCompletedValue();
        size_t kept = 0;
        for (const auto& d : dying)
            if (d.first > done) dying[kept++] = d;
            else d.second->Release();
        dying.resize(kept);
    }
    uint64_t now = 0;
    size_t waits = 0;   // (those left waiting: refused for room, or past this present's 128 MB)
    for (size_t i = 0; i < mirrors_waiting.size(); i++) {
        const std::pair<ID3D12Resource*, Mirror*> w = mirrors_waiting[i];
        Mirror& m = *w.second;
        if (m.buf || !m.wanted || m.failed) {   // (wanted no more: its pool freed)
            m.waiting = false;
            continue;
        }
        const uint64_t n = m.hi - m.lo;
        if (held + n > cap) {   // (refused for room: its reads stay in place until there is room)
            if (!m.refused) m.refused = true, refused_all++, mst.refused++;
            mirrors_waiting[waits++] = w;
            continue;
        }
        if (now >= (128ull << 20)) {   // (made at the next present)
            mirrors_waiting[waits++] = w;
            continue;
        }
        m.waiting = false;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_GPU_UPLOAD;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = n;
        rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        void* p = nullptr;
        const D3D12_RANGE none{0, 0};
        if (FAILED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(m.buf.put()))) ||
            FAILED(m.buf->Map(0, &none, &p))) {
            m.buf.reset();
            m.failed = true, refused_all++, mst.refused++;
            continue;
        }
        m.cpu = static_cast<uint8_t*>(p), m.refused = false;
        if (mirror_audit_on()) m.sums.assign((n + 4095) >> 12, 0), m.read.assign((n + 4095) >> 12, 0);
        mirror_fill(m, m.lo, m.hi);
        name_object(m.buf.get(), "the VRAM mirror of pool %#llx-%#llx", (unsigned long long)m.lo, (unsigned long long)m.hi);
        mirror_pages_mirror(w.first, m, true);   // (RX_D3D12_MIRROR_PAGES: its pointers read it)
        mirrors_held.push_back(w);
        made_all += (int64_t)n, held += n, now += n, mst.made += (int64_t)n;
    }
    mirrors_waiting.resize(waits);
    mirrors_audit();
    static int64_t frames;
    if (++frames % 600 == 0) {
        uint64_t marked = 0, pointers = 0;
        for (const auto& [lo, hi] : gpu_pages) marked += hi - lo;
        for (const auto& [lo, hi] : pointer_pages) pointers += hi - lo;
        logf("d3d12: VRAM mirrors: %.1f MB held (%.1f MB made in all, %lld given up as the game freed their pools, %lld refused); "
             "the last 600 presents: %.1f MB made, %.1f MB given up, %.1f MB the CPU wrote copied in; reads there: %lld draws' "
             "geometry, %lld storage buffers; %lld reads in place over pages GPU work writes (%.1f MB of such pages, %zu ranges; "
             "the pointer tables' pools marked apart: %.1f MB, %zu ranges)",
             (double)held / 1048576.0, (double)made_all / 1048576.0, (long long)dropped_all, (long long)refused_all,
             (double)mst.made / 1048576.0, (double)mst.dropped / 1048576.0, (double)mst.synced / 1048576.0, (long long)mst.geo,
             (long long)mst.ssbo, (long long)mst.kept, (double)marked / 1048576.0, gpu_pages.size(), (double)pointers / 1048576.0,
             pointer_pages.size());
        mst = {};
        std::string c, mk;
        static const char* const kinds[kReadKinds] = {"geometry", "graphics stages' storage", "compute stages' storage",
                                                      "task and mesh stages' storage"};
        static const char* const wheres[kReadWheres] = {"mirror", "a copy", "in place: written", "the stage stores", "marked",
                                                        "only a live copy that went back marked",
                                                        "only a pointer table's pool marked",
                                                        "only a stage that stores global memory marked", "no mirror"};
        for (int k = 0; k < kReadKinds; k++) {
            c += k ? "; " : " ", c += kinds[k], c += ":";
            for (int w = 0; w < kReadWheres; w++) {
                const ReadCount& r = read_counts.reads[k][w];
                char b[160];
                snprintf(b, sizeof b, "%s %s %lld (%.0f MB)", w ? "," : "", wheres[w], (long long)r.n, (double)r.bytes / 1048576.0);
                c += b;
            }
        }
        static const char* const by[kReadKinds] = {"", "graphics, ", "compute, ", "task and mesh, "};
        static const char* const causes[kMarkCauses] = {"written", "global stores", "a table's entry", "a pointer table's pools",
                                                        "live copies going back"};
        for (int k = 0; k < kReadKinds; k++)
            for (int m = 0; m < kMarkCauses; m++)
                if (mark_counts.ever[k][m]) {
                    char b[160];
                    snprintf(b, sizeof b, "%s %s%s %.1f MB (%.1f ever)", mk.empty() ? "" : ";", by[k], causes[m],
                             (double)mark_counts.bytes[k][m] / 1048576.0, (double)mark_counts.ever[k][m] / 1048576.0);
                    mk += b;
                }
        log_long("d3d12: VRAM mirrors' census, the last 600 presents (views or reads, MB as bound):" + c);
        uint64_t stored = 0, backs = 0;
        for (const auto& [lo, hi] : store_pages) stored += hi - lo;
        for (const auto& [lo, hi] : back_pages) backs += hi - lo;
        char head[260];
        snprintf(head, sizeof head, "d3d12: VRAM mirrors' marks: stages that store global memory's apart %.1f MB, %zu ranges; live "
                 "copies that went back apart %.1f MB, %zu ranges; the new bytes, by stage and why:", (double)stored / 1048576.0,
                 store_pages.size(), (double)backs / 1048576.0, back_pages.size());
        log_long(head + (mk.empty() ? std::string(" none") : mk));
        read_counts = {};
        for (auto& row : mark_counts.bytes)
            for (uint64_t& v : row) v = 0;
    }
}

// doc: docs/d3d12.md#38-the-storage-buffer-tables-in-a-loop
/// (replay_mu; RX_D3D12_GP_TABLE=3) Whether the draw or dispatch being taken must search the storage buffers for its global
/// loads, which otherwise read the guest page table alone (its pushed word's bit 0, push_block). storage_view sets it for a
/// binding of a stage that loads global memory whose memory is not what the table gives: a live copy written (by an earlier
/// draw of the list, or by this one: a written view, a stage that stores global memory, a bounce now), a snapshot in the
/// storage ring, a range outside the table's windows, or a pointer table's pool on the other side of the mirror twin from the
/// list's table. A clean live copy is the pool's bytes: noted, and looked at again as the push block is made, once every stage
/// took its views. Reset at each take (take_all); counted for rings_line, by the first reason
enum GpWhy {
    kGpCopyWritten, kGpCopyStores, kGpCopyDirty, kGpBounced, kGpSnapshot, kGpOutside, kGpPointerPool, kGpNoTable, kGpBatch, kGpWhys
};
struct GpRule {
    bool search = false;
    int why = -1;
    std::vector<std::pair<uint64_t, uint64_t>> clean;   // (live copies a stage with global memory binds clean: lo, hi)
    int64_t draws = 0, searched = 0, by[kGpWhys] = {};
} gp_rule;
int64_t st_gp_searching = 0;   // (RX_D3D12_GP_TABLE=4: draws and dispatches drawn with S's pipeline, for rings_line)

/// (RX_D3D12_GP_TABLE=3 or 4) Whether the rule is made: which draws' bindings the table does not give
bool gp_decides() { return gp_table_mode() == 3 || gp_table_mode() == 4; }
/// Whether p's draws choose by the pushed word's bit 0 (3)
/// (not a compute program that has no search, compute_table_alone: to it the bit would be a part of the table's address)
bool gp_per_draw(const Program& p) { return gp_table_mode() == 3 && !(p.compute && compute_table_alone()); }
/// (RX_D3D12_GP_TABLE=4) Whether p's draws choose by their pipeline: T's, or S's (Program::search, mesh_cs_search) for one that
/// must search
bool gp_two(const Program&) { return gp_table_mode() == 4; }

void gp_note(GpWhy why) {
    if (!gp_rule.search) gp_rule.why = why;
    gp_rule.search = true;
}

void gp_reset() {
    gp_rule.search = false, gp_rule.why = -1;
    gp_rule.clean.clear();
}

/// (storage_view) A binding in a live copy [lo, hi): the table reads the pool behind it, right only while the copy stays clean
/// (and only inside the table's windows)
void gp_live_copy(bool written, bool stores, bool dirty, uint64_t lo, uint64_t hi) {
    if (written) gp_note(kGpCopyWritten);
    else if (stores) gp_note(kGpCopyStores);   // (its global stores may reach the copy, unmarked)
    else if (dirty) gp_note(kGpCopyDirty);
    else if (mkwvk::page_table_outside(lo, hi)) gp_note(kGpOutside);
    else gp_rule.clean.emplace_back(lo, hi);
}

/// (storage_view) A binding in place or in its pool's VRAM mirror, or a copy made for it now (bounced): a copy this draw writes,
/// live from now; a range outside the table's windows (no entry there: the table reads 0); a pointer table's pool on the other
/// side from the list's table (the main table reads the pool where the mirror took its stores, the twin the mirror where the
/// pool did)
void gp_in_place(bool bounced, uint64_t lo, uint64_t hi, bool pointer_pool, bool mirrored, bool twin) {
    if (bounced) gp_note(kGpBounced);
    if (mkwvk::page_table_outside(lo, hi)) gp_note(kGpOutside);
    if (pointer_pool && !bounced && mirrored != twin) gp_note(kGpPointerPool);
}

/// A push block's page table word: bit 0 set (its draw's global loads search first), or whether it is
void gp_push_search(uint32_t* push) {
    uint8_t* b = reinterpret_cast<uint8_t*>(push) + Shader::Backend::SPIRV::GUEST_PAGES_PUSH_OFFSET;
    b[0] |= 1;   // (the word's low byte: little-endian)
}
/// (compute_table_alone) push as the mesh fallback's task and mesh stages take it, which have no search: without the bit, to them a
/// part of the table's address. The draw after them, its fragment stage, chooses by it
struct CsPush {
    uint32_t w[kPushWords];
    explicit CsPush(const uint32_t* push) {
        std::memcpy(w, push, sizeof w);
        if (compute_table_alone()) reinterpret_cast<uint8_t*>(w)[Shader::Backend::SPIRV::GUEST_PAGES_PUSH_OFFSET] &= 0xfe;
    }
};
bool gp_push_searches(const uint32_t* push) {
    return reinterpret_cast<const uint8_t*>(push)[Shader::Backend::SPIRV::GUEST_PAGES_PUSH_OFFSET] & 1;
}

/// A storage buffer's raw UAV at `at` (element k of descriptor d): of the guest memory its address and size in the stage's banks
/// name, from its 16-byte aligned base as the translated shader addresses it (HostTranslateInfo::min_ssbo_alignment). In place
/// when its pool is opened so (inplace_buffer): what the shader stores reaches guest memory, later passes and the CPU (through
/// VRAM when a dispatch's atomics write it: the bounce above). Otherwise a snapshot, kStorageCap at most, whose stores stay in
/// it. false: none (a null view goes there)
bool storage_view(const State& s, const Stage& st, const Shader::StorageBufferDescriptor& d, uint32_t k,
                  D3D12_CPU_DESCRIPTOR_HANDLE at, bool* no_ring = nullptr) {
    const uint32_t off = d.cbuf_offset + k * 16;
    uint64_t addr = 0, size = 0;
    bool bare = false;
    if (!storage_bound(s, st, d, k, &addr, &size, &bare)) return false;
    const uint64_t base = addr & ~15ull;
    uint64_t n = std::max<uint64_t>((size + (addr - base) + 3) & ~3ull, 16);   // (in place: inplace_words)
    const bool gp_on = gp_decides() && st.info.uses_global_memory;   // (RX_D3D12_GP_TABLE=3's and 4's rule: gp_rule)
    {
        const bool timed = inplace_timed();
        const int64_t t0 = timed ? work_clock() : 0;
        uint64_t offset = 0, avail = 0;
        if (ID3D12Resource* in = inplace_buffer(base, &offset, &avail, bind_need(n, bare, d.is_written), d.is_written)) {
            const uint64_t words = inplace_words(size + (addr - base), avail), end = base + words * 4;
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.Format = DXGI_FORMAT_R32_TYPELESS;
            u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            u.Buffer.FirstElement = offset / 4;
            u.Buffer.NumElements = (UINT)words;
            u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            ID3D12Resource* viewed = in;
            bool copied = false;
            if (LiveRange* r = live.holding(base, end)) {   // (inside a live copy: the copy; a home went live in live_prepare)
                buffer_use_now(copy_buf(*r), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                u.Buffer.FirstElement = (r->at + (base - r->lo)) / 4;
                viewed = copy_buf(*r);
                if (gp_on) gp_live_copy(d.is_written, st.info.stores_global_memory, r->dirty, base, end);
                if (d.is_written) r->dirty = true;
            } else {
                if (!live.v.empty()) {   // (over part of a live copy: live_prepare sent it back, unless the views changed since)
                    std::vector<LiveRange> out;
                    live.take_over(base, end, &out);
                    if (!out.empty())
                        if (ID3D12GraphicsCommandList* l = cmd()) live_back(l, out);
                }
                if (d.is_written)   // (written in place over part of a home: the pool changes under it)
                    for (uint64_t lo : homes.over(base, end)) homes.drop(lo);
            }
            // (a draw's copy only in a home: its take is made again on the next list after the copy (copy_split), and the bounce
            // ring's slot would go with this one)
            if (viewed == in && (bounce_here || bounce_draw) && st.storage_atomics && d.is_written && !bare &&
                words * 4 <= bounce_cap() && bounce_alone(s, st, d, k, base, end)) {
                ID3D12GraphicsCommandList* l = cmd();
                if (l && homes_on()) back_diff_ready();   // (the shadows, before the first home)
                Home* h = l && homes_on() && end <= kHomesBelow
                              ? homes.make(base, end, in, offset, home_frame, dev.fence->GetCompletedValue())
                              : nullptr;
                ID3D12Resource* to = h ? home_buf.get() : bounce_buf.get();
                const uint64_t slot = h ? h->at : l && !bounce_draw ? bounce.alloc(words * 4, 256) : kNone;
                if (l && slot != kNone && live.add({base, end, in, offset, slot, h ? to : nullptr, true, bounce_draw != nullptr})) {
                    diag_aside("the bounce: copies into VRAM");
                    buffer_use(l, in, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    buffer_use(l, to, D3D12_RESOURCE_STATE_COPY_DEST);
                    l->CopyBufferRegion(to, slot, in, offset, words * 4), list_copied();
                    if (h) shadow_copy(l, slot, words * 4);
                    buffer_use(l, to, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    diag_aside_end();
                    live_in_bytes += (int64_t)words * 4;
                    if (h) h->gen = memory_generation(), h->live = true;
                    fresh_n += bounce_draw != nullptr;
                    u.Buffer.FirstElement = slot / 4;
                    viewed = to;
                    copied = true;
                    if (!bounce_draw && st_bounced++ == 0)
                        logf("d3d12: a dispatch's atomics write a storage buffer of a pool opened in place: it runs on a copy in "
                             "VRAM, live until it goes back, and kept for the range's next bounce (RX_D3D12_NO_ATOMIC_BOUNCE=1: in "
                             "place; RX_D3D12_LIVE_BOUNCE=0: back after each dispatch; RX_D3D12_BOUNCE_HOMES=0: not kept)");
                    if (bounce_draw && st_bounced_draws++ == 0)
                        logf("d3d12: a draw's atomics write a storage buffer of a pool opened in place: it runs on a home in VRAM "
                             "as a dispatch's would, copied in on the list before the draw's own (RX_D3D12_NO_DRAW_BOUNCE=1: in "
                             "place)");
                } else if (h) {
                    homes.drop(h->lo);   // (made for a copy that did not go live)
                }
            }
            // (the VRAM mirrors: a view the stage may store through is marked, and only another may take a mirror. A stage that
            // stores global memory may store through any storage buffer it binds, whatever the descriptor says: the global memory
            // functions take the first that holds the address (spirv_emit_context.cpp), and the task and mesh stages' table at
            // c0+0x880 is unwritten in their descriptors (translate_program.cpp AddGlobalTables). A pointer table's pool in a
            // list that leaves its marks out (by default: RX_D3D12_POINTER_MARKS) takes the mirror whoever binds it, as Vulkan
            // binds those pools: the GPU's, a store through one kept in the mirror, as the reads of it there find it)
            bool mirrored = false;
            const bool stored = d.is_written || st.info.stores_global_memory;
            const bool gpu_pool = d.cbuf_index == 0 && d.cbuf_offset == 0x880 && d.count == 3 && !list_switches().pointer_marks;
            if (stored) copy_pools_mark(base, end);
            if (mirrors_wanted() && stored) mark_view(st, d, k, base, end, 0);
            if (mirrors_wanted() && viewed == in && (!stored || gpu_pool))
                if (ID3D12Resource* m = mirror_read(in, base - offset, base + avail, base, end, &mst.ssbo); m != in) {
                    viewed = m, mirrored = true;
                    buffer_use_now(m, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
            if (gp_on && (copied || viewed == in || mirrored))   // (a live copy of it: gp_live_copy, above)
                gp_in_place(copied, base, end, gpu_pool, mirrored, mirror_pages_on());
            sysmem_reads += viewed == in;   // (in the pool, in system memory: RX_D3D12_GPU_TIMES' draws)
            read_census(st.nvn_stage >= 6 ? kReadMesh : st.nvn_stage == 5 ? kReadCompute : kReadGraphics,
                        mirrored                       ? kInMirror
                        : viewed != in                 ? kInCopy
                        : d.is_written                 ? kInPlaceWritten
                        : st.info.stores_global_memory ? kInPlaceStores
                                                       : marked_where(base, end),
                        end - base);
            raw_uav(viewed, u, at);
            // (the pool too when bounced: the stage's other views of it)
            buffer_use_now(in, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            inplace_count(timed ? work_clock() - t0 : -1, (int64_t)words * 4);
            if (dlog) {
                char b[140];
                snprintf(b, sizeof b, " ssbo c%u+%#x %#llx+%#llx%s in place%s%s;", d.cbuf_index, off, (unsigned long long)addr,
                         (unsigned long long)size, bare ? " (bare)" : "", d.is_written ? " written" : "",
                         copied      ? ", bounced through VRAM"
                         : mirrored  ? ", in its pool's VRAM mirror"
                         : viewed != in ? ", in a live copy in VRAM"
                                        : "");
                *dlog += b;
            }
            return true;
        }
    }
    if (gp_on) gp_note(kGpSnapshot);   // (a snapshot in the storage ring: not in the table)
    if (n > kStorageCap) {
        static int logged;
        if (logged++ < 8)
            logf("d3d12: a storage buffer of %llu bytes is read as its first %llu", (unsigned long long)n,
                 (unsigned long long)kStorageCap);
        n = kStorageCap;
    }
    if (d.is_written) {
        static int logged;
        if (logged++ < 4) logf("d3d12: a shader writes a storage buffer: its stores stay on the GPU, in the snapshot it was given");
    }
    if (!storage.size) {   // (a snapshot needs the upload ring; a pool opened in place above does not)
        if (no_ring) *no_ring = true;
        return false;
    }
    const uint64_t got = storage.alloc(n, 256);
    if (got == kNone) return false;
    const int64_t t0 = work_clock();
    ub_read(base, storage_cpu + got, n);   // (with the stream's uniform updates over it)
    work_add(kWorkStorage, work_clock() - t0, (int64_t)n);
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.FirstElement = got / 4;
    u.Buffer.NumElements = (UINT)(n / 4);
    u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    view_uav(storage_buf.get(), nullptr, &u, at);
    if (dlog) {
        char b[120];
        snprintf(b, sizeof b, " ssbo c%u+%#x %#llx+%#llx%s;", d.cbuf_index, off, (unsigned long long)addr, (unsigned long long)size,
                 d.is_written ? " written" : "");
        *dlog += b;
    }
    return true;
}

int64_t st_samps_memo = 0, st_samps_asked = 0;   // (replay_mu, RX_D3D12_MEMOS & 16: rings_line's window)
/// (replay_mu, RX_D3D12_MEMOS & 16) A stage's last sampler table, a slot each by the stage, by what it was made of: what each
/// sampler register took (its sampler id, or none, and whether its texture is a shadow's), the sampler registrations'
/// generation, the heap's round, the Anisotropic filtering row's, the upscaler's mip bias and the border mode (another stage's in the slot with the same is the same table). Half the market's draws bind the same textures as their stage's last, and making
/// the table (each sampler's parameters looked up and described, the table hashed) took 3 % of the replay thread's time on
/// the CPU there
struct SampAsked {
    uint64_t gen = 0, round = 0;
    int border = 0;
    uint32_t aniso = 0, first = 0;
    float bias = 0;
    std::vector<uint32_t> keys;
};
constexpr size_t kSampsAsked = 1024;
SampAsked samps_asked[kSampsAsked];
/// A sampler register's key: the sampler id its texture's handle names (bit 1 set), bit 0 when its texture is a shadow's, and bit 2
/// when the Anisotropic filtering row's is added (0: a default sampler). Not for a texture that shows one level, as the game's own
/// pictures it reads back: there the filter takes texels across an object's edge (gpu/vk/vk_draw.cpp sampler_make)
uint32_t sampler_key(uint32_t h, bool depth, bool aniso) { return (h ? (h >> 20) << 3 | (aniso ? 4u : 0u) | 2u : 0u) | (depth ? 1u : 0u); }
/// The sampler descriptions of the keys (sampler_key's); aniso: the row's, so many times (settings_anisotropy); bias: what the upscaler
/// adds to the mip bias of the game's world materials, those it biases below 0 (upscale_lod_bias)
void samplers_of(const std::vector<uint32_t>& keys, uint32_t aniso, float bias, std::vector<D3D12_SAMPLER_DESC>& samps) {
    samps.assign(keys.size(), default_sampler());
    for (size_t r = 0; r < keys.size(); r++) {
        const uint32_t k = keys[r];
        const bool depth = k & 1;
        nvn_samp_par sp;
        // (a shadow texture's sampler compares: D3D12 takes the comparison from the sampler, the default's too)
        if (k & 2 && sampler_of((int)(k >> 3), &sp)) {
            sampler_desc(sp, depth, k & 4 && !sp.reduction ? aniso : 0, &samps[r]);   // (a min / max sampler stays the game's)
            if (sp.lod_bias < 0.0f) samps[r].MipLODBias = std::max(samps[r].MipLODBias + bias, D3D12_MIP_LOD_BIAS_MIN);
        } else if (depth) {
            samps[r].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
            samps[r].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        }
    }
}

/// A stage's sampler table for its sampler registers' keys (sampler_key's; samps: the thread's to describe them in): the
/// stage's last when nothing it was made under moved (RX_D3D12_MEMOS & 16), else sampler_table's
uint32_t stage_samplers(const Stage& st, const std::vector<uint32_t>& keys, uint32_t aniso, float bias,
                        std::vector<D3D12_SAMPLER_DESC>& samps) {
    const bool memo = memos_now.load(std::memory_order_relaxed) & 16;
    SampAsked* a = memo ? &samps_asked[((uintptr_t)&st * 0x9E3779B97F4A7C15ull) >> 54] : nullptr;
    static_assert(kSampsAsked == 1u << (64 - 54), "the hash's bits are the memo's slots");
    const uint64_t gen = sampler_generation();
    const int border = border_mode();
    if (a) st_samps_asked++;
    if (a && !a->keys.empty() && a->gen == gen && a->round == samplers.resets && a->border == border &&
        a->aniso == aniso && a->bias == bias && a->keys == keys)
        return st_samps_memo++, a->first;
    samplers_of(keys, aniso, bias, samps);
    const uint32_t first = sampler_table(samps.data(), (uint32_t)samps.size());
    // (the heap's round after the table: a full heap moved it, and the table is the next heap's)
    if (a) a->gen = gen, a->round = samplers.resets, a->border = border, a->aniso = aniso, a->bias = bias, a->first = first, a->keys = keys;
    return first;
}

/// One stage's descriptors written: false when a ring has no room. When the sampler heap in use was full (samplers.resets
/// moved), the tables taken before are in the heap left: the caller takes them again
bool stage_tables(const State& s, const Stage& st, Tables* t) {
    const Shader::Info& info = st.info;
    for (int c = 0; c < kClasses; c++) t->n[c] = st.count[c];
    const uint64_t views_n = (uint64_t)t->n[kCbv] + t->n[kSrv] + t->n[kUav];
    if (views_n) {
        t->first = views.alloc(views_n, 1);
        if (t->first == kNone) return false;
    }
    const uint64_t srv0 = t->first + t->n[kCbv], uav0 = srv0 + t->n[kSrv];
    thread_local std::vector<uint8_t> written;   // (kept: a draw's tables allocate nothing)
    written.assign(views_n, 0);
    const auto mark = [&](uint64_t slot) {
        if (slot - t->first < views_n) written[slot - t->first] = 1;
    };
    // constant buffers
    for (size_t i = 0; i < info.constant_buffer_descriptors.size() && i < st.cbuf_reg.size(); i++) {
        const uint16_t reg = st.cbuf_reg[i];
        if (reg == Stage::kNoReg) continue;
        const auto& d = info.constant_buffer_descriptors[i];
        for (uint32_t k = 0; k < d.count && reg + k < t->n[kCbv]; k++) {
            D3D12_GPU_VIRTUAL_ADDRESS va;
            uint32_t size;
            if (!constant_buffer(s, st, d.index + k, &va, &size)) return false;
            if (!va && d.index + k < info.constant_buffer_used_sizes.size() && info.constant_buffer_used_sizes[d.index + k]) {
                static int told;   // (a constant buffer the stage reads and nothing binds: its view null)
                if (told++ < 24)
                    logf("d3d12: draws: NVN stage %d reads %u bytes of constant buffer %u, which nothing binds: a null view",
                         st.nvn_stage, info.constant_buffer_used_sizes[d.index + k], d.index + k);
            }
            cbv_at(va, (size + 255) & ~255u, view_at(t->first + reg + k));
            mark(t->first + reg + k);
        }
    }
    // textures and their samplers (a combined sampler's register is its texture's)
    thread_local std::vector<D3D12_SAMPLER_DESC> samps;
    thread_local std::vector<uint32_t> skeys;
    skeys.assign(t->n[kSampler], 0);
    const uint32_t aniso = settings_anisotropy();
    const float bias = upscale_lod_bias(temporal_drawing());
    static const bool table_whole = getenv("RX_VK_HANDLE_TABLE_COUNT") && !env_on("RX_VK_HANDLE_TABLE_COUNT");
    thread_local std::vector<uint32_t> table;
    for (size_t i = 0; i < info.texture_descriptors.size() && i < st.tex_reg.size(); i++) {
        const uint16_t reg = st.tex_reg[i];
        if (reg == Stage::kNoReg) continue;
        const auto& d = info.texture_descriptors[i];
        const bool is_table = d.handle_program != ~0U && d.count > 1;
        if (is_table) {
            table.resize(d.count);
            st_table_live += table_handles(
                info, d.handle_program, d.count, table.data(), table_whole,
                [&](uint32_t index, uint32_t offset) { return stage_cbuf_word(s, st, index, offset); },
                [](uint64_t at, void* out, size_t n) { ub_read(at, out, n); });
            st_table_all += d.count;
        }
        if (dlog && reg + d.count > t->n[kSrv]) {   // (registers past the table's: not bound)
            char b[96];
            snprintf(b, sizeof b, " t%zu: registers %u+%u past the table's %u;", i, (unsigned)reg, d.count, t->n[kSrv]);
            *dlog += b;
        }
        for (uint32_t k = 0; k < d.count && reg + k < t->n[kSrv]; k++) {
            const bool pointer = st.nvn_stage == 1 ? handle_is_storage_pointer(info, d, k) : d.handle_is_pointer_word;
            const uint32_t h = is_table ? table[k] : pointer ? 0 : handle_of(s, st, d, k);
            const D3D12_CPU_DESCRIPTOR_HANDLE at = view_at(srv0 + reg + k);
            if (dlog) {   // (which descriptor, which register; and why none is bound when none is)
                char b[120];
                int n = snprintf(b, sizeof b, " t%zu.%u r%u", i, k, (unsigned)(reg + k));
                if (!h)
                    snprintf(b + n, sizeof b - n, " %s c%u+%#x;",
                             pointer ? "a pointer word, no texture:" : "handle 0 at", d.cbuf_index,
                             d.cbuf_offset + (k << d.size_shift));
                *dlog += b;
            }
            bool several = false;
            if (!h || !texture_view(s, h, d, at, &several))
                null_srv(at, srv_dimension(d.type, d.is_multisample),
                         d.is_integer ? DXGI_FORMAT_R32_UINT : d.is_depth ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM);
            mark(srv0 + reg + k);
            if (reg + k >= skeys.size()) continue;
            skeys[reg + k] = sampler_key(h, d.is_depth, aniso && several);
            if (dlog) {   // (its sampler: address modes, border colour)
                samplers_of(skeys, aniso, bias, samps);
                const D3D12_SAMPLER_DESC& sd = samps[reg + k];
                char b[128];
                snprintf(b, sizeof b, " s%u filter %#x address %d/%d/%d border (%g %g %g %g);", (unsigned)(reg + k), (unsigned)sd.Filter,
                         (int)sd.AddressU, (int)sd.AddressV, (int)sd.AddressW, sd.BorderColor[0], sd.BorderColor[1], sd.BorderColor[2],
                         sd.BorderColor[3]);
                *dlog += b;
            }
        }
    }
    // texel buffers (SRVs) and image buffers (UAVs)
    for (size_t i = 0; i < info.texture_buffer_descriptors.size() && i < st.texbuf_reg.size(); i++) {
        const uint16_t reg = st.texbuf_reg[i];
        if (reg == Stage::kNoReg) continue;
        for (uint32_t k = 0; k < info.texture_buffer_descriptors[i].count && reg + k < t->n[kSrv]; k++) {
            null_srv(view_at(srv0 + reg + k), D3D12_SRV_DIMENSION_BUFFER, DXGI_FORMAT_R32_UINT);
            mark(srv0 + reg + k);
        }
    }
    for (size_t i = 0; i < info.image_buffer_descriptors.size() && i < st.imgbuf_reg.size(); i++) {
        const uint16_t reg = st.imgbuf_reg[i];
        if (reg == Stage::kNoReg) continue;
        for (uint32_t k = 0; k < info.image_buffer_descriptors[i].count && reg + k < t->n[kUav]; k++) {
            null_uav(view_at(uav0 + reg + k), D3D12_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_UINT, false);
            mark(uav0 + reg + k);
        }
    }
    // images and storage buffers (UAVs)
    for (size_t i = 0; i < info.image_descriptors.size() && i < st.img_reg.size(); i++) {
        const uint16_t reg = st.img_reg[i];
        if (reg == Stage::kNoReg) continue;
        const auto& d = info.image_descriptors[i];
        for (uint32_t k = 0; k < d.count && reg + k < t->n[kUav]; k++) {
            const uint32_t h = handle_of(s, st, d, k);
            const D3D12_CPU_DESCRIPTOR_HANDLE at = view_at(uav0 + reg + k);
            if (!h || !image_view(h, d, at))
                null_uav(at, uav_dimension(d.type), d.is_integer ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R8G8B8A8_UNORM, false);
            mark(uav0 + reg + k);
        }
    }
    for (size_t i = 0; i < info.storage_buffers_descriptors.size() && i < st.ssbo_reg.size(); i++) {
        const uint16_t reg = st.ssbo_reg[i];
        if (reg == Stage::kNoReg) continue;
        const auto& d = info.storage_buffers_descriptors[i];
        for (uint32_t k = 0; k < std::max(1u, d.count) && reg + k < t->n[kUav]; k++) {
            const D3D12_CPU_DESCRIPTOR_HANDLE at = view_at(uav0 + reg + k);
            bool no_ring = false;
            if (!storage_view(s, st, d, k, at, &no_ring)) {
                if (no_ring) {   // (a bound buffer whose snapshot needs the upload ring: leave the draw out, not a null UAV reading zeros)
                    static int told;
                    if (told++ < 8)
                        logf("d3d12: draws: no GPU upload heap for the storage ring, and a storage buffer is not in a pool "
                             "opened in place: the draw is left out");
                    return false;
                }
                null_uav(at, D3D12_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_TYPELESS, true);   // (nothing bound there)
            }
            mark(uav0 + reg + k);
        }
    }
    // (a register no descriptor named: null, so the table holds no stale view)
    for (uint64_t j = 0; j < views_n; j++) {
        if (written[j]) continue;
        const uint64_t slot = t->first + j;
        if (slot < srv0) {
            cbv_at(0, 0, view_at(slot));
        } else if (slot < uav0) {
            null_srv(view_at(slot), D3D12_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM);
        } else {
            null_uav(view_at(slot), D3D12_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_TYPELESS, true);
        }
    }
    if (!skeys.empty()) t->samplers = stage_samplers(st, skeys, aniso, bias, samps);
    return true;
}

/// Every stage's tables
bool program_tables(const State& s, const Program& p, Tables* t) {
    for (size_t k = 0; k < p.stages.size() && k < 2; k++)
        if (!stage_tables(s, p.stages[k], &t[k])) return false;
    return true;
}

// doc: docs/d3d12.md#6-sync
/// Whether a draw begins a command list of its own: the open list holds a copy or a resolve since its last draw. On the B580 a
/// draw recorded after a copy in the same list faulted now and then (DRED: a page fault in that draw, at an address no resource
/// holds); in a list of its own it did not. RX_D3D12_NO_COPY_SPLIT=1: recorded on the copy's list
bool copy_split_due() {
    static const bool on = [] {
        const bool off = env_on("RX_D3D12_NO_COPY_SPLIT");
        if (off) logf("d3d12: RX_D3D12_NO_COPY_SPLIT: a draw after a copy is recorded on the copy's command list");
        return !off;
    }();
    // (a mesh batch waiting: recorded first, its copies are the open list's then; the draw after them begins one of its own)
    return on && (copied_at == flushes || mesh_batch_pending);
}

/// (take_all, before a draw's take) the open list sent when the draw is due to begin one of its own
void copy_split(bool global) {
    if (!copy_split_due()) return;
    st_splits++;
    if (!global) st_splits_bare++;
    const OnTheWay way;
    cmd_flush();
}

/// What a draw or a dispatch takes from the rings, taken again when the open list went to the GPU on the way (a ring or the
/// sampler heap was full): what it took before is freed with that list's work, and may be written over before its own runs. A
/// draw's (draw: 1, 2 with global memory) is taken on a list of its own when the open one holds a copy (copy_split), its take's
/// copies too (a texture's upload, a live copy's way back): those go with the list, and the take is made again on the next
template <class F>
bool take_all(F&& take, int draw = 0) {
    for (int attempt = 0; attempt < 4; attempt++) {
        if (draw) copy_split(draw == 2);
        const uint64_t f0 = flushes, r0 = samplers.resets;
        gp_reset();   // (RX_D3D12_GP_TABLE=3: the take's bindings decide, each attempt's own)
        if (!take()) return false;
        if (flushes == f0 && samplers.resets == r0 && !(draw && copy_split_due())) return true;
    }
    return false;
}

/// One stage's tables at the root parameters of stage k (a graphics root's vertex 0 and fragment 1; the compute root's 0)
void set_stage_tables(ID3D12GraphicsCommandList* l, bool compute, size_t k, const Tables& t) {
    const UINT base = 2 + (UINT)k * kTables;
    const uint64_t slots[3] = {t.first, t.first + t.n[kCbv], t.first + t.n[kCbv] + t.n[kSrv]};
    for (UINT c = 0; c < 3; c++) {
        const D3D12_GPU_DESCRIPTOR_HANDLE h = view_gpu_at(t.n[c] ? slots[c] : 0);
        if (compute) l->SetComputeRootDescriptorTable(base + c, h);
        else l->SetGraphicsRootDescriptorTable(base + c, h);
    }
    const D3D12_GPU_DESCRIPTOR_HANDLE sh{samp_gpu.ptr + (UINT64)(t.n[kSampler] ? t.samplers : 0) * samp_step};
    if (compute) l->SetComputeRootDescriptorTable(base + 3, sh);
    else l->SetGraphicsRootDescriptorTable(base + 3, sh);
}

void set_tables(ID3D12GraphicsCommandList* l, bool compute, const Program& p, const Tables* t) {
    for (size_t k = 0; k < p.stages.size() && k < 2; k++) set_stage_tables(l, compute, k, t[k]);
}

void set_heaps(ID3D12GraphicsCommandList* l) {
    if (heaps_set_at == flushes) return;
    ID3D12DescriptorHeap* heaps[2] = {view_heap.get(), samp_heap};
    l->SetDescriptorHeaps(2, heaps);
    heaps_set_at = flushes;
}

/// The root signatures, each with the table its stages follow guest pointers through (make_root: below shader model 6.6)
void graphics_root_use(ID3D12GraphicsCommandList* l) {
    l->SetGraphicsRootSignature(root_graphics.get());
    if (!dev.caps.heap_indexed) l->SetGraphicsRootDescriptorTable(2 + 2 * kTables, view_gpu);
}
void compute_root_use(ID3D12GraphicsCommandList* l) {
    l->SetComputeRootSignature(root_compute.get());
    if (!dev.caps.heap_indexed) l->SetComputeRootDescriptorTable(2 + kTables, view_gpu);
}

/// The open list's pipeline: set unless the list has it already (since its last send; list_state_lost forgets it)
void set_pso(ID3D12GraphicsCommandList* l, ID3D12PipelineState* pso) {
    if (pso_at == flushes && pso_set == pso) {
        st_pso_kept++;
        return;
    }
    l->SetPipelineState(pso);
    pso_set = pso;
    pso_at = flushes;
    st_pso_sets++;
}

/// The open list's primitive topology, the same way
void set_topology(ID3D12GraphicsCommandList* l, D3D12_PRIMITIVE_TOPOLOGY t) {
    if (topology_at == flushes && topology_set == t) return;
    l->IASetPrimitiveTopology(t);
    topology_set = t;
    topology_at = flushes;
}

/// The draw's push block in out. Returns whether its global loads must search (RX_D3D12_GP_TABLE=3 or 4: gp_rule), which with
/// 4 picks a graphics or compute program's pipeline (gp_two: no bit pushed then)
bool push_block(const Program& p, uint32_t width, uint32_t height, uint32_t out[kPushWords]) {
    std::memset(out, 0, kPushWords * 4);
    uint8_t* b = reinterpret_cast<uint8_t*>(out);
    const float one = 1.0f;
    std::memcpy(b + Shader::Backend::SPIRV::RESCALING_LAYOUT_DOWN_FACTOR_OFFSET, &one, 4);
    uint64_t table = 0;
    if (pages_cpu) {   // (guest memory's page table, as the Vulkan back end pushes it to every program: the pools all in it first)
        pools_open_all();
        table = (mirror_pages_on() ? kMirrorPagesView : kPagesView) << 32;   // (RX_D3D12_MIRROR_PAGES)
    }
    // (RX_D3D12_GP_TABLE=3: bit 0 sends the draw's global loads through the search first, spirv_emit_context.cpp table_per_draw;
    // clear, they read the table alone. As gp_rule says, with its clean live copies looked at again now that every stage took
    // its views; RX_D3D12_GP_TABLE_DRAWS=1 every draw searching, =2 none. With no table: the search, whose own lookup finds none.
    // RX_D3D12_GP_TABLE=4: the same rule, a graphics or compute program's draw choosing its pipeline by it, no bit pushed)
    bool search = false;
    if (gp_decides()) {
        if (!table) gp_note(kGpNoTable);
        for (const auto& [lo, hi] : gp_rule.clean) {
            if (gp_rule.search) break;
            if (const LiveRange* r = live.holding(lo, hi); r && r->dirty) gp_note(kGpCopyDirty);
        }
        const int draws = list_switches().gp_draws;
        search = !table || (draws == 1 || (draws == 0 && gp_rule.search));
        gp_rule.draws++;
        if (gp_rule.search) {
            gp_rule.searched++;
            if (gp_rule.why >= 0) gp_rule.by[gp_rule.why]++;
        }
        if (search && gp_per_draw(p)) table |= 1;
    }
    if (table) std::memcpy(b + Shader::Backend::SPIRV::GUEST_PAGES_PUSH_OFFSET, &table, 8);
    bool render_area = false;
    for (const Stage& st : p.stages) render_area |= st.info.uses_render_area;
    if (render_area) {   // (at the block's own offset, 0, over the rescaling words: gpu/vk/vk_draw.cpp push_constants)
        const float ra[4] = {(float)width, (float)height, 0.0f, 0.0f};
        std::memcpy(b + Shader::Backend::SPIRV::RENDERAREA_LAYOUT_OFFSET, ra, sizeof ra);
    }
    return search;
}

// ---------------------------------------------------------------- pipelines

/// A pipeline, made on a worker or where a draw waits for it first (d3d_jobs.cpp)
struct Pipe {
    JobRef job;                          // its making: pso is read once it is done (pipe_made)
    uint64_t program = 0;                // (its program's key, for the log)
    size_t bytes = 0;                    // (its shaders' DXIL)
    bool late = false;                   // (replay_mu) waited for as long as may be, and not made: not waited for again
    Ref<ID3D12PipelineState> pso;        // (null: the device refused it)
    D3D12_INPUT_ELEMENT_DESC e[16]{};    // (a graphics pipeline's input elements, for the worker)
    std::function<bool()> make;          // (only while it is skipped, there was no memory to make it: pipe_again)
    int64_t skipped_at = 0;              // (when; both are its job's until that is done)
};
std::unordered_map<uint64_t, std::unique_ptr<Pipe>> pipelines;   // (replay_mu) by state key

// doc: docs/d3d12.md#37-the-pipeline-store
// The store's graphics pipelines made again from their shaders on the idle lane: Intel's driver draws slower with a pipeline
// its blob made (the B580's scene pass 4.3 ms, not 3.1). Each waits here for a present to put it in place (pipes_remade)
struct Remade {
    Pipe* pe;                    // (pipelines never lets one go)
    ID3D12PipelineState* pso;    // (a reference, held)
};
std::mutex remade_mu;
std::vector<Remade> remade;          // (remade_mu) made, not in place yet
std::atomic<int> remakes_left{0};    // the store's graphics pipelines being made again or waiting here
struct Retired {
    uint64_t at;                 // (the fence value that ends the work that drew with it)
    ID3D12PipelineState* pso;    // (a reference, held)
};
std::deque<Retired> retired;         // (replay_mu) the blobs' pipelines put out of use, oldest first

/// (graphics_pipeline's job) pe, made from the store's blob: made again from its shaders (d) on the idle lane, nothing
/// waiting, then put in place at a present
void remake_later(Pipe* pe, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, uint64_t pkey) {
    remakes_left++;
    job_push_idle([pe, d, pkey] {
        ID3D12PipelineState* pso = nullptr;
        const int64_t t0 = work_clock();
        const HRESULT hr = dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));   // (not the store's blob again)
        work_add(kWorkRemade, work_clock() - t0);
        if (FAILED(hr) || !pso) {   // (the blob's stays)
            remakes_left--;
            return;
        }
        name_object(pso, "program %016llx", (unsigned long long)pkey);
        std::lock_guard<std::mutex> g(remade_mu);
        remade.push_back({pe, pso});
    });
}

uint64_t fixed_key(const Fixed& f, uint64_t h) {
    h = hash_of(f.blend.AlphaToCoverageEnable, h);
    h = hash_of(f.blend.IndependentBlendEnable, h);
    for (const D3D12_RENDER_TARGET_BLEND_DESC& r : f.blend.RenderTarget) {   // (field by field: each has padding)
        const uint32_t w[10] = {(uint32_t)r.BlendEnable,    (uint32_t)r.LogicOpEnable,  (uint32_t)r.SrcBlend,
                                (uint32_t)r.DestBlend,      (uint32_t)r.BlendOp,        (uint32_t)r.SrcBlendAlpha,
                                (uint32_t)r.DestBlendAlpha, (uint32_t)r.BlendOpAlpha,   (uint32_t)r.LogicOp,
                                (uint32_t)r.RenderTargetWriteMask};
        h = hash_of(w, h);
    }
    h = hash_of(f.raster, h);
    const D3D12_DEPTH_STENCIL_DESC& d = f.depth;   // (field by field: it has padding)
    const uint32_t w[6] = {(uint32_t)d.DepthEnable, (uint32_t)d.DepthWriteMask, (uint32_t)d.DepthFunc, (uint32_t)d.StencilEnable,
                           d.StencilReadMask, d.StencilWriteMask};
    h = hash_of(w, h);
    h = hash_of(d.FrontFace, h);
    h = hash_of(d.BackFace, h);
    h = hash_of(f.sample_mask, h);
    h = hash_of(f.topology_type, h);
    return hash_of(f.strip_cut, h);
}

// doc: docs/d3d12.md#37-the-pipeline-store
/// A pipeline's key in the pipeline store: what made it, the same in every run. Each field of its description as a word of its
/// own, not the bytes between them (padding); what a pointer points to (shaders, input elements, stream output entries, their
/// names), not where it lies. Not the root signature (in the store's stamp: roots_hash) nor CachedPSO (what the store gives).
/// Two hashes of all of it, from two seeds (tests/test_d3d12_pipeline_store.py)
struct PipeKeyer {
    PipeKey k{0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull};
    explicit PipeKeyer(char kind) { val(kind); }
    void bytes(const void* p, size_t n) {
        val((uint64_t)n);
        if (n) k.a = hash_bytes(p, n, k.a), k.b = hash_bytes(p, n, k.b ^ 0x3c6ef372fe94f82bull);
    }
    template <class T> void val(T v) {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 8);
        uint64_t w = 0;
        std::memcpy(&w, &v, sizeof v);
        k.a = hash_of(w, k.a), k.b = hash_of(w, k.b ^ 0x3c6ef372fe94f82bull);
    }
    void text(const char* t) { bytes(t, t ? strlen(t) : 0); }
    void shader(const D3D12_SHADER_BYTECODE& s) { bytes(s.pShaderBytecode, s.pShaderBytecode ? s.BytecodeLength : 0); }
};

}  // namespace

PipeKey pipe_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    PipeKeyer k('G');
    for (const D3D12_SHADER_BYTECODE* s : {&d.VS, &d.PS, &d.DS, &d.HS, &d.GS}) k.shader(*s);
    const D3D12_STREAM_OUTPUT_DESC& so = d.StreamOutput;
    k.val(so.NumEntries);
    for (UINT i = 0; so.pSODeclaration && i < so.NumEntries; i++) {
        const D3D12_SO_DECLARATION_ENTRY& e = so.pSODeclaration[i];
        k.val(e.Stream), k.text(e.SemanticName), k.val(e.SemanticIndex), k.val(e.StartComponent), k.val(e.ComponentCount);
        k.val(e.OutputSlot);
    }
    k.val(so.NumStrides);
    for (UINT i = 0; so.pBufferStrides && i < so.NumStrides; i++) k.val(so.pBufferStrides[i]);
    k.val(so.RasterizedStream);
    k.val(d.BlendState.AlphaToCoverageEnable), k.val(d.BlendState.IndependentBlendEnable);
    for (const D3D12_RENDER_TARGET_BLEND_DESC& r : d.BlendState.RenderTarget) {
        k.val(r.BlendEnable), k.val(r.LogicOpEnable), k.val(r.SrcBlend), k.val(r.DestBlend), k.val(r.BlendOp);
        k.val(r.SrcBlendAlpha), k.val(r.DestBlendAlpha), k.val(r.BlendOpAlpha), k.val(r.LogicOp), k.val(r.RenderTargetWriteMask);
    }
    k.val(d.SampleMask);
    const D3D12_RASTERIZER_DESC& r = d.RasterizerState;
    k.val(r.FillMode), k.val(r.CullMode), k.val(r.FrontCounterClockwise), k.val(r.DepthBias), k.val(r.DepthBiasClamp);
    k.val(r.SlopeScaledDepthBias), k.val(r.DepthClipEnable), k.val(r.MultisampleEnable), k.val(r.AntialiasedLineEnable);
    k.val(r.ForcedSampleCount), k.val(r.ConservativeRaster);
    const D3D12_DEPTH_STENCIL_DESC& z = d.DepthStencilState;
    k.val(z.DepthEnable), k.val(z.DepthWriteMask), k.val(z.DepthFunc), k.val(z.StencilEnable), k.val(z.StencilReadMask);
    k.val(z.StencilWriteMask);
    for (const D3D12_DEPTH_STENCILOP_DESC* f : {&z.FrontFace, &z.BackFace})
        k.val(f->StencilFailOp), k.val(f->StencilDepthFailOp), k.val(f->StencilPassOp), k.val(f->StencilFunc);
    k.val(d.InputLayout.NumElements);
    for (UINT i = 0; d.InputLayout.pInputElementDescs && i < d.InputLayout.NumElements; i++) {
        const D3D12_INPUT_ELEMENT_DESC& e = d.InputLayout.pInputElementDescs[i];
        k.text(e.SemanticName), k.val(e.SemanticIndex), k.val(e.Format), k.val(e.InputSlot), k.val(e.AlignedByteOffset);
        k.val(e.InputSlotClass), k.val(e.InstanceDataStepRate);
    }
    k.val(d.IBStripCutValue), k.val(d.PrimitiveTopologyType), k.val(d.NumRenderTargets);
    for (const DXGI_FORMAT f : d.RTVFormats) k.val(f);
    k.val(d.DSVFormat), k.val(d.SampleDesc.Count), k.val(d.SampleDesc.Quality), k.val(d.NodeMask), k.val(d.Flags);
    return k.k;
}

PipeKey pipe_key(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d) {
    PipeKeyer k('C');
    k.shader(d.CS);
    k.val(d.NodeMask), k.val(d.Flags);
    return k.k;
}

namespace {

/// (a pipeline was refused) what its shaders need of the device, and which of it the device said it has not
void tell_needs(uint64_t key, uint64_t needs) {
    uint64_t lacks = 0;
    if (!dev.caps.fp64) lacks |= needs & kNeedsDoubles;
    if (!dev.caps.typed_loads) lacks |= needs & kNeedsTypedLoads;
    if (!dev.caps.int64) lacks |= needs & kNeedsInt64;
    if (!dev.caps.fp16) lacks |= needs & kNeedsNative16;
    logf("d3d12: program %016llx's shaders need: %s%s%s", (unsigned long long)key, dxil_feature_names(needs).c_str(),
         lacks ? "; this device has not: " : "", lacks ? dxil_feature_names(lacks).c_str() : "");
}

/// A pipeline made on a worker: from the pipeline store's blob of it when it has one (CachedPSO: the driver compiles nothing),
/// as before when it has none or the driver refuses it, and then kept in the store. stored: whether the store's blob made it
template <class Desc>
HRESULT pipeline_new(const Desc& d, const PipeKey& key, Ref<ID3D12PipelineState>& out, bool* stored) {
    const auto create = [&out](const Desc& c) {
        if constexpr (std::is_same_v<Desc, D3D12_COMPUTE_PIPELINE_STATE_DESC>)
            return dev.dev->CreateComputePipelineState(&c, IID_PPV_ARGS(out.put()));
        else
            return dev.dev->CreateGraphicsPipelineState(&c, IID_PPV_ARGS(out.put()));
    };
    *stored = false;
    std::vector<uint8_t> blob;
    bool refused = false;
    constexpr bool compute = std::is_same_v<Desc, D3D12_COMPUTE_PIPELINE_STATE_DESC>;
    const bool keeps = compute || pipestore_draws();
    warm_begin(early_root.load(std::memory_order_acquire), root_graphics.get());
    // (before the store: one that Precompile still has in the driver is waited for, and may be on the disk then, handed to nobody)
    if (warm_take(key, d.pRootSignature, out)) return *stored = compute, S_OK;   // (a graphics one is not a blob's, to be made again)
    if (keeps && pipestore_find(key, blob, !compute)) {
        Desc c = d;
        c.CachedPSO = {blob.data(), blob.size()};
        const int64_t t0 = work_clock();
        const HRESULT hr = create(c);
        if (SUCCEEDED(hr)) return *stored = true, pipestore_loaded(work_clock() - t0), hr;
        out.reset();
        refused = true;
        static std::atomic<int> told{0};
        if (told++ < 8)
            logf("d3d12: the pipeline store: the driver refused a blob (%#lx): the pipeline is made again", (unsigned long)hr);
    }
    const int64_t t0 = work_clock();
    const HRESULT hr = create(d);
    if (SUCCEEDED(hr) && keeps) pipestore_add(key, out.get(), !compute, refused);
    if (SUCCEEDED(hr)) warm_add(key, d, work_clock() - t0);
    return hr;
}

std::atomic<int64_t> st_pipes_same{0};   // pipelines another program had already
/// pipeline_new, but for one made in this run with the same shaders and state for another program (two variants of one may
/// differ in nothing the driver sees), which is taken: a compile less, and its memory. Not where the store's are made again (remake_later): what a
/// Pipe holds goes there once another takes its place. Else it stays for the run, and so does the reference here. Any worker
template <class Desc>
HRESULT make_pipeline(const Desc& d, Ref<ID3D12PipelineState>& out, bool* stored) {
    if (pipestore_remakes()) return pipeline_new(d, pipe_key(d), out, stored);
    static std::mutex mu;
    static std::map<std::pair<uint64_t, uint64_t>, ID3D12PipelineState*> same;   // (mu)
    const PipeKey key = pipe_key(d);
    {
        std::lock_guard<std::mutex> g(mu);
        if (const auto it = same.find({key.a, key.b}); it != same.end()) {
            *out.put() = it->second;
            out->AddRef();
            st_pipes_same.fetch_add(1, std::memory_order_relaxed);
            return *stored = true, S_OK;
        }
    }
    const HRESULT hr = pipeline_new(d, key, out, stored);
    if (SUCCEEDED(hr) && out) {
        std::lock_guard<std::mutex> g(mu);
        if (same.emplace(std::pair{key.a, key.b}, out.get()).second) out->AddRef();
    }
    return hr;
}

PipeVariety pipe_variety;   // (replay_mu)
PipeParts pipe_parts(const Fixed& fx, const InputLayout& il, const DXGI_FORMAT rtv[8], UINT nrt, DXGI_FORMAT dsv, int samples) {
    PipeParts p{};
    p[kPipeTargets] = hash_of(samples, hash_of(dsv, hash_of(nrt, hash_bytes(rtv, sizeof(DXGI_FORMAT) * 8, 1))));
    for (UINT i = 0; i < il.n; i++) {
        const D3D12_INPUT_ELEMENT_DESC& e = il.e[i];
        const uint32_t w[6] = {e.SemanticIndex, (uint32_t)e.Format, e.InputSlot, e.AlignedByteOffset, (uint32_t)e.InputSlotClass,
                               e.InstanceDataStepRate};
        p[kPipeVertices] = hash_of(w, p[kPipeVertices]);
    }
    const Fixed plain;
    p[kPipeBias] = hash_of(fx.raster.SlopeScaledDepthBias, hash_of(fx.raster.DepthBiasClamp, hash_of(fx.raster.DepthBias, 1)));
    Fixed f = plain;
    f.raster = fx.raster, f.strip_cut = fx.strip_cut, f.topology_type = fx.topology_type;
    f.raster.DepthBias = 0, f.raster.DepthBiasClamp = f.raster.SlopeScaledDepthBias = 0.0f;
    p[kPipeRaster] = fixed_key(f, 1);
    f = plain, f.blend = fx.blend, f.sample_mask = fx.sample_mask;
    p[kPipeBlend] = fixed_key(f, 1);
    f = plain, f.depth = fx.depth;
    p[kPipeDepth] = fixed_key(f, 1);
    return p;
}

int64_t st_pipes_memo = 0, st_pipes_asked = 0;   // (replay_mu, RX_D3D12_MEMOS & 8: rings_line's window)
/// (replay_mu, RX_D3D12_MEMOS & 8) What graphics_pipeline found for the last draws, by all it keys a pipeline by, compared
/// whole: most draws follow one of the last few with the same program and state, and the key's hashes and the map took 3 %
/// of the replay thread's time on the CPU standing in the market. The map keeps each Pipe for the run: a pointer stays good
struct PipeAsked {
    const std::vector<Stage>* sv = nullptr;
    UINT nrt = 0, n = 0;
    DXGI_FORMAT dsv = DXGI_FORMAT_UNKNOWN;
    int samples = 0;
    DXGI_FORMAT rtv[8]{};
    D3D12_INPUT_ELEMENT_DESC e[16]{};
    Fixed fx;
    Pipe* pipe = nullptr;
};
constexpr int kPipesAsked = 8;
PipeAsked pipes_asked[kPipesAsked];
int pipes_asked_next = 0;
Pipe* pipe_asked(const std::vector<Stage>* sv, const Fixed& fx, const InputLayout& il, const DXGI_FORMAT rtv[8], UINT nrt,
                 DXGI_FORMAT dsv, int samples) {
    for (PipeAsked& a : pipes_asked)
        if (a.pipe && a.sv == sv && a.nrt == nrt && a.n == il.n && a.dsv == dsv && a.samples == samples &&
            !std::memcmp(a.rtv, rtv, sizeof a.rtv) && !std::memcmp(a.e, il.e, sizeof il.e[0] * il.n) &&
            !std::memcmp(&a.fx, &fx, sizeof fx))
            return a.pipe;
    return nullptr;
}
void pipe_keep(const std::vector<Stage>* sv, const Fixed& fx, const InputLayout& il, const DXGI_FORMAT rtv[8], UINT nrt,
               DXGI_FORMAT dsv, int samples, Pipe* pipe) {
    PipeAsked& a = pipes_asked[pipes_asked_next];
    pipes_asked_next = (pipes_asked_next + 1) % kPipesAsked;
    a.sv = sv, a.nrt = nrt, a.n = il.n, a.dsv = dsv, a.samples = samples, a.pipe = pipe;
    std::memcpy(a.rtv, rtv, sizeof a.rtv);
    std::memcpy(a.e, il.e, sizeof il.e[0] * il.n);
    std::memcpy(&a.fx, &fx, sizeof fx);
}

/// The job that makes pe. make: false where there was no memory for it, which is no refusal of the device's: kept for pipe_again
std::function<void()> pipe_job(Pipe* pe, std::function<bool()> make) {
    return [pe, make = std::move(make)] {
        if (!make()) pe->make = make, pe->skipped_at = work_clock();
    };
}
/// (replay_mu) pe, which something draws with: made after all when it was skipped for want of memory and there is some now. It stayed
/// without a pipeline, and what draws with it was missing until the app was started again
Pipe* pipe_again(Pipe* pe) {
    if (!job_done(pe->job) || !pe->make) return pe;
    static SkippedPipelines skipped;
    if (!skipped.again(pe->skipped_at, work_clock(), [pe] { return memory_level() < 3 && memory_there(pipeline_bytes(pe->bytes), 0); })) return pe;
    std::function<bool()> make = std::exchange(pe->make, nullptr);
    pe->late = false;
    pe->job = job_push(pipe_job(pe, std::move(make)), false, pe->program, pe->bytes <= kSmallPipe, pe->bytes);
    return pe;
}

/// graphics_pipeline's: the pipeline by its state key, from the map or made
Pipe* graphics_pipeline_keyed(const std::vector<Stage>& sv, uint64_t pkey, const Fixed& fx, const InputLayout& il,
                              const DXGI_FORMAT rtv[8], UINT nrt, DXGI_FORMAT dsv, int samples) {
    uint64_t key = hash_of(&sv, 0x9e3779b97f4a7c15ull);
    key = fixed_key(fx, key);
    for (UINT i = 0; i < il.n; i++) {
        const D3D12_INPUT_ELEMENT_DESC& e = il.e[i];
        const uint32_t w[6] = {e.SemanticIndex, (uint32_t)e.Format, e.InputSlot, e.AlignedByteOffset, (uint32_t)e.InputSlotClass,
                               e.InstanceDataStepRate};
        key = hash_of(w, key);
    }
    key = hash_bytes(rtv, sizeof(DXGI_FORMAT) * 8, key);
    key = hash_of(nrt, key);
    key = hash_of(dsv, key);
    key = hash_of(samples, key);
    if (const auto it = pipelines.find(key); it != pipelines.end()) return pipe_again(it->second.get());
    pipe_variety.made(hash_of(&sv, 1), pipe_parts(fx, il, rtv, nrt, dsv, samples));
    auto made = std::make_unique<Pipe>();
    Pipe* pe = made.get();
    pe->program = pkey;
    std::copy(il.e, il.e + il.n, pe->e);   // (their SemanticName: input_layout's literal)
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_graphics.get();
    d.VS = {sv[0].dxil.data(), sv[0].dxil.size()};
    if (sv.size() > 1) d.PS = {sv[1].dxil.data(), sv[1].dxil.size()};
    pe->bytes = d.VS.BytecodeLength + d.PS.BytecodeLength;
    d.BlendState = fx.blend;
    d.SampleMask = fx.sample_mask;
    d.RasterizerState = fx.raster;
    d.DepthStencilState = fx.depth;
    d.InputLayout = {pe->e, il.n};
    d.IBStripCutValue = fx.strip_cut;
    d.PrimitiveTopologyType = fx.topology_type;
    d.NumRenderTargets = nrt;
    for (UINT i = 0; i < 8; i++) d.RTVFormats[i] = i < nrt ? rtv[i] : DXGI_FORMAT_UNKNOWN;
    d.DSVFormat = dsv;
    d.SampleDesc.Count = (UINT)std::max(samples, 1);
    // (one the driver never finished: no job and no pipeline, which its draws are left out for)
    // (whether its stages read the guest's memory by address, each such read being in its shader twice: for the log below)
    const bool reads_guest = std::any_of(sv.begin(), sv.end(), [](const Stage& st) { return st.info.uses_global_memory; });
    if (!program_endless(pkey) && !shaders_stopped(pkey, d.VS.pShaderBytecode, d.VS.BytecodeLength, d.PS.pShaderBytecode, d.PS.BytecodeLength))
        pe->job = job_push(pipe_job(pe, [pe, d, pkey, reads_guest] {
        const Waiting why("the driver makes the pipeline of program", pkey);
        const int64_t t0 = work_clock();
        bool stored = false;
        const bool there = device_there();
        draw_note(pkey, d);   // (for the next Precompile)
        if (!pipeline_memory(pe->bytes)) {   // (no room left for the driver's compiler: it writes null and closes the app)
            static std::atomic<int> told{0};
            if (told++ < 16)
                logf("d3d12: draws: program %016llx's pipeline is put off: no %zu MB free for the driver's compiler",
                     (unsigned long long)pkey, pipeline_bytes(pe->bytes) >> 20);
            return false;
        }
        const HRESULT hr = make_pipeline(d, pe->pso, &stored);
        const int64_t ns = work_clock() - t0;
        if (SUCCEEDED(hr)) name_object(pe->pso.get(), "program %016llx", (unsigned long long)pkey);
        work_add(stored ? kWorkStored : kWorkPipeline, ns);
        if (ns >= 250'000'000) {
            static std::atomic<int> told{0};
            if (told++ < (ns >= 5'000'000'000 ? 60 : 30))
                logf("d3d12: program %016llx's pipeline took %.0f ms to make, %zu bytes of DXIL (vertex %zu, fragment %zu%s)",
                     (unsigned long long)pkey, (double)ns / 1e6, pe->bytes, (size_t)d.VS.BytecodeLength, (size_t)d.PS.BytecodeLength,
                     reads_guest ? ", reads memory by address" : "");
        }
        if (stored && SUCCEEDED(hr) && pipestore_remakes()) remake_later(pe, d, pkey);   // (Intel's GPUs draw faster with one made from its shaders)
        if (FAILED(hr)) {
            pe->pso.reset();
            if (there && !device_there())
                pipeline_lost(pkey, ns, shaders_mark(d.VS.pShaderBytecode, d.VS.BytecodeLength, d.PS.pShaderBytecode, d.PS.BytecodeLength));
            static std::atomic<int> told{0};
            if (told++ < 40) {
                logf("d3d12: draws: program %016llx: no pipeline (%#lx): %u inputs, %u targets (first format %d), depth format %d, "
                     "%u samples",
                     (unsigned long long)pkey, (unsigned long)hr, d.InputLayout.NumElements, d.NumRenderTargets,
                     d.NumRenderTargets ? (int)d.RTVFormats[0] : 0, (int)d.DSVFormat, d.SampleDesc.Count);
                tell_needs(pkey, dxil_features(d.VS.pShaderBytecode, d.VS.BytecodeLength) |
                                     dxil_features(d.HS.pShaderBytecode, d.HS.BytecodeLength) |
                                     dxil_features(d.DS.pShaderBytecode, d.DS.BytecodeLength) |
                                     dxil_features(d.GS.pShaderBytecode, d.GS.BytecodeLength) |
                                     dxil_features(d.PS.pShaderBytecode, d.PS.BytecodeLength));
                debug_messages();
            }
        }
        return true;
    }), false, pkey, pe->bytes <= kSmallPipe, pe->bytes);
    pipelines.emplace(key, std::move(made));
    return pe;
}

// doc: docs/d3d12.md#36-workers
/// A graphics pipeline for a made program and the draw's state, by state key (the last draws' first, RX_D3D12_MEMOS & 8): made on a worker (job_push), its description
/// copied for it (the draw's input elements are gone by then; the program's DXIL stays where it is for the run). search
/// (RX_D3D12_GP_TABLE=4): with S's stages (Program::search), not T's
Pipe* graphics_pipeline(const Program& p, const Fixed& fx, const InputLayout& il, const DXGI_FORMAT rtv[8], UINT nrt,
                        DXGI_FORMAT dsv, int samples, bool search = false) {
    const std::vector<Stage>& sv = search && !p.search.empty() ? p.search : p.stages;
    const bool memo = memos_now.load(std::memory_order_relaxed) & 8;
    if (memo) {
        st_pipes_asked++;
        if (Pipe* pe = pipe_asked(&sv, fx, il, rtv, nrt, dsv, samples)) return st_pipes_memo++, pipe_again(pe);
    }
    Pipe* const pe = graphics_pipeline_keyed(sv, p.key, fx, il, rtv, nrt, dsv, samples);
    if (memo) pipe_keep(&sv, fx, il, rtv, nrt, dsv, samples, pe);
    return pe;
}

std::unordered_map<const Stage*, std::unique_ptr<Pipe>> compute_pipelines;   // (replay_mu)

// doc: docs/d3d12.md#36-workers
// A compute program's pipeline (a mesh program's task and mesh stages' too) started by the worker that translated it, as its
// translation ends (pipelines_early), for the dispatch or mesh draw that asks for it later (stage_pipeline takes it). At a load
// the dispatch started it, waited 50 ms for it and was left out while the driver compiled it: 45 of them at the save's first
// load with the caches cold, 0.5 to 4.5 s each. One not made when it is asked for is the asker's as if it had started it
std::mutex early_mu;
std::unordered_map<const Stage*, std::unique_ptr<Pipe>> early_pipes;   // (early_mu)

/// A compute stage's pipeline made on a worker (urgent: ahead of the jobs queued) with root signature root, from the stage's
/// DXIL (made: any thread may ask). The Pipe is kept for ever: its job writes it
std::unique_ptr<Pipe> compute_pipe_make(const Stage& st, ID3D12RootSignature* root, uint64_t key, bool urgent) {
    auto made = std::make_unique<Pipe>();
    Pipe* pe = made.get();
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root;
    d.CS = {st.dxil.data(), st.dxil.size()};
    const int nvn_stage = st.nvn_stage;
    pe->program = key;
    pe->bytes = st.dxil.size();
    if (program_endless(key) || shaders_stopped(key, st.dxil.data(), st.dxil.size())) return made;   // (the driver never finished it: no pipeline, which its dispatches are left out for)
    static const int most_kb = env_int("RX_D3D12_COMPUTE_MOST_KB", 0);
    if (compute_too_large(d.CS.BytecodeLength, most_kb)) {   // (left out as well: one of them may take the picture with it for good)
        logf("d3d12: dispatches: program %016llx (NVN stage %d) is left out: its %zu bytes of DXIL are more than this driver's compiler "
             "gets through (RX_D3D12_COMPUTE_MOST_KB=%d); something may be missing from the picture", (unsigned long long)key, nvn_stage,
             (size_t)d.CS.BytecodeLength, most_kb);
        return made;
    }
    pe->job = job_push(pipe_job(pe, [pe, d, key, nvn_stage] {
        const Waiting why("the driver makes the compute pipeline of program", key);
        const int64_t t0 = work_clock();
        bool stored = false;
        const bool there = device_there();
        if (!pipeline_memory(pe->bytes)) {   // (no room left for the driver's compiler: it writes null and closes the app)
            static std::atomic<int> told{0};
            if (told++ < 16)
                logf("d3d12: dispatches: program %016llx (NVN stage %d) pipeline is put off: no %zu MB free for the driver's compiler",
                     (unsigned long long)key, nvn_stage, pipeline_bytes(pe->bytes) >> 20);
            return false;
        }
        const HRESULT hr = make_pipeline(d, pe->pso, &stored);
        const int64_t ns = work_clock() - t0;
        work_add(stored ? kWorkStored : kWorkCompute, ns);
        if (ns >= 250'000'000) {
            static std::atomic<int> told{0};
            if (told++ < 30)
                logf("d3d12: program %016llx's NVN stage %d pipeline (compute) took %.0f ms to make, %zu bytes of DXIL",
                     (unsigned long long)key, nvn_stage, (double)ns / 1e6, (size_t)d.CS.BytecodeLength);
        }
        if (SUCCEEDED(hr)) name_object(pe->pso.get(), "program %016llx, NVN stage %d", (unsigned long long)key, nvn_stage);
        if (SUCCEEDED(hr) && nvn_stage == 1) {   // (longshot: the wrapped fragment's compute pipeline)
            static std::atomic<int> told{0};
            if (told++ < 8)
                logf("d3d12: wrapped fragment %016llx: compute pipeline made (%zu DXIL bytes)",
                     (unsigned long long)key, (size_t)d.CS.BytecodeLength);
        }
        if (FAILED(hr)) {
            pe->pso.reset();
            if (there && !device_there()) pipeline_lost(key, ns, shaders_mark(d.CS.pShaderBytecode, d.CS.BytecodeLength));
            static std::atomic<int> told{0};
            if (told++ < 40) {
                logf("d3d12: dispatches: program %016llx (NVN stage %d): no pipeline (%#lx)", (unsigned long long)key, nvn_stage,
                     (unsigned long)hr);
                tell_needs(key, dxil_features(d.CS.pShaderBytecode, d.CS.BytecodeLength));
                debug_messages();
            }
        }
        return true;
    }), urgent, key, pe->bytes <= kSmallPipe, pe->bytes);
    return made;
}

/// A compute stage's pipeline: a compute program's, or a mesh program's task or mesh stage (key: its program's, for the log),
/// of a made program; made on a worker (urgent: ahead of the jobs queued, a dispatch's). fresh: whether the caller waits for it
/// as the one that started it (compute_pipe_ready's 50 ms): this call started it, or took one pipelines_early started that is
/// not made yet, whose job then goes ahead of the jobs queued when urgent, as the caller's own would have
Pipe* stage_pipeline(const Stage& st, uint64_t key, bool urgent = false, bool* fresh = nullptr) {
    if (fresh) *fresh = false;
    if (const auto it = compute_pipelines.find(&st); it != compute_pipelines.end()) return pipe_again(it->second.get());
    std::unique_ptr<Pipe> made;
    {
        std::lock_guard<std::mutex> g(early_mu);
        if (const auto it = early_pipes.find(&st); it != early_pipes.end()) made = std::move(it->second), early_pipes.erase(it);
    }
    if (!made) {
        if (fresh) *fresh = true;
        made = compute_pipe_make(st, root_compute.get(), key, urgent);
    } else if (!job_done(made->job)) {   // (behind the translations queued: 21 dispatches of a cold load were left out so)
        if (fresh) *fresh = true;
        if (urgent) job_hurry(made->job);
    }
    Pipe* pe = made.get();
    compute_pipelines.emplace(&st, std::move(made));
    return pe;
}

}  // namespace

void pipelines_early(const Program& p) {
    static const bool on = env_int("RX_D3D12_COMPUTE_EARLY", 1) != 0;
    ID3D12RootSignature* root = early_root.load(std::memory_order_acquire);
    if (!on || !root || p.failed || p.prepared) return;
    const auto start = [&](const Stage& st) {
        std::unique_ptr<Pipe> pe = compute_pipe_make(st, root, p.key, false);   // (behind the translations queued)
        std::lock_guard<std::mutex> g(early_mu);
        if (!early_pipes.try_emplace(&st, std::move(pe)).second)
            (void)pe.release();   // (never: a program is translated once, so its stage is new here; and its job writes the Pipe)
    };
    if (p.compute && !p.stages.empty()) start(p.stages[0]);
    if (p.compute && !p.search.empty()) start(p.search[0]);   // (RX_D3D12_GP_TABLE=4: its search's, for the dispatches that must)
    if (p.mesh)
        for (const Stage& st : p.mesh_cs) start(st);   // (the fallback's task and mesh stages: a mesh draw's, as a dispatch's)
    if (p.mesh)
        for (const Stage& st : p.mesh_cs_search) start(st);   // (RX_D3D12_GP_TABLE=4: their search's, for a batch that searches)
    if (!p.compute_fragment.dxil.empty())
        start(p.compute_fragment);   // (longshot, compute rasteriser: the wrapped fragment's compute pipeline)
}

bool pipelines_trial(const std::vector<std::shared_ptr<const Program>>& programs) {
    std::vector<D3D12_COMPUTE_PIPELINE_STATE_DESC> some;
    std::vector<D3D12_GRAPHICS_PIPELINE_STATE_DESC> draws;
    for (const std::shared_ptr<const Program>& p : programs) {
        if (p->stages.empty() || p->failed || program_endless(p->key) || program_hung(p->key)) continue;
        if (p->mesh && p->stages.size() == 2 && !p->stages[0].dxil.empty() && !p->stages[1].dxil.empty()) {
            // (its vertex stage reads the mesh's records, no attribute: a draw's pipeline that needs nothing of the game's state)
            const SharedCode &v = p->stages[0].dxil, &f = p->stages[1].dxil;
            if (shaders_stopped(p->key, v.data(), v.size(), f.data(), f.size())) continue;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
            d.pRootSignature = root_graphics.get();
            d.VS = {v.data(), v.size()}, d.PS = {f.data(), f.size()};
            for (D3D12_RENDER_TARGET_BLEND_DESC& r : d.BlendState.RenderTarget)
                r = {FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
                     D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
            d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            d.DepthStencilState.FrontFace = d.DepthStencilState.BackFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
            d.SampleMask = ~0u;
            d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID, d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE, d.RasterizerState.DepthClipEnable = TRUE;
            d.PrimitiveTopologyType = p->mesh_prim == 4 ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE : p->mesh_prim == 1 ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
            d.NumRenderTargets = 1, d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT, d.SampleDesc.Count = 1;
            draws.push_back(d);
            continue;
        }
        if (!p->compute) continue;
        const Stage& st = p->stages[0];
        if (st.dxil.empty() || shaders_stopped(p->key, st.dxil.data(), st.dxil.size())) continue;
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root_compute.get();
        d.CS = {st.dxil.data(), st.dxil.size()};
        some.push_back(d);
    }
    return pipestore_trial(some, draws);
}

size_t pipelines_slow() { return roots_ready() ? warm_open(root_compute.get(), root_graphics.get()) : 0; }

static bool stage_makes(const Program& p, const Stage& st) {
    static const int most_kb = env_int("RX_D3D12_COMPUTE_MOST_KB", 0);
    return !(st.dxil.empty() || p.failed || program_endless(p.key) || program_hung(p.key) || compute_too_large(st.dxil.size(), most_kb) ||
             shaders_stopped(p.key, st.dxil.data(), st.dxil.size()));
}

MadeAhead stage_ahead(const Program& p, const Stage& st) {
    if (!stage_makes(p, st)) return MadeAhead::kHad;
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_compute.get();
    d.CS = {st.dxil.data(), st.dxil.size()};
    const bool there = device_there();
    const int64_t t0 = work_clock();
    const MadeAhead a = warm_make(pipe_key(d), d);
    const int64_t ns = work_clock() - t0;
    if (a == MadeAhead::kLost && there) pipeline_lost(p.key, ns, shaders_mark(st.dxil.data(), st.dxil.size()));
    if (ns >= 1'000'000'000)
        logf("d3d12: program %016llx's NVN stage %d pipeline (compute) took %.1f s to make ahead, %zu bytes of DXIL",
             (unsigned long long)p.key, st.nvn_stage, (double)ns / 1e9, st.dxil.size());
    return a;
}

JobRef pipeline_ahead(std::shared_ptr<const Program> p, const Stage& st, const std::function<void(MadeAhead)>& made) {
    if (!stage_makes(*p, st)) return nullptr;
    const uint64_t key = p->key;
    return job_push([p = std::move(p), &st, made] { made(stage_ahead(*p, st)); }, false, key, st.dxil.size() <= kSmallPipe, st.dxil.size());
}

namespace {

/// (replay_mu) One program more that play dispatches, for the next Precompile where the disk keeps no pipelines
void dispatch_seen(uint64_t key) {
    static uint64_t last = 0;
    static SeenPrograms seen;
    static const bool on = env_on("RX_D3D12_WARM_COMPUTE") && (seen.open(cache_file(kSeenFile), true), true);
    if (!on || key == std::exchange(last, key)) return;
    seen.saw(key);
}

/// A dispatch's: ahead of the jobs queued (a dispatch is a pass over the scene, the Vulkan back end's first lane)
Pipe* compute_pipeline(const Program& p, bool* fresh) {
    dispatch_seen(p.key);
    return stage_pipeline(p.stages[0], p.key, true, fresh);
}

bool pipe_made(const Pipe& pe) { return job_done(pe.job); }

/// (replay_mu) What the next pipe_wait is for, for the log: a draw's, set where it is found not to be one that may be left out
const char* wait_cause = nullptr;

/// Waited for (made here if no worker has started it): the replay's wait counted in kWorkWaitPipeline. false: not made in
/// RX_D3D12_PIPE_WAIT_S seconds (0: waited for without end; the frames' waits together, PipeWaits), and what asks for it is left out until it is. The console's driver
/// took over 2 s for some, and one run stood still for good while the first scene's were made (issue 29)
bool pipe_wait(Pipe& pe) {
    const char* const what = std::exchange(wait_cause, nullptr);
    if (job_done(pe.job)) return true;
    if (pe.late || job_held(pe.job)) return false;   // (held: not late, and waited for again once there is memory to make it)
    if (pipes_ahead()) translate_ahead();   // (what the frame asks for after it is made beside it, not each in its turn)
    static const int most = env_int("RX_D3D12_PIPE_WAIT_S", 0);
    static PipeWaits frames;   // (replay_mu)
    const int64_t t0 = work_clock();
    const int seconds = frames.next(most, t0);
    if (seconds < 0) {   // (not late: waited for again once there is time for it)
        submit_waits.gone++;
        static int told = 0;
        static int64_t told_at = 0;
        if (told < 8 && t0 - std::exchange(told_at, t0) > 5 * PipeWaits::kSecond)
            told++, logf("d3d12: the picture waited long enough for its pipelines (RX_D3D12_PIPE_WAIT_S): it goes on, and what needs program "
                         "%016llx's, and others not made yet, is left out until they are; %zu are queued, %d being made", (unsigned long long)pe.program,
                         jobs_waiting(), jobs_running());
        return false;
    }
    const Waiting why("the replay waits for the pipeline of program", pe.program);
    const bool made = job_wait_most(pe.job, seconds, pe.bytes <= kSmallPipe);
    frames.waited(work_clock(), made);
    submit_waits.n++, submit_waits.ns += work_clock() - t0;
    const int64_t waited = work_clock() - t0;
    work_add(kWorkWaitPipeline, waited);
    static int long_told = 0;
    if (waited >= 200'000'000 && long_told < 120)
        long_told++, logf("d3d12: the picture stood still %.1f s for the pipeline of program %016llx (%zu bytes of DXIL): %s", (double)waited / 1e9,
                          (unsigned long long)pe.program, pe.bytes, what ? what : "a dispatch, or what the renderer adds itself");
    if (made) return true;
    if (job_held(pe.job)) return false;
    pe.late = true;
    logf("d3d12: the pipeline of program %016llx is not made after %.0f s (RX_D3D12_PIPE_WAIT_S; %zu bytes of DXIL): what draws with "
         "it is left out until it is", (unsigned long long)pe.program, (double)(work_clock() - t0) / 1e9, pe.bytes);
    return false;
}

// doc: docs/d3d12.md#36-workers
/// Whether a compute pipeline a dispatch or a mesh draw's task or mesh stage runs with is made, as the Vulkan back end's
/// dispatch and fallback_pipelines_ready have it: the one that started it (fresh) waits up to 50 ms for it, which covers a
/// quick one (the driver's cache), without making it here; it and later ones are left out while it is made. wait: waited for
/// instead, made here if no worker has started it
bool compute_pipe_ready(Pipe& pe, bool fresh, bool wait) {
    if (pipe_made(pe)) return true;
    if (wait) return pipe_wait(pe);
    if (!fresh) return false;
    const int64_t t0 = work_clock();
    const bool made = job_wait_for(pe.job, 50);
    work_add(kWorkWaitPipeline, work_clock() - t0);
    return made;
}


// ---------------------------------------------------------------- vertices and indices

/// Whether a draw's indices are made here, its primitive drawn as another (topology_of)
bool prim_converted(int prim, int drawn_as) { return drawn_as != prim && prim != NVN_DRAW_PRIMITIVE_QUAD_STRIP; }
/// The index type a draw's pipeline is told (fixed_state, its strips' cut): 2 for 32-bit ones and the made ones, 1 for the game's 8-
/// and 16-bit ones, -1 for none
int strip_index(const DrawArgs& a, int drawn_as) {
    const bool converted = prim_converted(a.prim, drawn_as);
    return converted || (a.indexed && a.itype == 2) ? 2 : a.indexed ? 1 : -1;
}

/// The colour output type a fragment stage writes to a target of format f (Shader::AttributeType)
uint8_t color_type(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16G16_UINT: case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R10G10B10A2_UINT:
        return (uint8_t)Shader::AttributeType::UnsignedInt;
    case DXGI_FORMAT_R8_SINT: case DXGI_FORMAT_R8G8_SINT: case DXGI_FORMAT_R8G8B8A8_SINT: case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R16G16_SINT: case DXGI_FORMAT_R16G16B16A16_SINT: case DXGI_FORMAT_R32_SINT: case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return (uint8_t)Shader::AttributeType::SignedInt;
    default:
        return (uint8_t)Shader::AttributeType::Float;
    }
}

/// The draw's indices as the game's buffer has them (u8 and u16 widened), and the largest and least ones (a restart index not
/// counted; 0 and 0 when there is no other)
bool read_indices(const State& s, const DrawArgs& a, std::vector<uint32_t>& out, uint32_t* largest, uint32_t* least) {
    const uint32_t unit = a.itype == 0 ? 1 : a.itype == 1 ? 2 : 4;
    if (!a.ibuf || (uint64_t)a.count * unit > std::min(kMaxCopy, upload.size / 2)) return false;
    thread_local std::vector<uint8_t> raw;   // (kept: grown, never shrunk, so a draw allocates nothing)
    const size_t bytes = (size_t)a.count * unit;
    if (raw.size() < bytes) raw.resize(bytes);
    ub_read(a.ibuf, raw.data(), bytes);
    out.resize((size_t)a.count);
    const uint32_t restart = s.restart ? s.restart_index : ~0u;
    uint32_t top = 0, bottom = ~0u;
    for (size_t i = 0; i < out.size(); i++) {
        uint32_t v;
        if (unit == 1) v = raw[i];
        else if (unit == 2) v = (uint32_t)raw[2 * i] | (uint32_t)raw[2 * i + 1] << 8;
        else std::memcpy(&v, raw.data() + 4 * i, 4);
        out[i] = v;
        if (v != restart) top = std::max(top, v), bottom = std::min(bottom, v);
    }
    *largest = top;
    *least = bottom == ~0u ? 0 : bottom;
    return true;
}

/// The largest and least of n indices of type T at b, a restart value not counted: read_indices' answer for the same indices (0
/// and 0 when there is no other; and as there, a 32-bit 0xFFFFFFFF is no least). One pass with no branch, which the compiler
/// turns into vector instructions
template <class T>
void index_bounds(const uint8_t* b, size_t n, uint32_t restart, uint32_t* largest, uint32_t* least) {
    constexpr T kAll = (T)~T(0);
    const bool skips = restart <= (uint32_t)kAll;   // (a 16-bit index is never a restart value past 0xFFFF)
    const T r = (T)restart;
    T hi = 0, lo = kAll, seen = 0;
    for (size_t i = 0; i < n; i++) {
        T x;
        std::memcpy(&x, b + i * sizeof(T), sizeof x);
        const bool cut = skips && x == r;
        hi = std::max<T>(hi, cut ? T(0) : x);
        lo = std::min<T>(lo, cut ? kAll : x);
        seen |= cut ? T(0) : T(1);
    }
    *largest = hi;
    *least = sizeof(T) == 4 ? (lo == kAll ? 0u : (uint32_t)lo) : (seen ? (uint32_t)lo : 0u);
}

// doc: docs/d3d12.md#41-what-a-draw-copies
/// A draw's 16- or 32-bit indices as the game's buffer has them, read as read_indices reads them (the stream's uniform updates
/// over them) into the thread's buffer, and their largest and least (index_bounds). read_indices widens each into a vector of
/// 32-bit ones and upload_indices narrows them again: in the market read_indices was a tenth of the replay's time on the CPU. false:
/// read_indices' way (8-bit indices, none, more than kMaxCopy). RX_D3D12_NO_INDEX_SCAN=1: read_indices' way for every draw
bool scan_indices(const State& s, const DrawArgs& a, const uint8_t** p, uint32_t* largest, uint32_t* least) {
    static const bool off = [] {
        const bool v = env_on("RX_D3D12_NO_INDEX_SCAN");
        if (v) logf("d3d12: RX_D3D12_NO_INDEX_SCAN: each draw's indices are widened to 32 bits and narrowed again, as before");
        return v;
    }();
    const uint32_t unit = a.itype == 1 ? 2 : a.itype == 2 ? 4 : 0;
    if (off || !unit || !a.ibuf || a.count <= 0 || (uint64_t)a.count * unit > std::min(kMaxCopy, upload.size / 2)) return false;
    thread_local std::vector<uint8_t> raw;   // (kept: grown, never shrunk, so a draw allocates nothing)
    const size_t bytes = (size_t)a.count * unit;
    if (raw.size() < bytes) raw.resize(bytes);
    ub_read(a.ibuf, raw.data(), bytes);
    const uint32_t restart = s.restart ? s.restart_index : ~0u;
    if (unit == 2) index_bounds<uint16_t>(raw.data(), (size_t)a.count, restart, largest, least);
    else index_bounds<uint32_t>(raw.data(), (size_t)a.count, restart, largest, least);
    *p = raw.data();
    return true;
}

/// n indices of type T from in to out, the restart value D3D12's 0xFFFF or 0xFFFFFFFF (upload_indices' rule)
template <class T>
void recut(const uint8_t* in, uint8_t* out, uint64_t n, uint32_t restart) {
    const T r = (T)restart;
    for (uint64_t i = 0; i < n; i++) {
        T x;
        std::memcpy(&x, in + i * sizeof(T), sizeof x);
        x = x == r ? (T)~T(0) : x;
        std::memcpy(out + i * sizeof(T), &x, sizeof x);
    }
}

/// scan_indices' indices in the upload ring as upload_indices writes read_indices' ones: 16-bit for the game's 16-bit indices,
/// 32-bit for its 32-bit ones, and its restart value D3D12's 0xFFFF or 0xFFFFFFFF there
bool upload_scanned(const uint8_t* p, uint32_t unit, uint64_t n, uint32_t restart, D3D12_INDEX_BUFFER_VIEW* ibv) {
    const uint64_t bytes = n * unit;
    uint8_t* q = upload_take(bytes, 256, &ibv->BufferLocation);
    if (!q) return false;
    if (unit == 4 ? restart == ~0u : restart >= 0xFFFFu) {   // (no index is changed: no 16-bit one can be a restart past 0xFFFF)
        std::memcpy(q, p, bytes);
    } else {   // (made in cached memory, then copied: the ring is write-combined)
        thread_local std::vector<uint8_t> v;
        if (v.size() < bytes) v.resize(bytes);
        if (unit == 4) recut<uint32_t>(p, v.data(), n, restart);
        else recut<uint16_t>(p, v.data(), n, restart);
        std::memcpy(q, v.data(), bytes);
    }
    ibv->SizeInBytes = (UINT)bytes;
    ibv->Format = unit == 4 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    return true;
}

/// The triangles (or lines) a primitive D3D12 has none of is drawn as, as indices into the draw's vertices: quads and polygons
/// and fans as triangle lists, line loops as strips closed
void convert(int prim, const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    out.clear();
    const size_t n = in.size();
    switch (prim) {
    case NVN_DRAW_PRIMITIVE_QUADS:   // (as gpu/vk/vk_draw.cpp: 0 1 2, 0 2 3)
        for (size_t q = 0; q + 3 < n; q += 4) {
            const uint32_t v[6] = {in[q], in[q + 1], in[q + 2], in[q], in[q + 2], in[q + 3]};
            out.insert(out.end(), v, v + 6);
        }
        break;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON:
        for (size_t i = 1; i + 1 < n; i++) {
            const uint32_t v[3] = {in[0], in[i], in[i + 1]};
            out.insert(out.end(), v, v + 3);
        }
        break;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP:
        out = in;
        if (n > 1) out.push_back(in[0]);
        break;
    default:
        out = in;
        break;
    }
}

/// The draw's index buffer in the upload ring (restart: the game's value that cuts a strip, D3D12's 0xFFFF / 0xFFFFFFFF there)
bool upload_indices(const std::vector<uint32_t>& in, bool wide, uint32_t restart, D3D12_INDEX_BUFFER_VIEW* ibv) {
    const uint64_t n = in.size();
    const uint32_t unit = wide ? 4 : 2;
    uint8_t* q = upload_take(n * unit, 256, &ibv->BufferLocation);
    if (!q) return false;
    // (made in cached memory, then copied: the ring is write-combined. Kept: grown, never shrunk, so a draw allocates nothing)
    if (wide && restart == ~0u) {
        std::memcpy(q, in.data(), n * 4);
    } else if (wide) {
        thread_local std::vector<uint32_t> v;
        if (v.size() < n) v.resize(n);
        for (uint64_t i = 0; i < n; i++) v[i] = in[i] == restart ? 0xFFFFFFFFu : in[i];
        std::memcpy(q, v.data(), n * 4);
    } else {
        thread_local std::vector<uint16_t> v;
        if (v.size() < n) v.resize(n);
        for (uint64_t i = 0; i < n; i++) v[i] = in[i] == restart ? (uint16_t)0xFFFF : (uint16_t)in[i];
        std::memcpy(q, v.data(), n * 2);
    }
    ibv->SizeInBytes = (UINT)(n * unit);
    ibv->Format = wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    return true;
}

/// What a draw reads of a vertex stream: `bytes` from `from` in the stream's buffer. A stream per vertex from the first vertex
/// the draw reads to its last (the draw's base moves back by first_vertex: draw_one), one per instance from its start to its
/// last instance's element; within the bound size (0: unbounded) and kMaxCopy. reach: past an element's start, what its
/// attributes read. bytes 0: nothing of it
struct StreamCopy {
    uint64_t from, bytes;
};
StreamCopy stream_copy(uint32_t stride, uint32_t divisor, uint32_t reach, int64_t first_vertex, int64_t last_vertex,
                       int64_t base_instance, int64_t instances, uint64_t bound) {
    uint64_t from = 0, elems;
    if (divisor) {
        elems = (uint64_t)std::max<int64_t>(base_instance, 0) + (uint64_t)(std::max<int64_t>(instances, 1) - 1) / divisor + 1;
    } else {
        const int64_t last = std::max<int64_t>(last_vertex, 0), first = std::clamp<int64_t>(first_vertex, 0, last);
        from = (uint64_t)first * stride;
        elems = (uint64_t)(last - first) + 1;
    }
    uint64_t bytes = (elems - 1) * stride + std::max<uint64_t>(reach, stride);
    if (bound) bytes = from < bound ? std::min(bytes, bound - from) : 0;
    return {from, std::min({bytes, kMaxCopy, upload.size / 2})};
}

/// The vertex streams the input layout reads, copied into the upload ring (stream_copy). Copied from their start, the streams
/// per vertex cost 7.5 times what the draws read at the save: the game draws from large buffers by their base vertex
bool upload_vertices(const State& s, uint32_t streams, const DrawArgs& a, int64_t first_vertex, int64_t last_vertex,
                     D3D12_VERTEX_BUFFER_VIEW vbv[16]) {
    for (int j = 0; j < 16; j++) {
        vbv[j] = {};
        if (!(streams >> j & 1)) continue;
        const NVNbufferRange& b = s.vbuf[j];
        const nvn_vs_st& vs = s.vstream[j];
        uint32_t reach = 16;   // (past an element's start, what its attributes read)
        for (int i = 0; i < s.nvattr && i < 16; i++) {
            nvn_va_st at;
            std::memcpy(&at, &s.vattr[i], sizeof at);
            if ((int)at.stream == j) reach = std::max<uint32_t>(reach, at.offset + 16);
        }
        const StreamCopy c = stream_copy(vs.stride, vs.divisor, reach, first_vertex, last_vertex, a.base_instance, a.instances, b.size);
        const uint64_t bytes = c.bytes;
        if (!b.address || !bytes) continue;
        uint8_t* q = upload_take(bytes, 256, &vbv[j].BufferLocation);
        if (!q) return false;
        ub_read(b.address + c.from, q, bytes);
        vbv[j].SizeInBytes = (UINT)bytes;
        vbv[j].StrideInBytes = vs.stride;
        if (dlog) {
            float f[6]{};
            ub_read(b.address + c.from, f, std::min<uint64_t>(sizeof f, bytes));
            char t[220];
            snprintf(t, sizeof t, " vb%d %#llx+%#llx stride %u: %llu bytes from +%#llx (%g %g %g %g %g %g);", j,
                     (unsigned long long)b.address, (unsigned long long)b.size, vs.stride, (unsigned long long)bytes,
                     (unsigned long long)c.from, f[0], f[1], f[2], f[3], f[4], f[5]);
            *dlog += t;
        }
    }
    return true;
}

/// The pools a draw's geometry is read from in place, each once
struct GeometryPools {
    ID3D12Resource* r[17];
    int n = 0;
    void add(ID3D12Resource* x) {
        for (int i = 0; i < n; i++)
            if (r[i] == x) return;
        r[n++] = x;
    }
    /// (after the draw's take) whether the open list still has each in kGeometryRead: false when the draw's own views took one
    /// another way (a storage buffer of the same pool, as a UAV)
    bool still_read() const {
        for (int i = 0; i < n; i++) {
            const auto it = buffer_uses.find(r[i]);
            if (it == buffer_uses.end() || it->second.list != flushes || it->second.state != kGeometryRead) return false;
        }
        return true;
    }
};
int64_t st_geo_in_place = 0, st_geo_copied = 0, st_geo_given_up = 0;   // (rings_line's window)

// doc: docs/d3d12.md#41-what-a-draw-copies
/// A draw's index buffer and vertex streams read where they are, in the pools opened in place (as the Vulkan back end binds
/// them), when those hold all of them as the copies would have them: the game's 16- or 32-bit indices, aligned, with no index
/// the copy would change (restart: as upload_scanned), and each stream with its bound size, none under a live copy. The views,
/// and the pools to put in kGeometryRead (the GPU reads them across PCIe, as it reads the upload ring). false: copied.
/// RX_D3D12_COPY_GEOMETRY=1: every draw's copied, as before
bool geometry_in_place(const State& s, const DrawArgs& a, uint32_t streams, uint32_t restart, D3D12_INDEX_BUFFER_VIEW* ibv,
                       D3D12_VERTEX_BUFFER_VIEW vbv[16], GeometryPools* pools) {
    static const bool off = [] {
        const bool v = env_on("RX_D3D12_COPY_GEOMETRY");
        if (v) logf("d3d12: RX_D3D12_COPY_GEOMETRY: every draw's indices and vertices are copied into the upload ring, as before");
        return v;
    }();
    if (off) return false;
    pools->n = 0;
    const auto where = [&](uint64_t addr, uint64_t bytes, D3D12_GPU_VIRTUAL_ADDRESS* va) {
        uint64_t at = 0, avail = 0;
        ID3D12Resource* r = inplace_buffer(addr, &at, &avail, bytes);
        if (!r || avail < bytes) return false;
        if (live_over(addr, addr + bytes)) return st_geo_live++, false;   // (copied from guest memory: rings_line counts them)
        ID3D12Resource* const pool = r;
        if (mirrors_wanted()) r = mirror_read(r, addr - at, addr + avail, addr, addr + bytes, &mst.geo);   // (the VRAM mirrors)
        sysmem_reads += r == pool;   // (in the pool, in system memory: RX_D3D12_GPU_TIMES' draws)
        read_census(kReadGeometry, r != pool ? kInMirror : marked_where(addr, addr + bytes), bytes);
        *va = r->GetGPUVirtualAddress() + at;
        pools->add(r);
        return true;
    };
    if (a.indexed) {
        const uint32_t unit = a.itype == 1 ? 2 : a.itype == 2 ? 4 : 0;
        if (!unit || !a.ibuf || a.count <= 0 || (a.ibuf & (unit - 1))) return false;
        if (unit == 4 ? restart != ~0u : restart < 0xFFFFu) return false;   // (the copy would change some: upload_scanned)
        uint64_t bytes = (uint64_t)a.count * unit;
        if (a.indirect) {   // (how many indices only the GPU knows: to the end of the pool, as the Vulkan back end binds it, and no mirror.
            // Of a pool opened in parts kIndexRoom is asked for, not all of it: an index past what is open reads as 0)
            uint64_t at = 0, avail = 0;
            ID3D12Resource* r = inplace_buffer(a.ibuf, &at, &avail, indirect::kIndexRoom);
            if (!r || avail < unit) return false;
            bytes = std::min<uint64_t>(avail, UINT32_MAX) / unit * unit;
            ibv->BufferLocation = r->GetGPUVirtualAddress() + at, pools->add(r), sysmem_reads++;
        } else if (bytes > UINT32_MAX || !where(a.ibuf, bytes, &ibv->BufferLocation)) {
            return false;
        }
        ibv->SizeInBytes = (UINT)bytes;
        ibv->Format = unit == 4 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    }
    for (int j = 0; j < 16; j++) {
        vbv[j] = {};
        if (!(streams >> j & 1)) continue;
        const NVNbufferRange& b = s.vbuf[j];
        if (!b.address) continue;   // (none bound: no view, as the copies leave it)
        if (!b.size || b.size > UINT32_MAX || !where(b.address, b.size, &vbv[j].BufferLocation)) return false;
        vbv[j].SizeInBytes = (UINT)b.size;
        vbv[j].StrideInBytes = s.vstream[j].stride;
    }
    return true;
}

// ---------------------------------------------------------------- targets

/// A draw's targets: the colour targets' formats and views (a gap: the null view), what the fragment stage writes to each, the
/// area they all cover, their samples, and the depth target
struct DrawTargets {
    DXGI_FORMAT rtv[8]{};
    uint8_t types[8]{};
    D3D12_CPU_DESCRIPTOR_HANDLE rtvh[8]{};
    UINT nrt = 0;
    uint32_t width = 0, height = 0;
    int samples = 1;
    Target* ct[8]{};
    Target* ds = nullptr;
    uint32_t ct_level[8]{}, ds_level = 0;   // (the level each view draws into)
    uint32_t ct_layer[8]{}, ct_layers[8]{}; // (its array slices)
    DXGI_FORMAT dsv = DXGI_FORMAT_UNKNOWN;
};

// (replay_mu) What bind_targets set on the open list: a draw into the same views as the one before it, with the same viewports,
// scissors, blend factor and stencil reference, sets none of them again. Set for each draw, they took 5.6 % of the replay
// threads' time on the CPU in the driver and the runtime standing still in Castle Town's market, though most draws follow one
// into the same targets with the same state (tests/test_d3d12_bind_targets.py)
struct BoundTargets {
    uint64_t list = ~0ull;   // (flushes when set: the list sent, the next one holds none of it)
    uint64_t views = 0;      // (rtv_heap's and dsv_heap's changes then: a slot given back and taken again holds another view)
    UINT nrt = 0;
    bool has_ds = false;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[8]{}, dsv{};
    D3D12_VIEWPORT vp[16]{};
    D3D12_RECT sc[16]{};
    float blend[4]{};
    UINT stencil = 0;
    int64_t passes = 0;   // (draws into other targets than the draw before's: the FPS counter's Dev line Passes)
} bound_targets;

/// false: no target
bool draw_targets(const Attachment color[8], const Attachment& depth, DrawTargets* out) {
    DrawTargets& g = *out;
    const auto take = [&](const Target* t, uint32_t level) {   // (a view of a later level: that level's size)
        const uint32_t w = std::max(1u, t->d.width >> level), h = std::max(1u, t->d.height >> level);
        g.width = g.width ? std::min(g.width, w) : w;
        g.height = g.height ? std::min(g.height, h) : h;
        g.samples = std::max(t->d.samples, 1);
    };
    for (UINT i = 0; i < 8; i++) {
        Target* t = color[i].t && !color[i].t->depth ? color[i].t : nullptr;
        for (UINT j = 0; t && j < i; j++)   // (a view at two slots: the later one left unattached, as the Vulkan back end's)
            if (g.ct[j] && g.rtvh[j].ptr == color[i].view.ptr) t = nullptr;
        g.ct[i] = t;
        g.rtv[i] = t ? color[i].format : DXGI_FORMAT_UNKNOWN;
        g.rtvh[i] = t ? color[i].view : null_rtv;
        if (!t) continue;
        g.nrt = i + 1;
        g.types[i] = color_type(color[i].format);
        g.ct_level[i] = color[i].level;
        g.ct_layer[i] = color[i].first_layer;
        g.ct_layers[i] = color[i].layers;
        take(t, color[i].level);
    }
    for (UINT i = 0; i < g.nrt; i++)   // (a gap: the null view, and the pipeline told its format)
        if (!g.ct[i]) g.rtv[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
    g.ds = depth.t && depth.t->depth ? depth.t : nullptr;
    g.ds_level = depth.level;
    if (g.ds) take(g.ds, depth.level);
    g.dsv = g.ds ? depth.format : DXGI_FORMAT_UNKNOWN;
    return g.width && g.height;
}

// doc: docs/d3d12.md#820-a-draw-with-no-target
/// (after draw_targets found none) Whether the game bound none: a fragment shader that only writes storage, run over the viewport's area
bool bare_targets(const State& s, DrawTargets* g) {
    static const bool on = env_int("RX_D3D12_BARE_DRAWS", 1) != 0;
    if (!on || !s.no_targets) return false;
    bare_area(s.viewport[0], &g->width, &g->height);
    static int logged;
    if (logged++ < 4) logf("d3d12: a draw with no target, for what its shader stores: run over %ux%u (RX_D3D12_BARE_DRAWS)", g->width, g->height);
    return true;
}

/// (before a draw's tables are taken, as draw_depth) Its colour targets, the level each slot draws into and the slots it writes
/// (blend: its pipeline's), for texture_srv (draw_colour): a target it samples at a level it draws into is not sampled in
/// RENDER_TARGET
void colour_note(const DrawTargets& g, const D3D12_BLEND_DESC& blend) {
    DrawColour& c = draw_colour;
    c.n = g.nrt, c.written = c.unbound = c.feedback = 0, c.copied = false;
    for (UINT i = 0; i < g.nrt && i < 8; i++) {
        c.t[i] = g.ct[i], c.level[i] = g.ct_level[i];
        if (g.ct[i] && blend.RenderTarget[blend.IndependentBlendEnable ? i : 0].RenderTargetWriteMask) c.written |= (uint8_t)(1u << i);
    }
}

/// (after its tables are taken, or given up) What texture_srv found of the draw's colour targets: the slots it samples at the
/// level drawn and does not write (returned: left unbound, bound_as), and a draw that samples one at the level it writes (a
/// feedback loop: what it reads there is undefined) counted in the replay's line and its program named, once a program, as the
/// Vulkan back end names those (gpu/vk/vk_draw.cpp draw_hazards)
uint8_t colour_taken(uint64_t program, const DrawTargets& g) {
    DrawColour& c = draw_colour;
    const uint8_t unbound = c.unbound, feedback = c.feedback;
    st_colour_copied += c.copied;
    c.n = 0, c.unbound = c.feedback = 0, c.copied = false;
    if (!feedback) return unbound;
    st_colour_feedback++;
    static std::unordered_set<uint64_t> named;
    if (named.insert(program).second)
        for (UINT i = 0; i < g.nrt && i < 8; i++)
            if (feedback >> i & 1) {
                logf("d3d12: a draw (program %016llx) samples the colour target it writes (c%u, %ux%u, level %u): read undefined where "
                     "it writes; counted in the replay's line", (unsigned long long)program, i, g.ct[i]->d.width, g.ct[i]->d.height,
                     g.ct_level[i]);
                break;
            }
    return unbound;
}

/// The targets bind_targets binds for a draw: g, or (unbound: colour_taken's slots) a copy in `own` with the null view at those
/// slots, whose targets then keep the shader-resource state texture_srv left them in
const DrawTargets& bound_as(const DrawTargets& g, uint8_t unbound, DrawTargets* own) {
    if (!unbound) return g;
    *own = g;
    for (UINT i = 0; i < g.nrt && i < 8; i++)
        if (unbound >> i & 1) own->ct[i] = nullptr, own->rtvh[i] = null_rtv;
    return *own;
}

/// Whether a stage writes memory: global memory, or a storage buffer, buffer image or image (gpu/vk/vk_draw.cpp writes_memory)
bool stage_writes_memory(const Stage& st) {
    const auto& info = st.info;
    const auto written = [](const auto& ds) { return std::any_of(ds.begin(), ds.end(), [](const auto& d) { return d.is_written; }); };
    return info.stores_global_memory || written(info.storage_buffers_descriptors) || written(info.image_buffer_descriptors) ||
           written(info.image_descriptors);
}

/// Whether the targets of a draw kept a picture from an earlier frame: a draw left out of them shows for one frame (the Vulkan
/// back end's targets_persistent)
/// part: the draw is a part of the picture (draws_a_part): a target made again for every picture counts too (d3d_target_habit.h)
bool targets_persistent(const DrawTargets& g, bool part) {
    int64_t now = 0;
    frame_info(&now, nullptr, nullptr, nullptr);
    const auto earlier = [now, part](const Target* t) { return t && ((t->first_present >= 0 && t->first_present < now) || (part && t->habit)); };
    for (UINT i = 0; i < g.nrt; i++)
        if (earlier(g.ct[i])) return true;
    return earlier(g.ds);
}

// doc: docs/d3d12.md#36-workers
/// Whether a draw may be left out while its program's back half or its pipeline is made, as the Vulkan back end's
/// (RX_VK_PIPE_SKIP=1, gpu/vk/vk_draw.cpp draw): no stage of it writes memory (a mesh program's task and mesh stages among
/// them), and its targets hold an earlier frame's picture, or are drawn in every frame (part: targets_persistent). Every other one waits.
/// RX_D3D12_PIPE_SKIP=0: every one waits
bool may_leave_out(const DrawTargets& g, const Program& p, bool part) {
    static const bool wait_all = env_int("RX_D3D12_PIPE_SKIP", 1) == 0;
    if (wait_all) return false;
    for (const std::vector<Stage>* stages : {&p.stages, &p.mesh_cs})
        for (const Stage& st : *stages)
            if (stage_writes_memory(st)) return wait_cause = "a draw that writes memory", false;
    if (targets_persistent(g, part)) return true;
    return wait_cause = part ? "a draw into a target with nothing in it yet" : "a draw over a whole target with nothing in it yet", false;
}

// doc: docs/d3d12.md#36-workers
/// Whether a mesh draw's pipelines are made (pipe: the draw's own; cpipe: its task and mesh stages', fresh: those this draw
/// started). The task and mesh stages' as a dispatch's (compute_pipe_ready, as the Vulkan back end's fallback_pipelines_ready:
/// the draw is left out while they are made), the draw's own as a draw's (may_leave_out, else waited for). RX_D3D12_PIPE_SKIP=0:
/// every one waited for
bool mesh_pipes_ready(const DrawTargets& g, const Program& p, Pipe& pipe, Pipe* const cpipe[2], const bool fresh[2]) {
    static const bool wait_all = env_int("RX_D3D12_PIPE_SKIP", 1) == 0;
    bool made = true;
    for (size_t k = 0; k < p.mesh_cs.size() && k < 2; k++)
        if (!compute_pipe_ready(*cpipe[k], fresh[k], wait_all)) made = false;
    if (made && (pipe_made(pipe) || (!may_leave_out(g, p, true) && pipe_wait(pipe)))) return true;
    for (size_t k = 0; k < p.mesh_cs.size() && k < 2; k++) job_asked(cpipe[k]->job);   // (it takes all of them)
    job_asked(pipe.job);
    return false;
}

/// A mesh draw's part in its culled list, for the hold below (the Vulkan back end's fallback_role_of): Colour when it writes a
/// colour target, DepthOnly when it writes depth alone. None: not indirect (list 0), a stage that writes memory, or
/// RX_D3D12_FALLBACK_DEPTH_HOLD=0
enum class MeshRole { None, DepthOnly, Colour };
MeshRole mesh_role(const Program& p, const Fixed& fx, const DrawTargets& g, uint64_t list) {
    static const bool on = env_int("RX_D3D12_FALLBACK_DEPTH_HOLD", 1) != 0;
    if (!on || !list) return MeshRole::None;
    for (const Stage& st : p.stages)
        if (stage_writes_memory(st)) return MeshRole::None;
    for (UINT i = 0; i < g.nrt && i < 8; i++)
        if (g.ct[i] && fx.blend.RenderTarget[fx.blend.IndependentBlendEnable ? i : 0].RenderTargetWriteMask) return MeshRole::Colour;
    return g.ds && fx.depth.DepthEnable && fx.depth.DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL ? MeshRole::DepthOnly
                                                                                                 : MeshRole::None;
}

MeshLists mesh_lists;   // (replay_mu)

/// (mesh_one) Whatever way a mesh draw is left out from here on, its list knows (d3d_mesh_lists.h), and the log names it: once a
/// program and reason, and once when it is drawn after all. A stage left out for good drew its depth alone, white in the forest
struct MeshLeft {
    uint64_t key, list;
    MeshRole role;
    int64_t pending = st_pending.load(std::memory_order_relaxed);
    bool drawn = false;
    ~MeshLeft() {
        static std::unordered_map<uint64_t, const char*> told;   // (replay_mu)
        int64_t now = 0;
        frame_info(&now, nullptr, nullptr, nullptr);
        const bool for_good = st_pending.load(std::memory_order_relaxed) == pending;
        if (role == MeshRole::Colour) drawn ? mesh_lists.drew(list, now) : mesh_lists.left(list, for_good, now);
        const char* const what = role == MeshRole::Colour ? "colour" : role == MeshRole::DepthOnly ? "depth alone" : "other";
        const auto it = told.find(key);
        if (drawn) {
            if (it == told.end() || !it->second) return;
            it->second = nullptr;
            logf("d3d12: mesh draws: program %016llx (%s) is drawn from present %lld on", (unsigned long long)key, what, (long long)now);
        } else if (it == told.end() ? told.size() < 100 : it->second && it->second != left_why) {
            told[key] = left_why;
            logf("d3d12: mesh draws: program %016llx (%s) is left out at present %lld: %s", (unsigned long long)key, what, (long long)now,
                 left_why ? left_why : "?");
        }
    }
};

/// What bind_targets reads of a draw's state (State's fields of those names): a mesh batch's member keeps its own, its draw
/// recorded later (mesh_batch_emit)
struct BindState {
    float viewport[16][4]{};
    float depth_near = 0.0f, depth_far = 1.0f;
    int32_t scissor[4]{};
    uint32_t stencil_ref[2]{};
    float blend_color[4]{};
};
/// A draw's targets bound later (bind_targets' keep): its depth view, and what it read of the state
struct BindKept {
    D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
    BindState s;
};

/// (bind_targets' second half) The targets bound, depth through view dsv, and what D3D12 takes from the command list rather than
/// the pipeline: the viewports and scissors (vp: the viewports, whose first one's size the runtime data takes), the blend factor,
/// the stencil reference. Each is set on the list when it differs from what the list holds (bound_targets). s: the State, or a
/// BindState kept
template <class S>
void targets_set(ID3D12GraphicsCommandList* l, const S& s, const DrawTargets& g, D3D12_CPU_DESCRIPTOR_HANDLE dsv, D3D12_VIEWPORT vp[16]) {
    BoundTargets& b = bound_targets;
    const bool fresh = b.list != flushes;                            // (a list opened since: none of it set on it)
    const uint64_t views = rtv_heap.changes + dsv_heap.changes;      // (after depth_view_read_only, which may make one)
    const bool has_ds = g.ds != nullptr;
    const bool other = b.nrt != g.nrt || b.has_ds != has_ds || (has_ds && b.dsv.ptr != dsv.ptr) ||
                       std::memcmp(b.rtv, g.rtvh, sizeof(D3D12_CPU_DESCRIPTOR_HANDLE) * g.nrt);
    if (other) b.passes++;
    if (fresh || b.views != views || other) {
        l->OMSetRenderTargets(g.nrt, g.nrt ? g.rtvh : nullptr, FALSE, has_ds ? &dsv : nullptr);
        b.nrt = g.nrt, b.has_ds = has_ds, b.dsv = has_ds ? dsv : D3D12_CPU_DESCRIPTOR_HANDLE{0};
        std::copy(g.rtvh, g.rtvh + g.nrt, b.rtv);
    }
    b.list = flushes, b.views = views;
    D3D12_RECT sc[16];
    const Target* scale_rt = (g.nrt && g.ct[0]) ? g.ct[0] : g.ds;
    const float sx = scale_rt ? scale_rt->scale_x : 1.0f;
    const float sy = scale_rt ? scale_rt->scale_y : 1.0f;
    const uint32_t width = g.width, height = g.height;
    const uint32_t pwidth = (scale_rt && scale_rt->phys_w) ? scale_rt->phys_w : width;
    const uint32_t pheight = (scale_rt && scale_rt->phys_h) ? scale_rt->phys_h : height;
    const float zn = std::clamp(s.depth_near, 0.0f, 1.0f), zf = std::clamp(s.depth_far, 0.0f, 1.0f);
    const D3D12_RECT r = scissor_rect<D3D12_RECT>(s.scissor, sx, sy, pwidth, pheight);
    for (int i = 0; i < 16; i++) {
        float x = s.viewport[i][0], y = s.viewport[i][1], w = s.viewport[i][2], h = s.viewport[i][3];
        if (w == 0.0f && h == 0.0f) x = 0, y = 0, w = (float)width, h = (float)height;
        // (NVN's NDC has +y up as D3D's: the viewport as the game gives it is the Vulkan back end's flipped one)
        if (h < 0) {
            static int told;
            if (told++ < 4) logf("d3d12: draws: a viewport of negative height (%g): drawn upside down", h);
            y += h, h = -h;
        }
        if (w < 0) x += w, w = -w;
        vp[i] = {x * sx, y * sy, std::max(w * sx, 1.0f), std::max(h * sy, 1.0f), zn, zf};
        sc[i] = r;
    }
    if (fresh || std::memcmp(b.vp, vp, sizeof b.vp)) {
        l->RSSetViewports(16, vp);
        std::memcpy(b.vp, vp, sizeof b.vp);
    }
    if (fresh || std::memcmp(b.sc, sc, sizeof b.sc)) {
        l->RSSetScissorRects(16, sc);
        std::memcpy(b.sc, sc, sizeof b.sc);
    }
    if (fresh || std::memcmp(b.blend, s.blend_color, sizeof b.blend)) {
        l->OMSetBlendFactor(s.blend_color);
        std::memcpy(b.blend, s.blend_color, sizeof b.blend);
    }
    const UINT stencil = s.stencil_ref[0] & 0xFF;
    if (fresh || b.stencil != stencil) {
        l->OMSetStencilRef(stencil);
        b.stencil = stencil;
    }
}

// doc: docs/d3d12.md#82-a-depth-target-a-draw-samples
/// The targets in their states and bound (targets_set). depth_read: the draw samples its depth target (texture_srv left it in
/// kDepthSampled): bound through its read-only view. keep: the targets put in their states and marked drawn now, bound later
/// from what is kept there (a mesh batch's member, mesh_batch_emit); nothing is set on a list, and l may be null
void bind_targets(ID3D12GraphicsCommandList* l, const State& s, const DrawTargets& g, const Attachment& depth, D3D12_VIEWPORT vp[16],
                  bool depth_read = false, BindKept* keep = nullptr) {
    // (only the levels drawn into: a chain of mips samples the level before the one it draws)
    for (UINT i = 0; i < g.nrt; i++)
        if (g.ct[i])
            target_level_state(g.ct[i], g.ct_level[i], 1, D3D12_RESOURCE_STATE_RENDER_TARGET), g.ct[i]->drawn = true, g.ct[i]->e5 = false,
                target_rendered(g.ct[i]);
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = depth.view;
    if (g.ds && depth_read) {   // (no read-only view made: writable, as before)
        const D3D12_CPU_DESCRIPTOR_HANDLE ro = depth_view_read_only(depth);
        if (ro.ptr) dsv = ro;
        else depth_read = false;
    }
    if (g.ds)
        target_level_state(g.ds, g.ds_level, 1, depth_read ? kDepthSampled : D3D12_RESOURCE_STATE_DEPTH_WRITE), g.ds->drawn = true,
            target_rendered(g.ds);
    if (keep) {
        BindState& k = keep->s;
        static_assert(sizeof k.viewport == sizeof s.viewport && sizeof k.scissor == sizeof s.scissor &&
                          sizeof k.stencil_ref == sizeof s.stencil_ref && sizeof k.blend_color == sizeof s.blend_color,
                      "BindState holds State's fields");
        keep->dsv = dsv;
        std::memcpy(k.viewport, s.viewport, sizeof k.viewport);
        k.depth_near = s.depth_near, k.depth_far = s.depth_far;
        std::memcpy(k.scissor, s.scissor, sizeof k.scissor);
        std::memcpy(k.stencil_ref, s.stencil_ref, sizeof k.stencil_ref);
        std::memcpy(k.blend_color, s.blend_color, sizeof k.blend_color);
        return;
    }
    targets_set(l, s, g, dsv, vp);
}

/// RX_D3D12_SERIAL=1 (a diagnosis): a UAV barrier on everything after each draw and dispatch, so that each waits for the one
/// before it and DRED's breadcrumbs stop at the one that faulted, not at the oldest of those the GPU ran together
void serial_barrier(ID3D12GraphicsCommandList* l) {
    static const bool on = [] {
        const bool v = env_on("RX_D3D12_SERIAL");
        if (v) logf("d3d12: RX_D3D12_SERIAL: each draw and dispatch waits for the one before it");
        return v;
    }();
    if (!on) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    l->ResourceBarrier(1, &b);
}

/// Whether a draw that samples its depth target has it bound read-only (RX_D3D12_NO_DEPTH_READ_ONLY=1: writable, in DEPTH_WRITE
/// as it is sampled, as before)
bool depth_read_only_on() {
    static const bool on = !env_on("RX_D3D12_NO_DEPTH_READ_ONLY");
    return on;
}

// doc: docs/d3d12.md#82-a-depth-target-a-draw-samples
/// The pipeline of a draw that samples the depth target it tests against, which bind_targets binds read-only for it: its own, or
/// the same one writing neither depth nor stencil when its own writes them (what it would have written there is dropped)
Pipe* read_only_depth_pipe(const Program& p, const Fixed& fx, const InputLayout& il, const DrawTargets& tg, Pipe* own,
                           bool search = false) {
    const bool depth_writes = fx.depth.DepthEnable && fx.depth.DepthWriteMask != D3D12_DEPTH_WRITE_MASK_ZERO;
    const bool stencil_writes = fx.depth.StencilEnable && fx.depth.StencilWriteMask != 0;
    static std::unordered_set<uint64_t> told;   // (each program once, 16 at most)
    if (told.size() < 16 && told.insert(p.key).second)
        logf("d3d12: a draw (program %016llx) samples the depth target it tests against (%ux%u): bound read-only%s",
             (unsigned long long)p.key, tg.width, tg.height,
             !depth_writes && !stencil_writes ? ""
             : depth_writes                   ? (stencil_writes ? ", its depth and stencil writes dropped" : ", its depth writes dropped")
                                              : ", its stencil writes dropped");
    if (!depth_writes && !stencil_writes) return own;
    Fixed ro = fx;
    ro.depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    ro.depth.StencilWriteMask = 0;
    return graphics_pipeline(p, ro, il, tg.rtv, tg.nrt, tg.dsv, tg.samples, search);
}

}  // namespace

uint64_t roots_hash() { return hash_of(root_hashes, 0x510e527fade682d1ull); }

// doc: docs/d3d12.md#37-the-pipeline-store
void pipes_remade(int64_t present) {
    const uint64_t done = dev.fence ? dev.fence->GetCompletedValue() : 0;
    while (!retired.empty() && retired.front().at <= done) {
        retired.front().pso->Release();
        retired.pop_front();
    }
    std::vector<Remade> made;
    {
        std::lock_guard<std::mutex> g(remade_mu);
        if (remade.empty()) return;
        made.swap(remade);
    }
    int put = 0;
    for (const Remade& r : made) {
        if (!pipe_made(*r.pe)) {   // (made again before its first making's job had ended: at a later present)
            std::lock_guard<std::mutex> g(remade_mu);
            remade.push_back(r);
            continue;
        }
        if (r.pe->pso.p) retired.push_back({dev.signaled, r.pe->pso.p});   // (every list that drew with it is executed)
        r.pe->pso.p = r.pso;
        put++;
    }
    static int64_t total, told_at = INT64_MIN / 2;
    total += put;
    if (put && remakes_left.fetch_sub(put) == put && present - told_at >= 1800) {   // (all in place: said 1,800 presents apart)
        told_at = present;
        logf("d3d12: the pipeline store: %lld of its graphics pipelines made again from their shaders and in place, at present "
             "%lld", (long long)total, (long long)present);
    }
}

void inplace_flush() {
    if (!inplace_tally.n) return;
    work_add_n(kWorkInplace, inplace_tally.n, inplace_tally.ns, inplace_tally.longest, inplace_tally.bytes);
    inplace_tally = {};
}

int64_t st_barriers[kBarrierKinds];   // (rings_line's window, by kind)
void count_barriers(BarrierKind kind, int64_t n) { st_barriers[kind] += n; }

std::string rings_line() {
    std::string s = "; rings:";
    char b[200];
    const std::pair<const char*, Ring*> rings[] = {{"upload", &upload}, {"upload in VRAM", &upload_vram}, {"views", &views},
                                                   {"storage", &storage}, {"bounce", &bounce}};
    for (const auto& [name, r] : rings) {
        if (!r->size) continue;
        if (r == &views) snprintf(b, sizeof b, " %s %lld taken", name, (long long)r->taken);
        else snprintf(b, sizeof b, " %s %.1f MB", name, (double)r->taken / 1048576.0);
        s += b;
        if (r->waits || r->sends) {
            snprintf(b, sizeof b, " (%lld waits %.0f ms, %lld sends)", (long long)r->waits, (double)r->wait_ns / 1e6,
                     (long long)r->sends);
            s += b;
        }
        s += ",";
        r->taken = r->waits = r->wait_ns = r->sends = 0;
    }
    if (bounce.size) {
        snprintf(b, sizeof b, " copied in %.1f MB, back %.1f MB,", (double)live_in_bytes / 1048576.0,
                 (double)live_back_bytes / 1048576.0);
        s += b;
        live_back_bytes = live_in_bytes = 0;
    }
    if (shadow_buf) {
        snprintf(b, sizeof b, " compared %.1f MB (%lld waits for views, %lld back whole for want of them),",
                 (double)st_diffed_bytes / 1048576.0, (long long)st_diff_waits, (long long)st_diff_whole);
        s += b;
        st_diffed_bytes = st_diff_waits = st_diff_whole = 0;
    }
    if (homes.heap.size) {
        uint64_t bytes = 0;
        for (const auto& [lo, h] : homes.m) bytes += h.hi - h.lo;
        snprintf(b, sizeof b, " homes %llu %.1f MB,", (unsigned long long)homes.m.size(), (double)bytes / 1048576.0);
        s += b;
    }
    snprintf(b, sizeof b, " lists sent before a draw for a copy %lld (%lld of draws with no global memory),", (long long)st_splits,
             (long long)st_splits_bare);
    s += b;
    st_splits = st_splits_bare = 0;
    snprintf(b, sizeof b,
             " lists sent on the way %lld (homes kept live past them %lld; for an idle GPU %lld), draws' geometry over a live "
             "copy %lld,",
             (long long)st_lists_on_the_way, (long long)st_kept_live, (long long)st_idle_sends, (long long)st_geo_live);
    s += b;
    st_lists_on_the_way = st_kept_live = st_geo_live = st_idle_sends = 0;
    snprintf(b, sizeof b, " barriers: %lld transitions of buffers (%lld more between geometry and storage), %lld of textures' "
             "subresources, %lld UAV (%lld more the game's),", (long long)st_barriers[kBarrierBuffer],
             (long long)st_barriers[kBarrierGeoStorage], (long long)st_barriers[kBarrierTexture], (long long)st_barriers[kBarrierUav],
             (long long)st_barriers[kBarrierGameUav]);
    s += b;
    for (int64_t& n : st_barriers) n = 0;
    snprintf(b, sizeof b, " pipelines set %lld (%lld kept as the list had them),", (long long)st_pso_sets, (long long)st_pso_kept);
    s += b;
    st_pso_sets = st_pso_kept = 0;
    snprintf(b, sizeof b, " views made %lld, copied from the view cache %lld,", (long long)st_views_made, (long long)st_views_copied);
    s += b;
    st_views_made = st_views_copied = 0;
    {   // (RX_D3D12_MEMOS)
        int64_t m[4], v[2];
        memo_counts(m);
        srv_memo_counts(v);
        snprintf(b, sizeof b,
                 " memos (%d): programs %lld of %lld, answers %lld of %lld, views %lld of %lld, pipelines %lld of %lld, sampler tables "
                 "%lld of %lld,",
                 memos_now.load(), (long long)m[0], (long long)m[1], (long long)m[2], (long long)m[3], (long long)v[0],
                 (long long)v[1], (long long)st_pipes_memo, (long long)st_pipes_asked, (long long)st_samps_memo,
                 (long long)st_samps_asked);
        st_pipes_memo = st_pipes_asked = st_samps_memo = st_samps_asked = 0;
        s += b;
    }
    if (gp_rule.draws) {   // (RX_D3D12_GP_TABLE=3: what the rule said, whatever RX_D3D12_GP_TABLE_DRAWS made of it)
        const int64_t* by = gp_rule.by;
        snprintf(b, sizeof b, " global loads: %lld draws and dispatches, %lld to search (a copy written by the draw %lld,",
                 (long long)gp_rule.draws, (long long)gp_rule.searched, (long long)by[kGpCopyWritten]);
        s += b;
        snprintf(b, sizeof b, " bound by a stage that stores %lld, written before %lld, bounced %lld, a snapshot %lld,",
                 (long long)by[kGpCopyStores], (long long)by[kGpCopyDirty], (long long)by[kGpBounced], (long long)by[kGpSnapshot]);
        s += b;
        snprintf(b, sizeof b, " outside the table %lld, a pointer table's pool %lld, no table %lld, a batch's clean copy %lld),",
                 (long long)by[kGpOutside], (long long)by[kGpPointerPool], (long long)by[kGpNoTable], (long long)by[kGpBatch]);
        s += b;
        if (gp_table_mode() == 4) {   // (two programs: the draws and dispatches drawn with S's pipeline)
            snprintf(b, sizeof b, " %lld with the search's program,", (long long)st_gp_searching);
            s += b;
            st_gp_searching = 0;
        }
        gp_rule.draws = gp_rule.searched = 0;
        for (int64_t& v : gp_rule.by) v = 0;
    }
    snprintf(b, sizeof b, " driver banks %lld made, %lld kept (%lld made again the same),", (long long)st_banks_made,
             (long long)(st_banks_kept), (long long)st_banks_same);
    s += b;
    st_banks_made = st_banks_kept = st_banks_same = 0;
    snprintf(b, sizeof b, " sampler heaps taken %lld (%llu waits %.0f ms)", (long long)st_sampler_resets.exchange(0),
             (unsigned long long)samplers.waits, (double)samplers.wait_ns / 1e6);
    s += b;
    if (st_mesh_fallback) {
        snprintf(b, sizeof b, "; mesh draws %lld by the fallback", (long long)st_mesh_fallback.exchange(0));
        s += b;
    }
    if (st_batches || st_alone_writes || st_alone_states) {   // (RX_D3D12_MESH_BATCH: mesh_batch_emit's)
        snprintf(b, sizeof b,
                 "; mesh batches %lld of %lld draws (ended by other work %lld, other targets %lld, full %lld, the payloads %lld)",
                 (long long)st_batches, (long long)st_batched, (long long)st_batch_ends[kEndOther],
                 (long long)st_batch_ends[kEndTargets], (long long)st_batch_ends[kEndFull], (long long)st_batch_ends[kEndPayload]);
        s += b;
        snprintf(b, sizeof b, ", drawn alone %lld for a stage that writes memory, %lld for their targets' states",
                 (long long)st_alone_writes, (long long)st_alone_states);
        s += b;
        st_batches = st_batched = st_alone_writes = st_alone_states = 0;
        for (int64_t& n : st_batch_ends) n = 0;
    }
    if (st_colour_feedback) {   // (colour_taken's: what each read where it wrote is undefined)
        snprintf(b, sizeof b, "; draws that sample a colour target where they write it %lld", (long long)st_colour_feedback);
        s += b;
        st_colour_feedback = 0;
    }
    if (st_table_all) {
        snprintf(b, sizeof b, "; handle tables: %lld of %lld elements are the game's", (long long)st_table_live, (long long)st_table_all);
        s += b;
        st_table_live = st_table_all = 0;
    }
    if (st_colour_copied) {
        snprintf(b, sizeof b, "; draws that sample a copy of the colour target they write %lld", (long long)st_colour_copied);
        s += b;
        st_colour_copied = 0;
    }
    snprintf(b, sizeof b, "; samplers made %llu in %llu tables (%zu distinct), border colours %zu (%zu of samplers that sample the "
             "border)", (unsigned long long)borders.made, (unsigned long long)borders.tables, borders.distinct.size(),
             borders.all.size(), borders.sampled.size());
    s += b;
    samplers.waits = 0, samplers.wait_ns = 0;
    if (st_geo_in_place || st_geo_given_up)   // (its own line: the replay's is cut at about a kilobyte)
        logf("d3d12: the last window's draws: %lld read their indices and vertices in place, %lld copied them (%lld of those "
             "after their own views took a pool another way)",
             (long long)st_geo_in_place, (long long)(st_geo_copied), (long long)st_geo_given_up);
    st_geo_in_place = st_geo_copied = st_geo_given_up = 0;
    if (st_cbuf_asked && cbuf_dedup_mode() == 1)
        logf("d3d12: the last window's uniform buffers: %lld of %lld given the list's earlier copy of their range, %.1f MB not "
             "copied; %lld copies not given again after a write the GPU's progress made over them", (long long)st_cbuf_given,
             (long long)st_cbuf_asked, (double)st_cbuf_saved / 1048576.0, (long long)st_cbuf_retired);
    else if (st_cbuf_asked && cbuf_dedup_mode() == 2)
        logf("d3d12: the last window's uniform buffers (RX_D3D12_CBUF_DEDUP=2): %lld of %lld compared with the list's first copy "
             "of their range, %lld differed; %lld copies not compared after a write the GPU's progress made over them",
             (long long)st_cbuf_given, (long long)st_cbuf_asked, (long long)st_cbuf_differ, (long long)st_cbuf_retired);
    st_cbuf_asked = st_cbuf_given = st_cbuf_differ = st_cbuf_saved = st_cbuf_retired = 0;
    s += recorder_line();   // (RX_D3D12_RECORDER)
    return s;
}

uint64_t* page_table() { return pages_cpu; }
uint64_t* page_table_shadow() { return pages_cpu && pages_shadow ? pages_shadow : nullptr; }

void page_table_shadow_commit(uint64_t first, uint64_t count) {
    if (!pages_shadow || !count) return;
    const uint64_t end = std::min<uint64_t>(first + count, kPagesHeld);
    if (first >= end) return;
    constexpr uint64_t kAlign = 1ull << 16;   // (64 KB chunks)
    uint8_t* const base = reinterpret_cast<uint8_t*>(pages_shadow);
    uint8_t* const p0 = base + ((first * 8) & ~(kAlign - 1));
    uint8_t* const p1 = base + std::min<uint64_t>((end * 8 + kAlign - 1) & ~(kAlign - 1), pages_shadow_bytes);
    for (uint8_t* q = p0; q < p1;) {
        MEMORY_BASIC_INFORMATION mi{};
        if (VirtualQuery(q, &mi, sizeof mi) != sizeof mi || mi.State == MEM_FREE) break;
        uint8_t* const r_end = std::min(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize, p1);
        if (mi.State == MEM_RESERVE) {
            if (VirtualAlloc(q, (SIZE_T)(r_end - q), MEM_COMMIT, PAGE_READWRITE))
                pages_shadow_committed_bytes += (uint64_t)(r_end - q);
        }
        q = r_end > q ? r_end : q + 0x1000;
    }
}

bool page_table_shadow_committed(uint64_t index, uint64_t* end_index) {
    if (!pages_shadow || index >= kPagesHeld) return false;
    MEMORY_BASIC_INFORMATION mi{};
    uint8_t* const q = reinterpret_cast<uint8_t*>(pages_shadow) + index * 8;
    if (VirtualQuery(q, &mi, sizeof mi) != sizeof mi) return false;
    const uint64_t r_end = (uint64_t)((reinterpret_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize) -
                                      reinterpret_cast<uint8_t*>(pages_shadow)) / 8;
    if (end_index) *end_index = std::min<uint64_t>(std::max<uint64_t>(r_end, index + 1), kPagesHeld);
    return mi.State == MEM_COMMIT;
}

/// (RX_D3D12_MIRROR_PAGES) The twin's entries of the pages of [lo, hi) in the page table's windows, from the page table's (the
/// CPU's copy of them, pages_shadow): into the page's pool's mirror where the pool view the entry points into has a mirror's view
/// (mirror_pages_mirror) and GPU work wrote no page of it (gpu_pages), else the page table's own. The GPU reads an entry whole (8
/// bytes, aligned) as it was before the write or after: a list in flight reads either copy, which hold the same bytes until GPU
/// work writes the page, and that work is recorded after its pages' entries went back to the pool (mirror_mark)
void mirror_pages_range(uint64_t lo, uint64_t hi) {
    if (!mirror_pages_cpu || lo >= hi) return;
    lo &= ~0xFFFull, hi = (hi + 0xFFF) & ~0xFFFull;
    for (const mkwvk::PageWindow& w : kPagesWindows) {
        const uint64_t a0 = std::max(lo, w.base), a1 = std::min(hi, w.base + w.bytes);
        if (a0 >= a1) continue;
        auto g = gpu_pages.upper_bound(a0);   // (the marks: the one that holds a0, if any, then those after it)
        if (g != gpu_pages.begin() && std::prev(g)->second > a0) --g;
        for (uint64_t p = a0; p < a1; p += 4096) {
            while (g != gpu_pages.end() && g->second <= p) ++g;
            const bool marked = (g != gpu_pages.end() && g->first <= p) || marked_in(store_pages, p, p + 4096) ||
                                marked_in(back_pages, p, p + 4096);
            uint64_t r_end = 0;
            const uint64_t i = w.first + ((p - w.base) >> 12);
            const uint64_t e = page_table_shadow_committed(i, &r_end) ? pages_shadow[i] : 0;
            uint64_t v = e;
            if (e && !marked) {
                const uint64_t s = e >> 32;
                if (s >= kPoolViews && s - kPoolViews < pool_views.size())
                    if (const PoolView& pv = pool_views[s - kPoolViews]; pv.mirror && !pv.mirror_at)
                        v = pv.mirror << 32 | (e & 0xFFFFFFFFull);
            }
            mirror_pages_cpu[i] = v;
        }
    }
}

int64_t page_view(ID3D12Resource* buf, uint64_t offset, uint64_t bytes) {
    if (!pages_cpu || (offset & 15) || !bytes || bytes > (4ull << 27)) return -1;
    uint64_t slot;
    if (pool_views_used < kPoolViewsMax) {
        slot = kPoolViews + pool_views_used++;
    } else {   // (all made: one given back, once the GPU passed the list open when its null view was written)
        if (!pool_views_cooling.empty()) {
            const uint64_t done = dev.fence->GetCompletedValue();
            size_t kept = 0;
            for (const auto& c : pool_views_cooling)
                if (c.first > done) pool_views_cooling[kept++] = c;
                else pool_views_free.push_back(c.second);
            pool_views_cooling.resize(kept);
        }
        if (pool_views_free.empty()) return -1;
        slot = pool_views_free.back();
        pool_views_free.pop_back();
    }
    if (mirror_pages_cpu) {   // (RX_D3D12_MIRROR_PAGES: a mirror's view of the same bytes, mirror_pages_mirror)
        if (pool_views.size() <= slot - kPoolViews) pool_views.resize(slot - kPoolViews + 1);
        pool_views[slot - kPoolViews] = {buf, offset, bytes, 0};
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.FirstElement = offset / 4;
    u.Buffer.NumElements = (UINT)(bytes / 4);
    u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    view_uav(buf, nullptr, &u, {view_cpu.ptr + (SIZE_T)slot * view_step});
    rec::settle();   // (RX_D3D12_RECORDER: the view made before the page table points at it, which the GPU reads at once)
    // (the view, write-combined like the page table, in memory before the entry: such stores to two lines may land in
    // either order)
    _mm_sfence();
    return (int64_t)slot;
}

int64_t page_views_used() { return (int64_t)pool_views_used; }

void page_view_free(int64_t slot) {
    if (slot < (int64_t)kPoolViews || slot >= (int64_t)(kPoolViews + pool_views_used)) return;
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    view_uav(nullptr, nullptr, &u, {view_cpu.ptr + (SIZE_T)slot * view_step});   // (the buffer goes: no view of it is left)
    if ((uint64_t)slot - kPoolViews < pool_views.size()) {   // (RX_D3D12_MIRROR_PAGES)
        PoolView& v = pool_views[(uint64_t)slot - kPoolViews];
        if (v.mirror) mirror_views_dying.push_back({dev.signaled + 1, v.mirror});
        v = PoolView{};
    }
    pool_views_cooling.push_back({dev.signaled + 1, (uint64_t)slot});
}

int64_t page_views_free() { return (int64_t)(pool_views_free.size() + pool_views_cooling.size()); }

uint64_t blocks_key() {
    static const uint64_t k = getenv("RX_D3D12_BLOCKS") ? strtoull(getenv("RX_D3D12_BLOCKS"), nullptr, 16) : 0;
    return k;
}

uint64_t blocks_base() { return blocks_buf.get() ? kBlocksView << 32 : 0; }

uint64_t probe_base() { return probe_buf.get() ? kProbeView << 32 : 0; }

namespace {
int64_t drawn_at_send;   // (replay_mu) st_drawn when the open list was last sent
}  // namespace

void send_if_long() {
    const ListSwitches& w = list_switches();
    const int64_t held = st_drawn.load(std::memory_order_relaxed) - drawn_at_send;
    const bool due = w.send_every && held >= w.send_every;   // (RX_D3D12_SEND_EVERY)
    // (RX_D3D12_SEND_IDLE: the GPU has run past every list sent, so it waits for this one; the fence read only once the list
    // holds that many)
    const bool idle = !due && w.send_idle && held >= w.send_idle && dev.fence->GetCompletedValue() >= dev.signaled;
    if ((due || idle) && cmd_open()) {
        st_idle_sends += idle;
        const OnTheWay way;
        cmd_flush();
    }
}

int64_t drawn_unsent() { return st_drawn.load(std::memory_order_relaxed) - drawn_at_send; }

// doc: docs/d3d12.md#51-the-way-back
/// (cmd_flush) The bounce's live copies back to their pools at the list's end, but for the fresh ones (live_back_all): the CPU
/// learns what the GPU did from the lists' fences. With RX_D3D12_KEEP_LIVE a list sent on the way (on_the_way) keeps the
/// homes live: nothing waits for its fence, and the CPU writes nothing the next list reads before it is recorded, so they go
/// back at a submit's end, a stop at a wait or a present, or once a draw could reach the pool there instead (live_prepare).
/// The bounce ring's copies go back with it: their room is the ring's again once the GPU passed the list
void draws_list_closing(ID3D12GraphicsCommandList* l) {
    if (on_the_way) st_lists_on_the_way++;
    if (on_the_way && list_switches().keep_live && !live.v.empty()) {
        static std::vector<LiveRange> out;
        out.clear();
        live.take_if([](const LiveRange& r) { return !r.fresh && !r.buf; }, &out);
        for (const LiveRange& r : live.v) st_kept_live += !r.fresh;
        live_back(l, out);
        return;
    }
    live_back_all(l);
}

void draws_frame_end() {
    copy_pools_present();
    mirrors_make();   // (the VRAM mirrors wanted since; the audit)
    home_frame++;
    homes.stale(home_frame, 120);
}

bool pool_closing(ID3D12Resource* buf) {
    for (const LiveRange& r : live.v)
        if (r.pool == buf) return false;
    std::vector<uint64_t> drop;
    for (const auto& [lo, h] : homes.m) {
        if (h.pool != buf) continue;
        if (h.live) return false;
        drop.push_back(lo);
    }
    if (const auto it = mirrors.find(buf); it != mirrors.end()) {
        if (it->second.buf) return false;   // (given up first, as the game freed its pool: mirrors_make)
        mirror_forget(it);
    }
    for (const uint64_t lo : drop) homes.drop(lo);   // (homes are taken by range: a pool opened since over it makes its own)
    return true;
}

void pool_closed(ID3D12Resource* buf) { buffer_uses.erase(buf); }

void homes_collected(uint32_t before) {
    mirrors_collected(before);   // (the VRAM mirrors)
    copy_pools_collected(before);   // (the pools' copies, and pools opened in parts)
}

void cbuf_retired_write(uint64_t dst, uint64_t n) { cbuf_retired_note(dst, n); }

void homes_stream_write(uint64_t dst, uint64_t n, const char* what) {
    cbuf_stream_write(dst, n);   // (the uniform buffers' copies made before it, over its bytes, are not given again)
}

void list_copied() { copied_at = flushes; }

void rings_flushed(uint64_t value) {
    flushes++;
    drawn_at_send = st_drawn.load(std::memory_order_relaxed);
    if (!ready) return;
    upload.flushed(value);
    upload_vram.flushed(value);
    views.flushed(value);
    storage.flushed(value);
    bounce.flushed(value);
}

uint8_t* ring_upload(uint64_t n, uint64_t align, ID3D12Resource** buffer, uint64_t* offset) {
    if (!setup()) return nullptr;
    const uint64_t at = upload.alloc(n, align);   // (a copy's source: system memory whatever the list's RX_D3D12_UPLOAD_VRAM)
    if (at == kNone) return nullptr;
    *buffer = upload_buf.get();
    *offset = at;
    return upload_cpu + at;
}

// doc: docs/d3d12.md#36-workers
/// (replay_mu) The replay's wait for a program's translation (program_wait), the programs the op stream asks for after this op
/// started first (d3d_replay.cpp translate_ahead): the workers make them while this one is waited for, where each was made in
/// turn as the replay came to its draw
static void program_wait_ahead(const Program& p) {
    if (program_made(p)) return;
    translate_ahead();
    program_wait(p);
}

void target_formats(const Attachment color[8], const Attachment& depth, TargetFormats* out) {
    DrawTargets tg;
    draw_targets(color, depth, &tg);
    TargetFormats& f = *out;
    std::copy(std::begin(tg.types), std::end(tg.types), f.types);
    std::copy(std::begin(tg.rtv), std::end(tg.rtv), f.rtv);
    f.nrt = tg.nrt, f.dsv = tg.dsv, f.samples = tg.samples;
}

void target_formats_ahead(const nvn_p_set_rt& rt, TargetFormats* out) {
    TargetFormats& g = *out;
    g = {};
    for (int i = 0; i < 8; i++) {
        if (i >= rt.n || !rt.color[i]) continue;
        const nvn_view* v = rt.has_cview[i] ? &rt.cview[i] : nullptr;
        bool twice = false;   // (a view at two slots: the later one left unattached, as draw_targets has it)
        for (int j = 0; j < i && !twice; j++)
            twice = rt.color[j] == rt.color[i] && rt.has_cview[j] == rt.has_cview[i] && (!v || !std::memcmp(&rt.cview[j], v, sizeof *v));
        const DXGI_FORMAT f = twice ? DXGI_FORMAT_UNKNOWN : colour_format(rt.color[i], v);
        if (f == DXGI_FORMAT_UNKNOWN) continue;
        g.types[i] = color_type(f), g.rtv[i] = f, g.nrt = (UINT)i + 1;
        g.samples = std::max(rt.color[i]->d.samples, 1);
    }
    for (UINT i = 0; i < g.nrt; i++)   // (a gap: as draw_targets has it)
        if (g.rtv[i] == DXGI_FORMAT_UNKNOWN) g.rtv[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
    g.dsv = depth_format(rt.depth, rt.has_dview ? &rt.dview : nullptr);
    if (g.dsv != DXGI_FORMAT_UNKNOWN) g.samples = std::max(rt.depth->d.samples, 1);
}

void target_formats_listed(const ListedState& r, TargetFormats* out) {
    TargetFormats& g = *out;
    g = {};
    for (int i = 0; i < 8; i++) {
        const DXGI_FORMAT f = i < (int)r.targets && r.color_nvn[i] ? drawn_format((int)r.color_nvn[i], (int)r.view_nvn[i], false) : DXGI_FORMAT_UNKNOWN;
        if (f != DXGI_FORMAT_UNKNOWN) g.types[i] = color_type(f), g.rtv[i] = f, g.nrt = (UINT)i + 1;
    }
    for (UINT i = 0; i < g.nrt; i++)
        if (g.rtv[i] == DXGI_FORMAT_UNKNOWN) g.rtv[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (r.has_depth) g.dsv = drawn_format((int)r.depth_nvn, 0, true);
    g.samples = std::max((int)r.samples, 1);
}

MadeAhead draw_ahead(const Program& p, const std::vector<Stage>& stages, D3D12_GRAPHICS_PIPELINE_STATE_DESC d, PipeKey* key) {
    if (p.failed || p.compute || stages.empty() || stages[0].dxil.empty() || program_endless(p.key) || program_hung(p.key)) return MadeAhead::kHad;
    d.pRootSignature = root_graphics.get();
    d.VS = {stages[0].dxil.data(), stages[0].dxil.size()};
    if (stages.size() > 1) d.PS = {stages[1].dxil.data(), stages[1].dxil.size()};
    if (!d.pRootSignature || shaders_stopped(p.key, d.VS.pShaderBytecode, d.VS.BytecodeLength, d.PS.pShaderBytecode, d.PS.BytecodeLength)) return MadeAhead::kHad;
    const Waiting why("the driver makes, for Precompile, the pipeline of program", p.key);
    const bool there = device_there();
    const int64_t t0 = work_clock();
    if (!pipeline_memory(d.VS.BytecodeLength + d.PS.BytecodeLength)) return MadeAhead::kRefused;
    bias_shared(d.RasterizerState);   // (one noted by an earlier version, too)
    *key = pipe_key(d);
    const MadeAhead a = pipestore_on() && pipestore_draws() ? pipestore_make(*key, d) : warm_make(*key, d);
    // (the same 40 or so programs at every start take a Series S's driver most of Precompile's time: which, and how large, is what making them lighter starts from)
    if (const int64_t ns = work_clock() - t0; ns >= 20'000'000'000)
        logf("d3d12: program %016llx's pipeline (a draw's) took %.0f s to make ahead, %zu and %zu bytes of DXIL (vertex, pixel)", (unsigned long long)p.key, ns / 1e9,
             d.VS.BytecodeLength, d.PS.BytecodeLength);
    if (a == MadeAhead::kLost && there)
        pipeline_lost(p.key, work_clock() - t0, shaders_mark(d.VS.pShaderBytecode, d.VS.BytecodeLength, d.PS.pShaderBytecode, d.PS.BytecodeLength));
    return a;
}

const void* op_ahead(const State& s, const AheadOp& op, const TargetFormats& tg, int64_t* pipes) {
    const bool compute = op.kind == AheadOp::kDispatch;
    const uint8_t none[8]{};
    const Program* p = program_for(s, compute, compute ? none : tg.types);
    if (!p) return nullptr;
    if (!program_made(*p)) return p;
    // (its pipelines by the same keys as the replay's, dispatch_one, draw_one and mesh_one, whose own they are when it gets there. One
    // that sees another state there makes its own then, as before)
    if (!pipes || p->failed || p->stages.empty() || p->compute != compute || program_hung(p->key) || !setup()) return nullptr;
    const size_t had = pipelines.size() + compute_pipelines.size();
    const auto asked = [&] { *pipes += (int64_t)(pipelines.size() + compute_pipelines.size() - had); };
    if (compute) {
        (void)stage_pipeline(p->stages[0], p->key);
        return asked(), nullptr;
    }
    if ((!tg.nrt && tg.dsv == DXGI_FORMAT_UNKNOWN) || p->mesh != (op.kind == AheadOp::kMesh)) return nullptr;
    D3D_PRIMITIVE_TOPOLOGY topology;
    const int prim = p->mesh ? p->mesh_prim : op.draw.prim;
    int drawn_as = prim;
    if (!topology_of(prim, &topology, &drawn_as)) return nullptr;
    Fixed fx;
    InputLayout il{};
    if (p->mesh) {
        fixed_state(s, drawn_as, -1, tg.rtv, tg.dsv, tg.samples, &fx);
        for (const Stage& st : p->mesh_cs) (void)stage_pipeline(st, p->key);
    } else {
        if (op.draw.count <= 0 || op.draw.instances <= 0) return nullptr;
        fixed_state(s, drawn_as, strip_index(op.draw, drawn_as), tg.rtv, tg.dsv, tg.samples, &fx);
        input_layout(s, p->vertex_inputs, &il);
    }
    (void)graphics_pipeline(*p, fx, il, tg.rtv, tg.nrt, tg.dsv, tg.samples);
    return asked(), nullptr;
}

namespace {
// (longshot, compute rasteriser) The wrapped fragment's records/output/validity buffers and the first
// dispatch that exercises them. The buffers are made once; the first dispatch clears the records so the
// wrapped fragment reads defined zeros until the rasteriser writes real records.
bool wrap_buffers_ready();
bool wrap_view_fill(const Program& p, Tables& t);
constexpr uint32_t kWrapMaxTriangles = 8192;           // (per draw in the tiled rasteriser)
constexpr uint32_t kWrapTriWords = (kWrapMaxTriangles + 31) / 32;
bool dispatch_wrapped_fragment(ID3D12GraphicsCommandList* l, const Program& p, const Tables& t, const uint32_t* push,
                               const D3D12_VIEWPORT& vp, int triangle, bool front_ccw, uint32_t cull_mode, Target* depth_target,
                               bool depth_test, bool depth_write, uint32_t depth_func, float depth_near, float depth_far,
                               uint32_t tri_offset = 0, const DrawTargets* resolve_tg = nullptr, int resolve_kind = 0);

std::atomic<int>& wrap_budget() {
    static std::atomic<int> budget{env_int("RX_D3D12_WRAP_DISPATCH", 0)};
    return budget;
}

bool wrap_dispatch_want(const Program& p) {
    if (p.compute_fragment.dxil.empty()) return false;
    const bool auto_mode = dev.caps.wave_min < 32 && wave16_renderer_selected();
    if (!auto_mode) {
        if (wrap_budget().load() <= 0) return false;
        static const char* const only = getenv("RX_D3D12_WRAP_KEY");
        if (only) return strtoull(only, nullptr, 16) == p.key;
    }
    return true;
}

std::atomic<bool> so_capture_pending{false};
bool so_capture_spent = false;
struct SoGeometry {
    uint64_t offset = 0, alloc_bytes = 0; // (bytes from wrap_buffers.vertex_offset)
    uint32_t count = 0, stride = 0;
    std::vector<uint32_t> attrs;
    bool has_offset = false, ready = false;
};
std::map<uint64_t, SoGeometry> so_geoms;
std::map<Target*, uint64_t> depth_write_seq;
uint64_t so_pending_key = 0;      // (the capture in so_cap.buf not yet copied to its program's slot)
bool so_geometry_ready_for(uint64_t key) {
    const auto it = so_geoms.find(key);
    return it != so_geoms.end() && it->second.ready;
}
uint32_t so_geometry_count_for(uint64_t key) {
    const auto it = so_geoms.find(key);
    return it == so_geoms.end() ? 0u : it->second.count;
}
bool so_capture_want(const Program& p) {
    if (so_capture_pending.load() || so_capture_spent) return false;
    static const char* const e = getenv("RX_D3D12_SO_CAPTURE");
    if (!e) return false;
    if (!(!strcmp(e, "any") || strtoull(e, nullptr, 16) == p.key)) return false;
    if (!logging_now()) {
        int64_t present = 0;
        frame_info(&present, nullptr, nullptr, nullptr);
        log_at.store(present);
    }
    so_capture_spent = true;
    return true;
}
struct SoCaptureDraw {
    ID3D12GraphicsCommandList* l;
    const Program* p;
    ID3D12PipelineState* normal_pso;
    const InputLayout* il;
    const Fixed* fx;
    const DrawTargets* tg;
    bool indexed;
    UINT count, instances, start, base_vertex, base_instance;
    bool restore_pso = true;
};
bool so_capture_draw(const SoCaptureDraw& d);

/// What the compute resolve can write for this draw: 0 no, 1 one R10G10B10A2 3D slice
/// (overwrite, e40), 2 one R11G11B10F 2D target (source-alpha blend, no depth target,
/// dc5), 3/4/5 the same 2D target with a depth target (its depth test read through an
/// SRV, depth writes off): overwrite, source-alpha blend or source-alpha/one additive.
bool is_compute_resolve_array(const Target* t) {
    return t && (t->d.target == NVN_TEXTURE_TARGET_2D_ARRAY || t->d.target == NVN_TEXTURE_TARGET_CUBEMAP ||
                 t->d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY);
}

int compute_resolve_target_kind(const DrawTargets& tg, const State& s) {
    if (tg.nrt != 1 || tg.samples != 1 || !tg.ct[0]) return 0;
    const Target* t = tg.ct[0];
    if (!t->res || !t->uav || tg.ct_level[0] >= t->levels || tg.ct_layers[0] != 1) return 0;
    if ((s.chmask.mask & 0xfu) != 0xfu || s.color.logic_op != NVN_LOGIC_OP_COPY) return 0;
    if (!tg.ds && !t->depth && t->d.target == NVN_TEXTURE_TARGET_3D && t->d.samples <= 1 &&
        t->levels == 1 && tg.ct_level[0] == 0 &&
        t->format == DXGI_FORMAT_R10G10B10A2_UNORM && tg.ct_layer[0] < t->d.depth && !(s.color.blend_en & 1u))
        return 1;
    const bool is_array = is_compute_resolve_array(t);
    if (t->depth || (t->d.target != NVN_TEXTURE_TARGET_2D && !is_array) || t->d.samples > 1 ||
        t->format != DXGI_FORMAT_R11G11B10_FLOAT)
        return 0;
    if (is_array && tg.ct_layer[0] >= std::max(1u, t->d.depth)) return 0;
    const bool blend = (s.color.blend_en & 1u) != 0;
    const bool alpha_blend = blend && s.blend[0].src_rgb == NVN_BLEND_FUNC_SRC_ALPHA &&
                             s.blend[0].dst_rgb == NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA &&
                             s.blend[0].eq_rgb == NVN_BLEND_EQUATION_ADD;
    const bool add_blend = blend && s.blend[0].src_rgb == NVN_BLEND_FUNC_SRC_ALPHA &&
                           s.blend[0].dst_rgb == NVN_BLEND_FUNC_ONE &&
                           s.blend[0].eq_rgb == NVN_BLEND_EQUATION_ADD;
    if (!tg.ds) {
        if (is_array) return 0;
        if (alpha_blend) return 2;
        return 0;
    }
    // The compute rasteriser tests a private float copy of the depth target. Blend-off draws may
    // write that depth too (kind 6); every other depth-tested draw writes colour only.
    if (!tg.ds->depth || tg.ds_level != 0 || tg.ds->d.samples > 1 || tg.ds->d.target != NVN_TEXTURE_TARGET_2D ||
        tg.ds->d.depth != 1 || tg.ds->levels != 1 || s.ds.st)
        return 0;
    if (blend) {
        if (is_array) return 0;
        if (s.ds.dw) {
            if (!s.ds.dt) return 0;
            if (alpha_blend) return 7;
            if (add_blend) return 8;
            return 0;
        }
        if (alpha_blend) return 4;
        if (add_blend) return 5;
        return 0;
    }
    if (s.ds.dw) return s.ds.dt ? 6 : 0;
    return 3;
}
Pipe* resolve_test_pipeline();
Pipe* resolve_2d_test_pipeline();
Pipe* resolve_pipeline_for(int kind, bool is_array = false);
void dispatch_compute_resolve(ID3D12GraphicsCommandList* l, const Program& p, const DrawTargets& tg,
                              const D3D12_VIEWPORT& vp, int kind, uint32_t groups_override = 0);

bool subgroup_use(const Shader::Info& info) {
    return info.uses_subgroup_vote || info.uses_subgroup_invocation_id || info.uses_subgroup_shuffles ||
           info.uses_subgroup_mask;
}

/// Whether any stage a draw or dispatch of p can run uses the guest's 32-lane warp operations.
bool program_uses_guest_warps(const Program& p) {
    for (const Stage& st : p.stages)
        if (!st.wave16_safe && subgroup_use(st.info)) return true;
    for (const Stage& st : p.search)
        if (!st.wave16_safe && subgroup_use(st.info)) return true;
    if (p.mesh) {
        for (const Stage& st : p.mesh_cs)
            if (!st.wave16_safe && subgroup_use(st.info)) return true;
        for (const Stage& st : p.mesh_cs_search)
            if (!st.wave16_safe && subgroup_use(st.info)) return true;
    }
    return false;
}
}  // namespace

namespace {
int64_t presents_now();
DrawDepths draw_depths;   // (replay_mu)

/// (draw_one) Whatever way a colour draw is left out from here on, what it draws knows (d3d_draw_depths.h)
struct ColourLeft {
    uint64_t thing;   // (0: no colour draw, or one that is not followed)
    bool drawn = false;
    ~ColourLeft() {
        if (thing) drawn ? draw_depths.drew(thing, presents_now()) : draw_depths.left(thing, presents_now());
    }
};
}  // namespace

namespace {
// (below, with the indirect ring)
const char* draw_args_why(const DrawArgs& a, indirect::Plan* plan);
bool draw_args_take(ID3D12GraphicsCommandList* l, const DrawArgs& a, const indirect::Plan& plan);
ID3D12CommandSignature* draw_args_signature(const Program& p, bool indexed);
void draw_args_issue(ID3D12GraphicsCommandList* l, const DrawArgs& a, const indirect::Plan& plan, const Program& p);
}  // namespace

/// (replay_mu) The exposure the game's last pass over the scene brightens it by (its fragment stage's c3 + 0x38), for the look at the
/// picture: white with a huge one, the game measured the scene wrong; white with the usual one, the light itself is (RX_VK_EXPOSURE_LOG's word)
static void exposure_look(const State& s, const Program& p) {
    static std::unordered_map<uint64_t, bool> known;   // (by the program's number: only the frames looked at ask)
    const auto [it, fresh] = known.try_emplace(s.prog.serial, false);
    if (fresh) it->second = program_has_code(s, 0x73320e720a317817ull);
    if (!it->second) return;
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 1) {
            const uint32_t w = stage_cbuf_word(s, st, 3, 0x38);
            float f;
            std::memcpy(&f, &w, 4);
            picture_watch_exposure(f);
        }
}

static bool draw_one(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a) {
    if (!s.has_prog || a.count <= 0 || a.instances <= 0) return left(st_other, "no program, or nothing to draw");
    if (!setup()) return left(st_other, "the draws' setup failed");
    DrawTargets tg;
    if (!draw_targets(color, depth, &tg) && !bare_targets(s, &tg)) return left(st_other, "no target");
    // (the scene's camera and depth for XeSS, FSR and the mods' world layer, d3d_temporal.cpp: the vertex stage's uniform buffer 0, NVN's binding 0)
    if ((temporal_on || world_on.load(std::memory_order_relaxed)) && tg.nrt && tg.ct[0] && tg.ds)
        temporal_note_scene(tg.ct[0], tg.rtv[0], tg.width, tg.height, tg.ds, tg.ds_level, s.ubo[0][0].addr, s.ubo[0][0].size);
    // (what it draws, and whether into colour or the depth alone: a depth with no colour comes out white, d3d_draw_depths.h)
    static const bool depths_held = env_int("RX_D3D12_DRAW_DEPTH_HOLD", 1) != 0;
    const uint64_t thing = depths_held && a.indexed && !a.indirect && !s.raster_discard
                               ? draw_thing(tg.ds, s.vbuf[0].address, a.ibuf, a.first, a.count, a.base_vertex) : 0;
    bool colours = false;
    for (UINT i = 0; i < tg.nrt && i < 8; i++) colours |= tg.ct[i] && (s.chmask.mask >> (4 * i) & 0xF);
    ColourLeft ends{colours ? thing : 0};
    indirect::Plan plan;
    if (a.indirect)
        if (const char* why = draw_args_why(a, &plan)) return left(st_other, why);
    // the program, the topology, the pipeline
    const Program* p = program_for(s, false, tg.types);
    if (!p || p->compute || p->stages.empty()) return left(st_no_program, "its program does not translate");
    if (p->mesh) return left(st_other, "a mesh program's draw that is no mesh draw");
    if (picture_watch_looks()) exposure_look(s, *p);
    if (program_hung(p->key)) return left(st_other, "it hung the GPU in an earlier run");
    const CrumbFor crumb("a draw", p->key);
    static const char* const only_draw_key = getenv("RX_D3D12_ONLY_DRAW_KEY");
    if (only_draw_key && *only_draw_key && p->key != strtoull(only_draw_key, nullptr, 16))
        return left(st_other, "diagnostic draw key filter");
    static const char* const only_guest_key = getenv("RX_D3D12_ONLY_GUEST_KEY");
    if (only_guest_key && *only_guest_key && program_uses_guest_warps(*p) && !hex_key_list_has(only_guest_key, p->key))
        return left(st_other, "diagnostic guest draw key filter");
    static const uint64_t log_draws_want = [] {
        const char* k = getenv("RX_D3D12_LOG_DRAWS_KEY");
        return k ? strtoull(k, nullptr, 16) : 0ull;
    }();
    static const bool log_draws_same = env_on("RX_D3D12_LOG_DRAWS_KEY_SAME");
    if (log_draws_want && p->key == log_draws_want && draw_log_trigger.load() < 0) {
        int64_t present = 0;
        frame_info(&present, nullptr, nullptr, nullptr);
        draw_log_trigger.store(log_draws_same ? present : present + 1);
    }
    static const uint64_t draw_order_want = [] {
        const char* k = getenv("RX_D3D12_DRAW_ORDER_KEY");
        return k ? strtoull(k, nullptr, 16) : 0ull;
    }();
    if (draw_order_want && p->key == draw_order_want && order_at.load() < 0) {
        int64_t present = 0;
        frame_info(&present, nullptr, nullptr, nullptr);
        order_at.store(present + 1);
    }
    if (order_at.load() >= 0) {
        int64_t present = 0;
        frame_info(&present, nullptr, nullptr, nullptr);
        if (present == order_at.load()) {
            static const int order_max = [] {
                const char* e = getenv("RX_D3D12_DRAW_ORDER_MAX");
                return e && *e ? atoi(e) : 3000;
            }();
            const int n = order_count.fetch_add(1);
            if (n < order_max)
                logf("d3d12: order %d: program %016llx prim %d %d %s x%d narrow %d; %u targets (%ux%u), color %#llx depth %#llx; "
                     "blend %d mask %#x depth-state %d",
                     n, (unsigned long long)p->key, a.prim, a.count, a.indexed ? "indices" : "vertices", a.instances,
                     program_uses_guest_warps(*p) ? 1 : 0, tg.nrt, tg.width, tg.height,
                     (unsigned long long)(tg.ct[0] ? tg.ct[0]->gpu : 0),
                     (unsigned long long)(tg.ds ? tg.ds->gpu : 0), (int)s.color.blend_en, (unsigned)s.chmask.mask,
                     tg.ds ? 1 : 0);
        }
    }
    // (RX_D3D12_LOG_PROGRAM_KEY=<program key, hex>: the first 20 draws of that program, with their geometry. Tells
    // whether a shader that needs 32-lane warps is drawn as a full-screen pass or as scene geometry.)
    static const char* const log_prog_key_env = getenv("RX_D3D12_LOG_PROGRAM_KEY");
    if (log_prog_key_env) {
        static const uint64_t want = strtoull(log_prog_key_env, nullptr, 16);
        static std::atomic<int> logged{0};
        if (want && p->key == want && logged.fetch_add(1) < 20) {
            uint64_t dsw = 0;
            std::memcpy(&dsw, &s.ds, std::min(sizeof dsw, sizeof s.ds));
            logf("d3d12: program draw: key %016llx prim %d, %d %s x%d, first %d; viewport %g,%g %gx%g", (unsigned long long)p->key,
                 a.prim, a.count, a.indexed ? "indices" : "vertices", a.instances, a.first, s.viewport[0][0],
                 s.viewport[0][1], s.viewport[0][2], s.viewport[0][3]);
            logf("d3d12: program draw:   targets %u, %ux%u, depth %d, blend %u, mask %#x, cull %u, depth-state %llx "
                 "zrange %g..%g poly-offset %u bias %g slope %g dfunc %u",
                 tg.nrt, tg.width, tg.height, tg.ds ? 1 : 0, (unsigned)s.color.blend_en, s.chmask.mask,
                 (unsigned)s.poly.cull, (unsigned long long)dsw, s.depth_near, s.depth_far,
                 (unsigned)s.poly.offset_en, s.poly_offset[1], s.poly_offset[0], (unsigned)s.ds.df);
            const Target* t0 = tg.ct[0];
            logf("d3d12: program draw:   rt0 fmt %d type %d depth %u uav %d layers %u; blend0 en %#x src %u dst %u "
                 "srcA %u dstA %u eq %u/%u logic %u; mask %#x",
                 t0 ? (int)t0->format : -1, t0 ? t0->d.target : -1, t0 ? t0->d.depth : 0, t0 ? (int)t0->uav : -1,
                 tg.ct_layers[0], (unsigned)s.color.blend_en, (unsigned)s.blend[0].src_rgb,
                 (unsigned)s.blend[0].dst_rgb, (unsigned)s.blend[0].src_a, (unsigned)s.blend[0].dst_a,
                 (unsigned)s.blend[0].eq_rgb, (unsigned)s.blend[0].eq_a, (unsigned)s.color.logic_op,
                 s.chmask.mask);
            logf("d3d12: program draw:   narrow %d, guest-warp use %d, stages %zu", narrow_wave(),
                 program_uses_guest_warps(*p) ? 1 : 0, p->stages.size());
            for (size_t k = 0; k < p->stages.size(); k++)
                logf("d3d12: program draw:   stage %zu subgroup vote %d lane %d shuffle %d mask %d", k,
                     p->stages[k].info.uses_subgroup_vote ? 1 : 0, p->stages[k].info.uses_subgroup_invocation_id ? 1 : 0,
                     p->stages[k].info.uses_subgroup_shuffles ? 1 : 0, p->stages[k].info.uses_subgroup_mask ? 1 : 0);
        }
    }
    static const char* const normal_guest_key = getenv("RX_D3D12_NORMAL_GUEST_KEY");
    const bool normal_guest = normal_guest_key && *normal_guest_key && hex_key_list_has(normal_guest_key, p->key);
    bool narrow_group = narrow_wave() && program_uses_guest_warps(*p) && !normal_guest;
    const bool auto_wave16 = narrow_wave() && wave16_renderer_selected();
    if (narrow_group) {
        static const char* const only = getenv("RX_D3D12_COMPUTE_ONLY");
        if (!auto_wave16 && (!only || strtoull(only, nullptr, 16) != p->key)) {
            static std::atomic<int> told{0};
            if (told++ < 8)
                logf("d3d12: draws: program %016llx left out: it needs the guest's 32-lane warps on a %u-lane host wave",
                     (unsigned long long)p->key, dev.caps.wave_min);
            return left(st_other, "a guest 32-lane warp stage needs the compute rasteriser");
        }
    }
    // (its translation's back half and its pipeline are made on the workers: a draw that may be left out meanwhile is. Asked
    // only then: most draws find both made)
    int may_skip = -1;
    const char* why_not = nullptr;
    const auto skippable = [&] {
        if (may_skip < 0) may_skip = may_leave_out(tg, *p, draws_a_part(a.count)) ? 1 : 0, why_not = wait_cause;
        wait_cause = may_skip ? nullptr : why_not;   // (the wait after this one)
        return may_skip == 1;
    };
    if (!program_made(*p)) {
        if (skippable()) return left_pending("its program is being translated");
        wait_cause = nullptr;
        program_wait_ahead(*p);
    }
    if (p->failed) return left(st_no_program, "its program does not translate");
    if (!colours && s.ds.dt && s.ds.dw && draw_depths.held(thing, presents_now()) && skippable())
        return left_pending("its colour draw is left out");
    // Re-evaluate after translation completes so st.wave16_safe is settled.
    narrow_group = narrow_wave() && program_uses_guest_warps(*p) && !normal_guest;
    // (RX_D3D12_MARKERS=3:<key>: the draw log's text of this program's draws alone, for its marks)
    std::string keyed;
    struct Keyed {
        bool on;
        ~Keyed() {
            if (on) dlog = nullptr;
        }
    } keyed_on{marks_key && !dlog && p->key == marks_key};
    if (keyed_on.on) dlog = &keyed;
    if (dlog) {
        char b[48];
        snprintf(b, sizeof b, " key %016llx;", (unsigned long long)p->key);
        *dlog += b;
        log_global_memory(*p);
    }
    D3D_PRIMITIVE_TOPOLOGY topology;
    int drawn_as = a.prim;
    if (!topology_of(a.prim, &topology, &drawn_as)) return left(st_other, "its primitive");
    const bool converted = prim_converted(a.prim, drawn_as);
    if (a.indirect && converted) return left(st_other, "an indirect draw of a primitive whose indices are made here");
    if (a.indirect && narrow_group) return left(st_other, "an indirect draw that needs the compute rasteriser");
    if (a.indirect && !draw_args_signature(*p, a.indexed)) return left(st_other, "the driver can't give an indirect draw its base vertex");
    const bool indexed = a.indexed || converted;
    // (the index buffer D3D12 reads: 16-bit for the game's 8- and 16-bit indices, 32-bit for its 32-bit ones and the made ones)
    const bool wide = converted || a.itype == 2;
    Fixed fx;
    fixed_state(s, drawn_as, strip_index(a, drawn_as), tg.rtv, tg.dsv, tg.samples, &fx);
    InputLayout il;
    input_layout(s, p->vertex_inputs, &il);
    if (dlog) {
        for (UINT i = 0; i < il.n; i++) {
            const D3D12_INPUT_ELEMENT_DESC& e = il.e[i];
            nvn_va_st at;
            std::memcpy(&at, &s.vattr[e.SemanticIndex & 15], sizeof at);
            char b[120];
            snprintf(b, sizeof b, " in%u fmt %#x -> DXGI %d slot %u +%u%s;", e.SemanticIndex, (unsigned)at.fmt, (int)e.Format,
                     e.InputSlot, e.AlignedByteOffset, e.InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA ? " instanced" : "");
            *dlog += b;
        }
    }
    Pipe* pipe = graphics_pipeline(*p, fx, il, tg.rtv, tg.nrt, tg.dsv, tg.samples);
    if (!pipe_made(*pipe)) {
        if (skippable() || !pipe_wait(*pipe)) return job_asked(pipe->job), left_pending("its pipeline is being made");
    }
    ID3D12PipelineState* pso = pipe->pso.get();
    if (!pso) return left(st_no_pipeline, "no pipeline");

    // what it takes from the rings: descriptors, and its indices and vertices unless the pools opened in place hold them as the
    // copies would have them (geometry_in_place): read where they are then
    const int64_t base = a.indexed ? a.base_vertex : a.first;   // (BaseVertexLocation, and the runtime data's first vertex)
    const uint32_t restart = s.restart && !converted ? s.restart_index : ~0u;
    D3D12_INDEX_BUFFER_VIEW ibv{};
    D3D12_VERTEX_BUFFER_VIEW vbv[16]{};
    GeometryPools pools;
    const int64_t sysmem_before = sysmem_reads;
    // (an indirect draw's may be anywhere in its pools, so what the GPU wrote goes back into them first)
    if (a.indirect && !live.v.empty())
        if (ID3D12GraphicsCommandList* l = cmd()) live_back_all(l);
    bool in_place = !converted && geometry_in_place(s, a, il.streams, restart, &ibv, vbv, &pools);
    if (a.indirect && !in_place) return left(st_other, "an indirect draw whose indices or vertices can't be read in place");
    thread_local std::vector<uint32_t> indices, made;   // (kept: a draw whose indices are read or made allocates nothing)
    indices.clear(), made.clear();
    const std::vector<uint32_t>& draw_indices = converted ? made : indices;
    uint32_t largest = 0, least = 0;
    const uint8_t* scanned = nullptr;   // (scan_indices': the game's indices as its buffer has them)
    // (copied, the streams per vertex are copied from the first vertex the draw reads, and the draw's base moves back by as
    // much: the vertex stage's index is SV_VertexID, which no base moves, plus the runtime data's first vertex, the base still.
    // In place, nothing moves)
    int64_t first_vertex = 0, last_vertex = 0;
    const auto read_geometry = [&]() -> const char* {   // (what the copies take; null: ready, else why the draw is left out)
        if (a.indexed && !converted) scan_indices(s, a, &scanned, &largest, &least);
        if (a.indexed && !scanned && !read_indices(s, a, indices, &largest, &least)) return "its indices";
        if (converted) {
            if (!a.indexed) {   // (the draw's vertices, from its first: BaseVertexLocation puts it back)
                indices.resize((size_t)a.count);
                for (int i = 0; i < a.count; i++) indices[(size_t)i] = (uint32_t)i;
                largest = (uint32_t)a.count - 1, least = 0;
            }
            convert(a.prim, indices, made);
            if (made.empty()) return "no indices made";
        }
        last_vertex = indexed ? base + (int64_t)largest : (int64_t)a.first + a.count - 1;
        first_vertex = std::clamp<int64_t>(indexed ? base + (int64_t)least : (int64_t)a.first, 0, std::max<int64_t>(last_vertex, 0));
        return nullptr;
    };
    if (!in_place)
        if (const char* why = read_geometry()) return left(st_other, why);
    Tables tables[2];
    const bool wrap_want = wrap_dispatch_want(*p) && wrap_buffers_ready();
    Tables wrap_ct;
    bool wrap_ct_ok = false;
    // (a storage buffer its atomics write runs on a home in VRAM, as a dispatch's: the copies made live for it are fresh until it
    // is drawn or left out, its every way out. RX_D3D12_NO_DRAW_BOUNCE=1: in place, in system memory across PCIe)
    static const bool no_draw_bounce = env_on("RX_D3D12_NO_DRAW_BOUNCE");
    struct DrawBounce {
        bool recorded = false;   // (the draw is on the list)
        explicit DrawBounce(const Program* p) { bounce_draw = p; }
        ~DrawBounce() { bounce_draw = nullptr, live_settle(recorded); }
    } draw_bounce(no_draw_bounce || !homes_on() ? nullptr : p);
    live_prepare(s, *p, a.indirect, plan.span());
    // (before the take, which then begins a list after these copies: copy_split)
    if (a.indirect && !draw_args_take(cmd(), a, plan)) return left(st_other, "its indirect arguments could not be copied");
    bool global = false;
    for (const Stage& st : p->stages) global |= st.info.uses_global_memory;
    // (whether it samples the level of its depth target it tests against, or a colour target at the level it draws into:
    // texture_srv says)
    draw_depth = depth_read_only_on() ? tg.ds : nullptr, draw_depth_level = tg.ds_level, draw_depth_sampled = false;
    colour_note(tg, fx.blend);
    bool taken = false;
    if (in_place) {
        taken = take_all(
            [&] {
                if (ID3D12GraphicsCommandList* l = cmd())
                    for (int i = 0; i < pools.n; i++) buffer_use(l, pools.r[i], kGeometryRead);
                if (wrap_want) wrap_ct_ok = stage_tables(s, p->compute_fragment, &wrap_ct) && wrap_view_fill(*p, wrap_ct);
                return program_tables(s, *p, tables);
            },
            global ? 2 : 1);
        if (taken && !pools.still_read()) {   // (its own views took a pool another way: its geometry copied after all)
            in_place = false;
            st_geo_given_up++;
            if (const char* why = a.indirect ? "an indirect draw that writes where its indices or vertices are" : read_geometry()) {
                draw_depth = nullptr, draw_colour.n = 0;
                return left(st_other, why);
            }
        }
    }
    if (!in_place)
        taken = take_all(
            [&] {
                if (indexed && !(scanned ? upload_scanned(scanned, wide ? 4 : 2, (uint64_t)a.count, restart, &ibv)
                                         : upload_indices(draw_indices, wide, restart, &ibv)))
                    return false;
                if (wrap_want) wrap_ct_ok = stage_tables(s, p->compute_fragment, &wrap_ct) && wrap_view_fill(*p, wrap_ct);
                return upload_vertices(s, il.streams, a, first_vertex, last_vertex, vbv) && program_tables(s, *p, tables);
            },
            global ? 2 : 1);
    if (taken) (in_place ? st_geo_in_place : st_geo_copied)++;
    const uint64_t index_count = scanned || in_place ? (uint64_t)a.count : (uint64_t)draw_indices.size();
    const bool depth_read = draw_depth && draw_depth_sampled;
    draw_depth = nullptr;
    const uint8_t unbound = colour_taken(p->key, tg);
    if (!taken) return left(st_other, "the rings (indices, vertices, views)");
    if (depth_read) {   // (bound read-only: a pipeline that writes neither depth nor stencil, made here the first time)
        Pipe* ro = read_only_depth_pipe(*p, fx, il, tg, pipe);
        if (!pipe_made(*ro) && (skippable() || !pipe_wait(*ro))) return job_asked(ro->job), left_pending("its pipeline is being made");
        if (!(pso = ro->pso.get())) return left(st_no_pipeline, "no pipeline");
    }
    // (its push block, whose answer picks the pipeline with RX_D3D12_GP_TABLE=4: S's for a draw that must search, made the first
    // time one does and waited for unless the draw may be left out, as T's)
    uint32_t push[kPushWords];
    const bool search = push_block(*p, tg.width, tg.height, push);
    if (search && gp_two(*p)) {
        if (p->search_failed) return left(st_no_program, "its search does not translate");
        if (!p->search.empty()) {
            Pipe* sp = graphics_pipeline(*p, fx, il, tg.rtv, tg.nrt, tg.dsv, tg.samples, true);
            if (depth_read) sp = read_only_depth_pipe(*p, fx, il, tg, sp, true);
            if (!pipe_made(*sp)) {
                if (skippable() || !pipe_wait(*sp)) return job_asked(sp->job), left_pending("its search's pipeline is being made");
            }
            if (!(pso = sp->pso.get())) return left(st_no_pipeline, "no pipeline");
            st_gp_searching++;
        }
    }

    int resolve_kind = compute_resolve_target_kind(tg, s);
    if (normal_guest) resolve_kind = 0;   // (diagnostic: draw this guest-warp program with the graphics path)
    // Diagnostic: read the game's depth for a kind-6 draw (as kinds 3..5 do) instead of
    // testing and writing the private depth copy. Tells whether a missing private scene depth
    // is what leaves extra geometry visible.
    static const bool kind6_read_game_depth = env_on("RX_D3D12_KIND6_READ_GAME_DEPTH");
    if (kind6_read_game_depth) {
        if (resolve_kind == 6) resolve_kind = 3;
        else if (resolve_kind == 7) resolve_kind = 4;
        else if (resolve_kind == 8) resolve_kind = 5;
    }
    // The depth-tested kinds read the depth target through the rasteriser's SRV and use a sampler
    // from the wrapped fragment's table; without one, the draw cannot take the compute path.
    if (resolve_kind >= 3) {
        static const char* const only = getenv("RX_D3D12_DEPTH_KEY");
        if (only && *only && strtoull(only, nullptr, 16) != p->key) resolve_kind = 0;
        static const char* const keys = getenv("RX_D3D12_DEPTH_KEYS");
        if (resolve_kind && keys && *keys && !hex_key_list_has(keys, p->key)) resolve_kind = 0;
        static const char* const skip = getenv("RX_D3D12_DEPTH_EXCLUDE");
        if (resolve_kind && skip && *skip && hex_key_list_has(skip, p->key)) resolve_kind = 0;
        static const char* const only_depth_gpu = getenv("RX_D3D12_ONLY_DEPTH_GPU");
        if (resolve_kind && only_depth_gpu && *only_depth_gpu &&
            (!tg.ds || strtoull(only_depth_gpu, nullptr, 16) != tg.ds->gpu))
            resolve_kind = 0;
        static const char* const only_color_gpu = getenv("RX_D3D12_ONLY_COLOR_GPU");
        if (resolve_kind && only_color_gpu && *only_color_gpu &&
            (!tg.ct[0] || strtoull(only_color_gpu, nullptr, 16) != tg.ct[0]->gpu))
            resolve_kind = 0;
        static const bool no_compute_blend = env_on("RX_D3D12_NO_COMPUTE_BLEND");
        if (no_compute_blend &&
            (resolve_kind == 4 || resolve_kind == 5 || resolve_kind == 7 || resolve_kind == 8))
            resolve_kind = 0;
    }
    static const bool log_depth_keys = env_on("RX_D3D12_LOG_DEPTH_KEYS");
    if (resolve_kind >= 3 && log_depth_keys) {
        static std::set<std::pair<uint64_t, int>> seen;
        if (seen.emplace(p->key, resolve_kind).second)
            logf("d3d12: compute depth draw: program %016llx kind %d prim %d as %d indexed %d count %u instances %u "
                 "target %ux%u depth %ux%u color %#llx depthgpu %#llx",
                 (unsigned long long)p->key, resolve_kind, a.prim, drawn_as, indexed ? 1 : 0, (unsigned)index_count, a.instances,
                 tg.width, tg.height, tg.ds ? tg.ds->d.width : 0,
                 tg.ds ? tg.ds->d.height : 0, (unsigned long long)(tg.ct[0] ? tg.ct[0]->gpu : 0),
                 (unsigned long long)(tg.ds ? tg.ds->gpu : 0));
    }
    Pipe* resolve_pe = resolve_pipeline_for(resolve_kind, is_compute_resolve_array(tg.ct[0]));
    const bool want_compute_only = !a.indirect && auto_wave16 && wrap_want && wrap_ct_ok && resolve_kind != 0 && resolve_pe;

    // the commands
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return left(st_other, "no command list");
    set_heaps(l);
    if (graphics_root_at != flushes) {
        graphics_root_use(l);
        graphics_root_at = flushes;
    }
    set_topology(l, topology);
    D3D12_VIEWPORT vp[16];
    DrawTargets own;
    if (want_compute_only) {
        if (bound_targets.list == flushes && (bound_targets.nrt || bound_targets.has_ds)) {
            l->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
            bound_targets.nrt = 0;
            bound_targets.has_ds = false;
            bound_targets.dsv = {0};
        }
        const uint32_t width = tg.width, height = tg.height;
        const float zn = std::clamp(s.depth_near, 0.0f, 1.0f), zf = std::clamp(s.depth_far, 0.0f, 1.0f);
        for (int i = 0; i < 16; i++) {
            float x = s.viewport[i][0], y = s.viewport[i][1], w = s.viewport[i][2], h = s.viewport[i][3];
            if (w == 0.0f && h == 0.0f) x = 0, y = 0, w = (float)width, h = (float)height;
            if (h < 0) y += h, h = -h;
            if (w < 0) x += w, w = -w;
            vp[i] = {x, y, std::max(w, 1.0f), std::max(h, 1.0f), zn, zf};
        }
    } else {
        set_pso(l, pso);
        bind_targets(l, s, bound_as(tg, unbound, &own), depth, vp, depth_read);
    }
    l->SetGraphicsRoot32BitConstants(0, kPushWords, push, 0);
    {
        dxil_spirv_vertex_runtime_data rt{};
        rt.first_vertex = (uint32_t)base;
        rt.base_instance = (uint32_t)a.base_instance;
        rt.is_indexed_draw = a.indexed;
        rt.draw_id = 0;
        rt.viewport_width = vp[0].Width;
        rt.viewport_height = vp[0].Height;
        uint32_t words[kRuntimeWords]{};
        static_assert(sizeof rt <= sizeof words, "the runtime data in its root constants");
        std::memcpy(words, &rt, sizeof rt);
        l->SetGraphicsRoot32BitConstants(1, kRuntimeWords, words, 0);
    }
    set_tables(l, false, *p, tables);
    for (int j = 0; j < 16; j++)
        if (il.streams >> j & 1) l->IASetVertexBuffers((UINT)j, 1, &vbv[j]);
    if (il.constant) {
        const D3D12_VERTEX_BUFFER_VIEW c{constants_buf->GetGPUVirtualAddress(), 48, 0};
        l->IASetVertexBuffers(kConstantSlot, 1, &c);
    }
    if (markers >= 2) {
        char m[96];
        snprintf(m, sizeof m, "draw: program %llu, key %016llx, %d %s x%d", (unsigned long long)s.prog.serial,
                 (unsigned long long)p->key, a.count, a.indexed ? "indices" : "vertices", a.instances);
        if (dlog)   // (the view ring's slots its stages' tables took, and the sampler heap's in use)
            for (size_t k = 0; k < p->stages.size() && k < 2; k++) {
                char b[160];
                snprintf(b, sizeof b, " stage %d tables: views %llu+%u/%u/%u of %llu, samplers %u+%u of heap %u;",
                         p->stages[k].nvn_stage, (unsigned long long)tables[k].first, tables[k].n[kCbv], tables[k].n[kSrv],
                         tables[k].n[kUav], (unsigned long long)views.size, tables[k].samplers, tables[k].n[kSampler],
                         (unsigned)samplers.heap);
                *dlog += b;
            }
        std::string detail;   // (and its targets, viewport and streams, which draw() logs of a logged draw in its own words)
        if (dlog && markers >= 3) {
            detail = *dlog;
            char b[200];
            for (UINT i = 0; i < tg.nrt; i++)
                if (tg.ct[i]) {
                    snprintf(b, sizeof b, " c%u %#llx DXGI %d %ux%u level %u;", i, (unsigned long long)tg.ct[i]->gpu, (int)tg.rtv[i],
                             tg.ct[i]->d.width, tg.ct[i]->d.height, tg.ct_level[i]);
                    detail += b;
                }
            if (tg.ds) {
                snprintf(b, sizeof b, " ds %#llx DXGI %d %ux%u level %u;", (unsigned long long)tg.ds->gpu, (int)tg.dsv,
                         tg.ds->d.width, tg.ds->d.height, tg.ds_level);
                detail += b;
            }
            snprintf(b, sizeof b, " drawn %ux%u; viewport %g,%g %gx%g; scissor %d,%d %dx%d;", tg.width, tg.height, vp[0].TopLeftX,
                     vp[0].TopLeftY, vp[0].Width, vp[0].Height, s.scissor[0], s.scissor[1], s.scissor[2], s.scissor[3]);
            detail += b;
            if (in_place)
                snprintf(b, sizeof b, " indices %zu (%u bytes, %s); geometry in place, base vertex %lld;", (size_t)index_count,
                         ibv.SizeInBytes, wide ? "32-bit" : "16-bit", (long long)base);
            else
                snprintf(b, sizeof b, " indices %zu (%u bytes, %s); vertices %lld..%lld, base vertex %lld (D3D's %lld);",
                         (size_t)index_count, ibv.SizeInBytes, wide ? "32-bit" : "16-bit", (long long)first_vertex,
                         (long long)last_vertex, (long long)base, (long long)(base - first_vertex));
            detail += b;
            for (int j = 0; j < 16; j++)
                if (il.streams >> j & 1) {
                    snprintf(b, sizeof b, " vb%d %u bytes stride %u;", j, vbv[j].SizeInBytes, vbv[j].StrideInBytes);
                    detail += b;
                }
        }
        diag_mark(m, detail.empty() ? nullptr : &detail);
    }
    // (RX_D3D12_BLOCKS on a draw's program: its counts from before the logged frame's first draw of it to after its last)
    const bool count_blocks = dlog && blocks_buf.get() && p->key == blocks_key();
    if (count_blocks && !blocks_copied) blocks_copy(l, 0);
    draw_bounce.recorded = true;
    if (indexed) l->IASetIndexBuffer(&ibv);
    bool so_want_now = !a.indirect && so_capture_want(*p);
    const auto capture_so = [&] {
        SoCaptureDraw sc{l,
                         p,
                         pso,
                         &il,
                         &fx,
                         &tg,
                         indexed,
                         indexed ? (UINT)index_count : (UINT)a.count,
                         (UINT)a.instances,
                         indexed ? (UINT)0u : (UINT)(a.first - first_vertex),
                         indexed ? (UINT)(base - first_vertex) : 0u,
                         (UINT)a.base_instance,
                         !want_compute_only};
        return so_capture_draw(sc);
    };
    const bool geom_ready = so_geometry_ready_for(p->key);
    static const char* const compute_only_env = getenv("RX_D3D12_COMPUTE_ONLY");
    static const bool so_full_env = env_on("RX_D3D12_SO_FULL");
    bool compute_only = false;
    if (compute_only_env && !a.indirect) {
        compute_only = strtoull(compute_only_env, nullptr, 16) == p->key && (so_want_now || geom_ready || so_pending_key == p->key) &&
                       wrap_want && wrap_ct_ok &&
                       so_full_env && resolve_kind != 0 && resolve_pe;
        static std::atomic<int> told{0};
        if (!compute_only && strtoull(compute_only_env, nullptr, 16) == p->key && told++ < 4) {
            const Target* t = tg.ct[0];
            logf("d3d12: compute-only not taken: key %016llx, geometry %d/%d, wrap %d/%d, full %d, target-ok %d, pipeline %d; "
                 "target %p uav %d fmt %d type %d depth %u levels %u, samples %u depthflag %d blend %#x mask %#x logic %u, "
                 "view %u..%u level %u; rtv count %u depth %d samples %d",
                 (unsigned long long)p->key, so_want_now ? 1 : 0, geom_ready ? 1 : 0, wrap_want ? 1 : 0,
                 wrap_ct_ok ? 1 : 0, so_full_env ? 1 : 0, resolve_kind != 0 ? 1 : 0,
                 resolve_pe ? 1 : 0, (const void*)t, t ? (int)t->uav : -1, t ? (int)t->format : -1,
                 t ? t->d.target : -1, t ? t->d.depth : 0, t ? t->levels : 0, t ? t->d.samples : 0, t ? (int)t->depth : -1,
                 (unsigned)s.color.blend_en, (unsigned)s.chmask.mask, (unsigned)s.color.logic_op, tg.ct_layer[0], tg.ct_layers[0],
                 tg.ct_level[0], tg.nrt, tg.ds ? 1 : 0, tg.samples);
        }
    }
    if (want_compute_only) {
        // The geometry of a draw is the draw's, not the program's: the same program can draw
        // different vertex buffers and counts. Capture it for this draw, after the graphics state
        // is bound, and read it directly from the shared geometry slot before the compute passes run.
        if (capture_so()) compute_only = true, so_want_now = false;
        else {
            set_pso(l, pso);
            bind_targets(l, s, bound_as(tg, unbound, &own), depth, vp, depth_read);
        }
    }
    static const bool log_compute_path = env_on("RX_D3D12_LOG_COMPUTE_PATH");
    if (compute_only && log_compute_path) {
        static std::set<uint64_t> compute_seen;
        if (compute_seen.insert(p->key).second)
            logf("d3d12: compute path: program %016llx kind %d, color %#llx depth %#llx, target %ux%u",
                 (unsigned long long)p->key, resolve_kind,
                 (unsigned long long)(tg.ct[0] ? tg.ct[0]->gpu : 0),
                 (unsigned long long)(tg.ds ? tg.ds->gpu : 0), tg.width, tg.height);
    }
    if (narrow_group && !compute_only) {
        static const bool log_leftout = env_on("RX_D3D12_LOG_LEFTOUT");
        if (log_leftout) {
            static std::mutex mu;
            static std::set<uint64_t> seen;
            bool first = false;
            {
                std::lock_guard<std::mutex> g(mu);
                first = seen.insert(p->key).second;
            }
            if (first) {
                const Target* t = tg.ct[0];
                logf("d3d12: left out: program %016llx target fmt %d type %d depth %u uav %d levels %u, rtv %u depth %d "
                     "samples %d, blend %#x (%u %u %u %u) mask %#x logic %u, depth test %u write %u func %u stencil %u; "
                     "ct_lvl=%u ct_lyr=%u/%u ds_type=%d ds_lvl=%u/%u ds_d=%u; wrap %d/%d, kind %d",
                     (unsigned long long)p->key, t ? (int)t->format : -1, t ? t->d.target : -1, t ? t->d.depth : 0,
                     t ? (int)t->uav : -1, t ? t->levels : 0, tg.nrt, tg.ds ? 1 : 0, tg.samples,
                     (unsigned)s.color.blend_en, (unsigned)s.blend[0].src_rgb, (unsigned)s.blend[0].dst_rgb,
                     (unsigned)s.blend[0].src_a, (unsigned)s.blend[0].dst_a, (unsigned)s.chmask.mask,
                     (unsigned)s.color.logic_op, (unsigned)s.ds.dt, (unsigned)s.ds.dw, (unsigned)s.ds.df,
                     (unsigned)s.ds.st,
                     tg.ct_level[0], tg.ct_layer[0], tg.ct_layers[0],
                     tg.ds ? tg.ds->d.target : -1, tg.ds_level, tg.ds ? tg.ds->levels : 0, tg.ds ? tg.ds->d.depth : 0,
                     wrap_want ? 1 : 0, wrap_ct_ok ? 1 : 0, resolve_kind);
            }
        }
        static std::atomic<int> told{0};
        if (told++ < 8)
            logf("d3d12: draws: program %016llx left out: its compute path is not ready on a %u-lane host wave",
                 (unsigned long long)p->key, dev.caps.wave_min);
        return left(st_other, "a guest 32-lane warp stage needs the compute rasteriser");
    }
    if (compute_only && !want_compute_only) {
        // The compute passes use the colour target as a UAV and (for the depth-tested kinds) the depth
        // target as an SRV. Leave the render/depth views unbound and make the next draw bind them again.
        l->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        bound_targets.list = ~0ull;
    }
    if (!compute_only) {
        if (tg.ds && s.ds.dw) depth_write_seq[tg.ds]++;
        // (the game's occlusion query, if it asks about this draw: d3d_occlusion.cpp. None when a stream or an input of it reads
        // nothing: it is not where the game has it, and its count would hide what it stands for)
        bool streams_there = !il.constant;
        for (int j = 0; j < 16; j++) streams_there &= !(il.streams >> j & 1) || vbv[j].BufferLocation;
        const bool query = streams_there && occ_draw_begin(l);
        if (a.indirect)
            draw_args_issue(l, a, plan, *p);
        else if (indexed)
            l->DrawIndexedInstanced((UINT)index_count, (UINT)a.instances, 0, (INT)(base - first_vertex), (UINT)a.base_instance);
        else
            l->DrawInstanced((UINT)a.count, (UINT)a.instances, (UINT)(a.first - first_vertex), (UINT)a.base_instance);
        if (query) occ_draw_end(l);
    }
    if (so_want_now) {
        capture_so();
    }
    // (the wrapped fragment's dispatch belongs to the compute path; a draw taken by the
    // graphics path (normal_guest, unsupported target) must not run it as well)
    if (compute_only && wrap_want && wrap_ct_ok) {
        Target* wrap_depth = resolve_kind >= 3 ? tg.ds : nullptr;
        static const bool no_compute_depth_test = env_on("RX_D3D12_NO_COMPUTE_DEPTH_TEST");
        static const bool one_tri = env_on("RX_D3D12_DEPTH_ONE_TRI");
        static const bool per_triangle_env = env_on("RX_D3D12_DEPTH_PER_TRIANGLE");
        static const bool use_peel = env_on("RX_D3D12_COMPUTE_PEEL");
        const bool wrap_depth_test = wrap_depth && s.ds.dt && !no_compute_depth_test;
        const bool wrap_depth_write =
            wrap_depth && (resolve_kind == 6 || resolve_kind == 7 || resolve_kind == 8) && s.ds.dw && s.ds.dt;
        const float wrap_depth_near = std::clamp(s.depth_near, 0.0f, 1.0f);
        const float wrap_depth_far = std::clamp(s.depth_far, 0.0f, 1.0f);
        const bool blended =
            (resolve_kind == 2 || resolve_kind == 4 || resolve_kind == 5 || resolve_kind == 7 || resolve_kind == 8);
        const bool per_triangle =
            compute_only &&
            ((blended && !use_peel) || ((one_tri || per_triangle_env) && (blended || resolve_kind == 3 || resolve_kind == 6)));
        const DrawTargets* resolve_tg_ptr = compute_only ? &tg : nullptr;
        const int resolve_kind_out = compute_only ? resolve_kind : 0;
        if (per_triangle) {
            const uint32_t tri_cap = resolve_kind >= 3 && one_tri ? 1u : kWrapMaxTriangles;
            const uint32_t avail_tris = so_geometry_count_for(p->key) / 3u;
            if (avail_tris > tri_cap) {
                static std::atomic<int> told{0};
                if (told++ < 16)
                    logf("d3d12: wrapped fragment %016llx: per-triangle kind %d truncated (%u > %u tris)",
                         (unsigned long long)p->key, resolve_kind, avail_tris, tri_cap);
            }
            const uint32_t tri_count = std::min<uint32_t>(avail_tris, tri_cap);
            for (uint32_t t = 0; t < tri_count; t++) {
                dispatch_wrapped_fragment(l, *p, wrap_ct, push, vp[0], (int)t,
                                          fx.raster.FrontCounterClockwise != FALSE, (uint32_t)fx.raster.CullMode,
                                          wrap_depth, wrap_depth_test, wrap_depth_write, fx.depth.DepthFunc,
                                          wrap_depth_near, wrap_depth_far, 0u, resolve_tg_ptr, resolve_kind_out);
            }
        } else {
            const int tri_arg = compute_only ? (blended ? -3 : ((resolve_kind == 3 || resolve_kind == 6) ? -2 : -1)) : -1;
            if (tri_arg == -2 || tri_arg == -3) {
                const uint32_t total_tris = so_geometry_count_for(p->key) / 3u;
                for (uint32_t tri_start = 0; tri_start < total_tris; tri_start += kWrapMaxTriangles) {
                    dispatch_wrapped_fragment(l, *p, wrap_ct, push, vp[0], tri_arg,
                                              fx.raster.FrontCounterClockwise != FALSE, (uint32_t)fx.raster.CullMode,
                                              wrap_depth, wrap_depth_test, wrap_depth_write, fx.depth.DepthFunc,
                                              wrap_depth_near, wrap_depth_far, tri_start, resolve_tg_ptr, resolve_kind_out);
                }
            } else {
                dispatch_wrapped_fragment(l, *p, wrap_ct, push, vp[0], tri_arg, fx.raster.FrontCounterClockwise != FALSE,
                                          (uint32_t)fx.raster.CullMode, wrap_depth, wrap_depth_test, wrap_depth_write,
                                          fx.depth.DepthFunc, wrap_depth_near, wrap_depth_far, 0u, resolve_tg_ptr,
                                          resolve_kind_out);
            }
        }
    } else if (compute_only) {
        dispatch_compute_resolve(l, *p, tg, vp[0], resolve_kind);
    }
    diag_draw_done(l, p->key, !in_place, sysmem_reads - sysmem_before);   // (RX_D3D12_GPU_TIMES=<presents>,draws)
    serial_barrier(l);
    if (count_blocks) blocks_copy(l, 1), blocks_copied = true, blocks_number = logged_draws;
    st_drawn++;
    // (what moves by itself, for the upscaler: d3d_temporal.cpp draws its own motion)
    if (temporal_on && a.indexed && !a.indirect && a.prim == NVN_DRAW_PRIMITIVE_TRIANGLES && a.instances == 1 && tg.nrt && tg.ct[0] && tg.ds && !tg.ds_level)
        temporal_note_actor(s, a, tg.rtv[0], tg.width, tg.height, tg.ds);
    return ends.drawn = true;
}

bool draw(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a) {
    if (!logging_now()) {
        if (markers < 3 || marks_key) return draw_one(s, color, depth, a);   // (3:<key>: draw_one takes that program's text)
        std::string tex;   // (RX_D3D12_MARKERS=3: what the draw log says of it goes in its mark, for a removed device's report)
        dlog = &tex, left_why = nullptr;
        const bool ok = draw_one(s, color, depth, a);
        dlog = nullptr;
        return ok;
    }
    std::string tex;
    dlog = &tex, left_why = nullptr;
    const bool ok = draw_one(s, color, depth, a);
    dlog = nullptr;
    char line[3000];
    // (the outcome first: the host cuts a line at about a kilobyte, and log_long logs a longer one in pieces)
    int n = snprintf(line, sizeof line, "d3d12: draw %d: %s; program %llu, prim %d, %d %s x%d;", logged_draws++,
                     ok ? "drawn" : left_why ? left_why : "left out", (unsigned long long)s.prog.serial, a.prim, a.count,
                     a.indexed ? "indices" : "vertices", a.instances);
    for (int i = 0; i < 8 && n < (int)sizeof line - 200; i++)
        if (color[i].t)
            n += snprintf(line + n, sizeof line - n, " c%d %#llx DXGI %d %ux%u;", i, (unsigned long long)color[i].t->gpu,
                          (int)color[i].format, color[i].t->d.width, color[i].t->d.height);
    if (depth.t)
        n += snprintf(line + n, sizeof line - n, " ds %#llx DXGI %d %ux%u;", (unsigned long long)depth.t->gpu, (int)depth.format,
                      depth.t->d.width, depth.t->d.height);
    uint64_t dsw = 0;
    std::memcpy(&dsw, &s.ds, std::min(sizeof dsw, sizeof s.ds));
    n += snprintf(line + n, sizeof line - n,
                  " viewport %g,%g %gx%g; scissor %d,%d %dx%d; blend %#x (%u %u %u %u), mask %#x; cull %u front %u; depth %llx;",
                  s.viewport[0][0], s.viewport[0][1], s.viewport[0][2], s.viewport[0][3], s.scissor[0], s.scissor[1], s.scissor[2],
                  s.scissor[3], (unsigned)s.color.blend_en, (unsigned)s.blend[0].src_rgb, (unsigned)s.blend[0].dst_rgb,
                  (unsigned)s.blend[0].src_a, (unsigned)s.blend[0].dst_a, s.chmask.mask, (unsigned)s.poly.cull,
                  (unsigned)s.poly.front, (unsigned long long)(dsw & 0xFFFFFF));
    log_long(std::string(line, (size_t)std::clamp(n, 0, (int)sizeof line - 1)) + tex);
    return ok;
}

namespace {
// ---------------------------------------------------------------- the upscale stand-in

// (gpu/vk/vk_draw.cpp upscale_stub and movie_upscale) The game's movie upscaler is a network of compute passes over storage buffer
// feature maps whose matrix multiplies do not translate here (DXIL has no cooperative matrices, and the Vulkan back end's
// expansion of them needs waves of 32); its last pass writes the output image the frame is drawn over, black when it is left
// out. A compute pass that does not run here and writes a storage image larger than the largest colour texture it samples (and
// does not also write) is replaced by a linear upscale of that texture into the image (shaders/movie_upscale.comp): the frame at
// its size, without the network's detail. RX_D3D12_NO_UPSCALE_STUB=1: left out
//
// Two of them, by the output's format: an RGBA8 one (the movie's network) takes a linear upscale (shaders/movie_upscale.comp);
// an R11G11B10F one (the gameplay networks, whose input the pass before them stores as RGB9E5: the square root of the scene's
// colour, their perceptual encoding) takes the Vulkan back end's gameplay stand-in (shaders/taau_upscale.comp: FXAA on the
// input, squared back), without its bound by the last frame (its history image is the output). That one also takes the
// network's full-size pass at Resolution 100 %, whose input is the output's size
struct Stub {
    const char* name;
    const uint32_t* spv;
    size_t words;
    uint32_t uavs;   // (its images: the output, and the gameplay one's history)
    Program p;
    Ref<ID3D12PipelineState> pso;
    bool tried = false;
    bool told = false;
};
Stub stub_movie{"the movie upscale stand-in", MOVIE_UPSCALE_COMP_SPV, sizeof MOVIE_UPSCALE_COMP_SPV / 4, 1};
Stub stub_gameplay{"the gameplay upscale stand-in", TAAU_UPSCALE_COMP_SPV, sizeof TAAU_UPSCALE_COMP_SPV / 4, 2};

const Program* stub_program(Stub& stub) {
    if (stub.tried) return stub.pso ? &stub.p : nullptr;
    stub.tried = true;
    std::string why;
    if (!builtin_program(stub.spv, stub.words, stub.p, why)) {
        logf("d3d12: %s does not translate: %s", stub.name, why.c_str());
        return nullptr;
    }
    const Stage& st = stub.p.stages[0];
    if (st.count[kCbv] || st.count[kSrv] != 1 || st.count[kUav] != stub.uavs || st.count[kSampler] != 1) {
        logf("d3d12: %s's registers are not one texture, %u images and one sampler (%u, %u, %u, %u)", stub.name, stub.uavs,
             st.count[kCbv], st.count[kSrv], st.count[kUav], st.count[kSampler]);
        return nullptr;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_compute.get();
    d.CS = {st.dxil.data(), st.dxil.size()};
    if (!device_ok(dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(stub.pso.put())), "CreateComputePipelineState (an upscale "
                                                                                          "stand-in)")) {
        debug_messages();
        return nullptr;
    }
    return &stub.p;
}

bool upscale_stub(const State& s) {
    static const bool off = env_on("RX_D3D12_NO_UPSCALE_STUB");
    temporal_follow();   // (the Upscaler row, as it is now: XeSS on or off from this pass on)
    if (off && !temporal_on) return false;   // (XeSS draws without the stand-in: below)
    if (order_at.load() >= 0) {
        int64_t present = 0;
        frame_info(&present, nullptr, nullptr, nullptr);
        if (present == order_at.load()) {
            static const int order_max = [] {
                const char* e = getenv("RX_D3D12_DRAW_ORDER_MAX");
                return e && *e ? atoi(e) : 3000;
            }();
            const int n = order_count.fetch_add(1);
            if (n < order_max)
                logf("d3d12: order %d: upscale stand-in program %llu", n, (unsigned long long)s.prog.serial);
        }
    }
    uint32_t ntex_slots = 0, nimg_slots = 0;   // (the program's own slots: later ones hold other passes' bindings)
    cs_slot_counts(s, &ntex_slots, &nimg_slots);
    ntex_slots = std::min(ntex_slots, 128u), nimg_slots = std::min(nimg_slots, 32u);
    struct Bound {
        nvn_tex t{};
        nvn_view v{};
        bool has_view = false;
        uint64_t area = 0;
    } in, out;
    uint64_t img_gpu[32]{}, tex_gpu[128]{};
    int nimg = 0, ntex = 0;
    std::string seen;   // (what it binds, for the line that says why it was not stood in for)
    const auto decline = [&](const char* why) {
        static std::unordered_set<uint64_t> told;   // (once a program)
        if (told.size() < 64 && told.insert(s.prog.serial).second)
            logf("d3d12: program %llu (does not translate) is not stood in for: %s (%u texture and %u image slots;%s)",
                 (unsigned long long)s.prog.serial, why, ntex_slots, nimg_slots, seen.c_str());
        return false;
    };
    for (uint32_t i = 0; i < ntex_slots; i++) {   // (what the pass samples: an image it also samples is an input, not the output)
        Bound b;
        if (s.tex[5][i] && texture_of((int)(s.tex[5][i] & 0xFFFFF), &b.t, &b.v, &b.has_view)) {
            tex_gpu[ntex++] = b.t.gpu;
            char x[96];
            snprintf(x, sizeof x, " tex %#llx %ux%ux%u fmt %#x;", (unsigned long long)b.t.gpu, b.t.d.width, b.t.d.height, b.t.d.depth,
                     (unsigned)b.t.d.format);
            seen += x;
        }
    }
    for (uint32_t i = 0; i < nimg_slots; i++) {
        Bound b;
        if (!s.img[5][i] || !texture_of((int)(s.img[5][i] & 0xFFFFF), &b.t, &b.v, &b.has_view)) continue;
        img_gpu[nimg++] = b.t.gpu;
        char x[96];
        snprintf(x, sizeof x, " img %#llx %ux%ux%u fmt %#x;", (unsigned long long)b.t.gpu, b.t.d.width, b.t.d.height, b.t.d.depth,
                 (unsigned)b.t.d.format);
        seen += x;
        if (std::find(tex_gpu, tex_gpu + ntex, b.t.gpu) != tex_gpu + ntex) continue;
        b.area = (uint64_t)b.t.d.width * b.t.d.height;
        if (b.t.d.depth <= 1 && b.area > out.area) out = b;
    }
    if (!out.area) return decline("no image it writes and does not sample");
    for (uint32_t i = 0; i < ntex_slots; i++) {
        Bound b;
        if (!s.tex[5][i] || !texture_of((int)(s.tex[5][i] & 0xFFFFF), &b.t, &b.v, &b.has_view)) continue;
        if (b.t.d.depth > 1 || b.t.d.target != out.t.d.target) continue;
        if (std::find(img_gpu, img_gpu + nimg, b.t.gpu) != img_gpu + nimg) continue;   // (the network's own buffers)
        b.area = (uint64_t)b.t.d.width * b.t.d.height;
        if (b.area > in.area) in = b;
    }
    // (an output no larger than its input is no upscale, except the gameplay network's: at Resolution 100 % its full-size pass
    // reads the 3D (RGB9E5) at the output's own size and writes the picture (R11G11B10F). Turned away, nothing wrote the
    // picture: the 3D was black under the HUD at 100 %, and only there. The Vulkan back end's takes it by the network's key,
    // gpu/vk/vk_draw.cpp gameplay_network; this one by its formats)
    const bool gameplay = out.t.d.format == NVN_FORMAT_R11G11B10F;
    const bool full_size = gameplay && in.t.d.format == NVN_FORMAT_RGB9E5F;
    if (!in.area || out.area < in.area || (out.area == in.area && !full_size))
        return decline("no smaller colour texture it samples");
    static std::map<uint64_t, bool> target_told;
    if (target_told.emplace((uint64_t)s.prog.serial, true).second) {
        logf("d3d12: upscale stub targets: in %#llx %ux%u fmt %d; out %#llx %ux%u fmt %d",
             (unsigned long long)in.t.gpu, in.t.d.width, in.t.d.height, (int)in.t.d.format,
             (unsigned long long)out.t.gpu, out.t.d.width, out.t.d.height, (int)out.t.d.format);
    }
    // (the gameplay upscale drawn by Intel XeSS when it is asked for and has this frame's scene: d3d_temporal.cpp. Else, or when
    // it cannot this frame, the stand-in)
    const nvn_view* const in_view = in.has_view ? &in.v : nullptr;
    const nvn_view* const out_view = out.has_view ? &out.v : nullptr;
    // (what the mods draw in the world goes on the picture, whichever draws it: taken before XeSS or FSR takes the scene)
    const WorldScene scene = gameplay && world_on ? temporal_world_scene(in.t, out.t) : WorldScene{};
    if (gameplay) effects_scene(in.t, in_view);   // (the mods' screen effects at beforeUpscale, whichever upscaler reads it then)
    if (gameplay && temporal_on && temporal_upscale(s.prog.serial, in.t, in_view, out.t, out_view)) {
        world_draw(out.t, out_view, scene, true);
        sharpen_upscale(out.t, out_view);
        picture_watch_scene(in.t, out.t);
        effects_screen(out.t, out_view, true);
        framegen_scene(out.t);
        return true;
    }
    if (off) return false;
    // (a fixed Render resolution of 50 to 67 %: AMD's edge-following upscale, as on Vulkan; the stand-in's FXAA and stretch at the others)
    static const bool easu = !getenv("RX_VK_FIXED_SHARE_EASU") || env_on("RX_VK_FIXED_SHARE_EASU");
    if (easu && gameplay && !temporal_stretch()) {
        diag_dispatch("the edge-following upscale for program", s.prog.serial);
        if (easu_upscale(in.t, in_view, out.t, out_view)) {
            world_draw(out.t, out_view, scene, false);
            sharpen_upscale(out.t, out_view);
            picture_watch_scene(in.t, out.t);
            effects_screen(out.t, out_view, false);
            if (framegen_still()) framegen_scene(out.t);
            if (mkwvk::upscale_route::wanted_fast() && mkwvk::upscale_route::wanted()) {
                namespace ur = mkwvk::upscale_route;
                ur::publish({ur::Route::StandIn, mkwvk::upscaler_rows::GAME, false, in.t.d.width, in.t.d.height, out.t.d.width, out.t.d.height});
            }
            return true;
        }
    }
    Stub& stub = gameplay ? stub_gameplay : stub_movie;
    const Program* p = stub_program(stub);
    if (!p) return false;
    Tables t;
    const bool taken = take_all([&] {
        t = Tables{};
        t.n[kSrv] = t.n[kSampler] = 1;
        t.n[kUav] = stub.uavs;
        t.first = views.alloc(1 + stub.uavs, 1);
        if (t.first == kNone) return false;
        if (!texture_srv(&in.t, in.has_view ? &in.v : nullptr, D3D12_SRV_DIMENSION_TEXTURE2D, view_at(t.first))) return false;
        // (the movie's rgba8 image: the output's of the RGBA8 family, sRGB written as UNORM; the gameplay one's r11f_g11f_b10f)
        ImageUse u;
        u.as = gameplay ? DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        u.written = true;
        for (uint32_t k = 0; k < stub.uavs; k++)   // (the gameplay one's history: the output itself, stored the same)
            if (!texture_uav(&out.t, out.has_view ? &out.v : nullptr, u, view_at(t.first + 1 + k))) return false;
        D3D12_SAMPLER_DESC sd = default_sampler();
        sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sd.MaxLOD = 0.25f;
        t.samplers = sampler_table(&sd, 1);
        return true;
    });
    if (!taken) return decline("its views: the texture or the image was refused");
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    diag_dispatch("the upscale stand-in for program", s.prog.serial);
    set_heaps(l);
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    set_pso(l, stub.pso.get());
    const uint32_t w = std::max(1u, out.t.d.width), h = std::max(1u, out.t.d.height);
    // (pc.size; the gameplay one's pc.valid: FXAA, no history; at the Upscaler row's Off none, a plain linear stretch, as the
    // Vulkan back end's temporal_off draws it)
    const bool stretch = gameplay && temporal_stretch();
    uint32_t push[kPushWords]{w, h, gameplay && !stretch ? 2u : 0u};
    l->SetComputeRoot32BitConstants(0, kPushWords, push, 0);
    if (gameplay) {   // (the row's choice between the two, as it changes)
        static int drawn_as = -1;
        if (drawn_as != (stretch ? 1 : 0)) {
            if (drawn_as >= 0 || stretch)
                logf("d3d12: the gameplay upscale: %s from now on (the Upscaler row)",
                     stretch ? "a plain linear stretch (Off)" : "the stand-in's edge smoothing (the game's own)");
            drawn_as = stretch ? 1 : 0;
        }
    }
    const uint32_t gx = (w + 7) / 8, gy = (h + 7) / 8;
    {
        dxil_spirv_compute_runtime_data rt{};
        rt.group_count_x = gx, rt.group_count_y = gy, rt.group_count_z = 1;
        uint32_t words[kRuntimeWords]{};
        std::memcpy(words, &rt, sizeof rt);
        l->SetComputeRoot32BitConstants(1, kRuntimeWords, words, 0);
    }
    set_tables(l, true, *p, &t);
    const CrumbFor crumb("the upscale stand-in", 0);
    l->Dispatch(gx, gy, 1);
    D3D12_RESOURCE_BARRIER b{};   // (its stores before what reads the image next)
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    l->ResourceBarrier(1, &b);
    if (gameplay && mkwvk::upscale_route::wanted_fast() && mkwvk::upscale_route::wanted()) {   // (the FPS counter's render lines)
        namespace ur = mkwvk::upscale_route;
        ur::publish({stretch ? ur::Route::Stretch : ur::Route::StandIn, mkwvk::upscaler_rows::GAME, !stretch, in.t.d.width,
                     in.t.d.height, w, h});
    }
    if (!stub.told) {
        stub.told = true;
        logf("d3d12: a compute pass that does not run here (program %llu, an upscale network) is %s: %ux%u to %ux%u",
             (unsigned long long)s.prog.serial, stub.name, in.t.d.width, in.t.d.height, w, h);
    }
    if (gameplay)
        world_draw(out.t, out_view, scene, false), sharpen_upscale(out.t, out_view), picture_watch_scene(in.t, out.t), effects_screen(out.t, out_view, false);
    return true;
}
}  // namespace

// ---------------------------------------------------------------- the back end's own compute passes (d3d_internal.h)

struct BuiltinPass {
    std::string name;
    Program p;
    Ref<ID3D12PipelineState> pso;
    uint32_t srvs = 0, uavs = 0, cbvs = 0, samplers = 0;
};

/// b's shader translated and its pipeline made, on any thread once roots_ready. false: it does not, or its registers are others
/// SPIR-V without its NonWritable decorations: Mesa makes a read-only storage buffer an SRV, and the back end's programs
/// take every storage buffer as a UAV (rebind). The ASTC decoder's blocks are a readonly buffer in its GLSL,
/// and frame generation's counters in one of its passes
static std::vector<uint32_t> without_non_writable(const uint32_t* spirv, size_t words) {
    enum : uint32_t { OpDecorate = 71, OpMemberDecorate = 72, NonWritable = 24 };
    if (words < 5) return {};
    std::vector<uint32_t> w(spirv, spirv + 5);
    for (size_t i = 5; i < words;) {
        const uint32_t n = spirv[i] >> 16, op = spirv[i] & 0xFFFF;
        if (!n || i + n > words) return {};
        const bool drop = (op == OpDecorate && n >= 3 && spirv[i + 2] == NonWritable) ||
                          (op == OpMemberDecorate && n >= 4 && spirv[i + 3] == NonWritable);
        if (!drop) w.insert(w.end(), spirv + i, spirv + i + n);
        i += n;
    }
    return w;
}

static bool builtin_build(BuiltinPass& b, const uint32_t* spv, size_t words) {
    std::string why;
    const std::vector<uint32_t> code = without_non_writable(spv, words);
    if (!builtin_program(code.data(), code.size(), b.p, why)) {
        logf("d3d12: %s does not translate: %s", b.name.c_str(), why.c_str());
        return false;
    }
    const Stage& st = b.p.stages[0];
    if (st.count[kCbv] != b.cbvs || st.count[kSrv] != b.srvs || st.count[kUav] != b.uavs || st.count[kSampler] != b.samplers) {
        logf("d3d12: %s's registers are not %u constant buffers, %u textures, %u images and %u samplers (%u, %u, %u, %u)", b.name.c_str(),
             b.cbvs, b.srvs, b.uavs, b.samplers, st.count[kCbv], st.count[kSrv], st.count[kUav], st.count[kSampler]);
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_compute.get();
    d.CS = {st.dxil.data(), st.dxil.size()};
    // (a console's driver can take minutes over a shader, or stop in it: the stall's lines name the one it is in)
    const Waiting in(b.name.c_str());
    const int64_t at = work_clock();
    if (!device_ok(dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(b.pso.put())), "CreateComputePipelineState (a pass of "
                                                                                       "the back end's own)")) {
        logf("d3d12: %s (%zu KB of DXIL) was not made", b.name.c_str(), st.dxil.size() >> 10);
        debug_messages();
        return false;
    }
    if (const int64_t took = work_clock() - at; took > 1'000'000'000 || env_on("RX_D3D12_PASS_SYNC"))
        logf("d3d12: %s took %.1f s to make (%zu KB of DXIL)", b.name.c_str(), (double)took / 1e9, st.dxil.size() >> 10);
    return true;
}

BuiltinPass* builtin_make(const char* name, const uint32_t* spv, size_t words, uint32_t cbvs, uint32_t srvs, uint32_t uavs,
                          uint32_t samplers) {
    if (!roots_ready()) return nullptr;
    auto b = std::make_unique<BuiltinPass>();
    b->name = name, b->cbvs = cbvs, b->srvs = srvs, b->uavs = uavs, b->samplers = samplers;
    return builtin_build(*b, spv, words) ? b.release() : nullptr;   // (kept for the run)
}

BuiltinPass* builtin_pass(const char* name, const uint32_t* spv, size_t words, uint32_t srvs, uint32_t uavs) {
    static std::unordered_map<const uint32_t*, std::unique_ptr<BuiltinPass>> made;   // (by its SPIR-V: once a shader)
    if (const auto it = made.find(spv); it != made.end()) return it->second->pso ? it->second.get() : nullptr;
    std::unique_ptr<BuiltinPass>& b = made[spv];
    b = std::make_unique<BuiltinPass>();
    // (a sampled texture's sampler takes the texture's register: as many samplers as textures)
    b->name = name, b->srvs = srvs, b->uavs = uavs, b->samplers = srvs;
    return builtin_build(*b, spv, words) ? b.get() : nullptr;
}

bool builtin_dispatch(BuiltinPass* b, const std::function<bool(const D3D12_CPU_DESCRIPTOR_HANDLE* at)>& fill,
                      const D3D12_SAMPLER_DESC* samplers, const void* push, uint32_t push_bytes, uint32_t gx, uint32_t gy,
                      const void* const* constants, const uint32_t* constant_bytes, uint32_t gz) {
    if (!b || !b->pso || push_bytes > kPushWords * 4 || b->srvs + b->uavs > 16 || !gx || !gy || (b->cbvs && (!constants || !constant_bytes)))
        return false;
    if (!setup()) return false;
    Tables t;
    const uint32_t n = b->srvs + b->uavs;
    const bool taken = take_all([&] {
        t = Tables{};
        t.n[kCbv] = b->cbvs, t.n[kSrv] = b->srvs, t.n[kUav] = b->uavs, t.n[kSampler] = b->samplers;
        t.first = views.alloc(b->cbvs + n, 1);
        if (t.first == kNone) return false;
        for (uint32_t k = 0; k < b->cbvs; k++) {   // (each take its own: taking views may have sent the list on)
            const uint32_t bytes = (constant_bytes[k] + 255) & ~255u;
            D3D12_GPU_VIRTUAL_ADDRESS va = 0;
            uint8_t* const p = upload_take(bytes, 256, &va);
            if (!p) return false;
            std::memcpy(p, constants[k], constant_bytes[k]);
            cbv_at(va, bytes, view_at(t.first + k));
        }
        D3D12_CPU_DESCRIPTOR_HANDLE at[16];
        for (uint32_t k = 0; k < n; k++) at[k] = view_at(t.first + b->cbvs + k);
        if (!fill(at)) return false;
        if (b->samplers) t.samplers = sampler_table(samplers, b->samplers);
        return true;
    });
    if (!taken) return false;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    set_heaps(l);
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    set_pso(l, b->pso.get());
    uint32_t words[kPushWords]{};
    if (push_bytes) std::memcpy(words, push, push_bytes);
    l->SetComputeRoot32BitConstants(0, kPushWords, words, 0);
    {
        dxil_spirv_compute_runtime_data rt{};
        rt.group_count_x = gx, rt.group_count_y = gy, rt.group_count_z = gz;
        uint32_t rw[kRuntimeWords]{};
        std::memcpy(rw, &rt, sizeof rt);
        l->SetComputeRoot32BitConstants(1, kRuntimeWords, rw, 0);
    }
    set_tables(l, true, b->p, &t);
    const CrumbFor crumb(b->name.c_str(), 0);
    l->Dispatch(gx, gy, gz);
    D3D12_RESOURCE_BARRIER u{};   // (its stores before what reads them next)
    u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    l->ResourceBarrier(1, &u);
    pass_step(b->name.c_str());
    return true;
}

namespace {
/// A masked clear's stages, translated once: the triangle over the whole target, and what writes the color as the target's kind takes it
struct ClearStage {
    Program p;
    bool tried = false, ok = false;
    bool ready(const char* what, const uint32_t* spv, size_t words, int nvn_stage) {
        if (tried) return ok;
        tried = true;
        std::string why;
        ok = builtin_program(spv, words, p, why, nvn_stage);
        if (!ok) logf("d3d12: the masked clears' %s does not translate: %s; they are left out", what, why.c_str());
        return ok;
    }
};
}  // namespace

// doc: docs/d3d12.md#2-the-replay
bool clear_color_masked(const Attachment& a, int mask, const float rgba[4], const D3D12_RECT& r) {
    static_assert(NVN_CLEAR_COLOR_MASK_RGBA == 15 && D3D12_COLOR_WRITE_ENABLE_ALL == 15);   // (the same bits, red first)
    if (!setup()) return false;
    static ClearStage vertex, fragment[3];
    const uint8_t type = color_type(a.format);
    const int kind = type == (uint8_t)Shader::AttributeType::UnsignedInt ? 1 : type == (uint8_t)Shader::AttributeType::SignedInt ? 2 : 0;
    ClearStage& fs = fragment[kind];
    if (!vertex.ready("vertex stage", CLEAR_VERT_SPV, sizeof CLEAR_VERT_SPV / 4, 0)) return false;
    if (!(kind == 1   ? fs.ready("unsigned stage", CLEAR_U_FRAG_SPV, sizeof CLEAR_U_FRAG_SPV / 4, 1)
          : kind == 2 ? fs.ready("signed stage", CLEAR_I_FRAG_SPV, sizeof CLEAR_I_FRAG_SPV / 4, 1)
                      : fs.ready("fragment stage", CLEAR_F_FRAG_SPV, sizeof CLEAR_F_FRAG_SPV / 4, 1)))
        return false;
    const UINT samples = (UINT)std::max(a.t->d.samples, 1);
    static std::unordered_map<uint64_t, Ref<ID3D12PipelineState>> made;   // (by format, samples and mask; null: the driver did not make it)
    const uint64_t key = (uint64_t)a.format << 32 | samples << 8 | (uint32_t)mask;
    // (none left for the driver's compiler: it closes the app. This clear is left out, the next one asks again)
    if (!made.count(key) && !memory_there(pipeline_bytes(vertex.p.stages[0].dxil.size() + fs.p.stages[0].dxil.size()), 0)) return false;
    const auto [it, first] = made.try_emplace(key);
    if (first) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root_graphics.get();
        d.VS = {vertex.p.stages[0].dxil.data(), vertex.p.stages[0].dxil.size()};
        d.PS = {fs.p.stages[0].dxil.data(), fs.p.stages[0].dxil.size()};
        d.BlendState.RenderTarget[0].RenderTargetWriteMask = (UINT8)mask;
        d.SampleMask = ~0u;
        d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID, d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.NumRenderTargets = 1, d.RTVFormats[0] = a.format;
        d.SampleDesc.Count = samples;
        const Waiting in("a masked clear");
        if (!device_ok(dev.dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(it->second.put())), "CreateGraphicsPipelineState (a masked clear)"))
            debug_messages();
    }
    if (!it->second) return false;
    target_level_state(a.t, a.level, 1, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    a.t->drawn = true, a.t->e5 = false;
    target_rendered(a.t);
    set_heaps(l);
    if (graphics_root_at != flushes) {
        graphics_root_use(l);
        graphics_root_at = flushes;
    }
    set_pso(l, it->second.get());
    set_topology(l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    l->OMSetRenderTargets(1, &a.view, FALSE, nullptr);
    const D3D12_VIEWPORT v{0, 0, (float)std::max<LONG>(r.right, 1), (float)std::max<LONG>(r.bottom, 1), 0, 1};   // (the triangle covers it)
    l->RSSetViewports(1, &v);
    l->RSSetScissorRects(1, &r);
    bound_targets.list = ~0ull;   // (the next draw binds its own again)
    uint32_t push[kPushWords]{}, runtime[kRuntimeWords]{};
    std::memcpy(push, rgba, 16);
    l->SetGraphicsRoot32BitConstants(0, kPushWords, push, 0);
    l->SetGraphicsRoot32BitConstants(1, kRuntimeWords, runtime, 0);
    l->DrawInstanced(3, 1, 0, 0);
    pass_step("a masked clear");
    return true;
}

void pass_step(const char* what) {
    static const bool one_by_one = env_on("RX_D3D12_PASS_SYNC");   // (what stops the device, or the process with it, is the last one named)
    if (!one_by_one) return;
    logf("d3d12: pass: %s", what);
    gpu_wait(cmd_flush());
}

// ---------------------------------------------------------------- the upscalers' actor motion

#include "d3d_actor_motion_gpu.inc"

// ---------------------------------------------------------------- ASTC decoded on the GPU

namespace {
/// The Vulkan back end's ASTC decoder (Eden's, gpu/vk/host_shaders/astc_decoder.comp), translated once (builtin_program): it
/// reads a level's blocks as the Switch 2 lays them out (block-linear, its GOBs) from a raw UAV (u0), and writes their RGBA8
/// texels through a 2D array UAV of the level (u1): a block an invocation, 8 x 8 blocks a group, a layer a z
struct AstcDecoder {
    Program p;
    Ref<ID3D12PipelineState> pso;
    Ref<ID3D12Resource> in;   // (VRAM: a run's blocks, copied from the upload ring, which takes no UAV; d3d_astc_room.h has its size)
    uint64_t bytes = 0;       // (in's size)
    std::vector<std::pair<uint64_t, ID3D12Resource*>> before;   // (smaller ones, each let go once the GPU passed the list that read it)
    bool tried = false;
} astc;


}  // namespace

/// The decoder's buffer made, or made larger, for a run of `bytes`. false: there is no memory for it
bool astc_room(uint64_t bytes) {
    if (!astc.before.empty()) {
        const uint64_t done = dev.fence->GetCompletedValue();
        std::erase_if(astc.before, [&](const auto& b) {
            if (b.first > done) return false;
            b.second->Release();
            return true;
        });
    }
    const uint64_t want = astc_room_for(astc.bytes, std::max(bytes, astc.bytes ? 0 : astc_room_first(memory_limit_mb() != 0)));
    if (want == astc.bytes) return true;
    Ref<ID3D12Resource> made;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = want;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (!memory_room(want, "the ASTC decoder's blocks") ||
        !device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(made.put())),
                   "CreateCommittedResource (the ASTC decoder's blocks)"))
        return false;
    name_object(made.get(), "the ASTC decoder's blocks");
    if (astc.in.get()) astc.before.emplace_back(dev.signaled + 1, astc.in.p);
    astc.in.p = made.p, made.p = nullptr, astc.bytes = want;
    return true;
}

// doc: docs/d3d12.md#83-astc-on-the-gpu
bool astc_gpu_ready() {
    if (astc.tried) return astc.pso.get() != nullptr;
    astc.tried = true;
    if (env_on("RX_D3D12_ASTC_CPU")) {
        logf("d3d12: RX_D3D12_ASTC_CPU: ASTC textures are decoded on the CPU");
        return false;
    }
    if (!setup()) return false;
    std::string why;
    const std::vector<uint32_t> spirv = without_non_writable(ASTC_DECODER_COMP_SPV, sizeof ASTC_DECODER_COMP_SPV / 4);
    if (!builtin_program(spirv.data(), spirv.size(), astc.p, why)) {
        logf("d3d12: the GPU's ASTC decoder does not translate (%s): ASTC textures are decoded on the CPU", why.c_str());
        return false;
    }
    const Stage& st = astc.p.stages[0];
    if (st.count[kCbv] || st.count[kSrv] || st.count[kUav] != 2 || st.count[kSampler]) {
        logf("d3d12: the GPU's ASTC decoder's registers are not two UAVs (%u, %u, %u, %u): ASTC textures are decoded on the "
             "CPU", st.count[kCbv], st.count[kSrv], st.count[kUav], st.count[kSampler]);
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_compute.get();
    d.CS = {st.dxil.data(), st.dxil.size()};
    if (!device_ok(dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(astc.pso.put())),
                   "CreateComputePipelineState (the ASTC decoder)")) {
        debug_messages();
        astc.pso.reset();
        return false;
    }
    logf("d3d12: ASTC textures are decoded on the GPU (the Vulkan back end's decoder; RX_D3D12_ASTC_CPU=1: on the CPU)");
    return true;
}

bool astc_decode(ID3D12Resource* res, ID3D12Resource* buf, uint64_t offset, uint64_t bytes, uint32_t layer0, uint32_t layers,
                 const std::vector<AstcLevel>& levels) {
    if (!astc_gpu_ready() || !bytes || bytes > kAstcRunBytes || !layers || !astc_room(bytes)) return false;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    diag_aside("the ASTC decoder");
    buffer_use(l, astc.in.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyBufferRegion(astc.in.get(), 0, buf, offset, bytes), list_copied();
    bool ok = true;
    for (const AstcLevel& a : levels) {
        if (a.offset >= bytes || (a.offset & 15) || !a.groups[0] || !a.groups[1]) continue;
        Tables t;
        t.n[kUav] = 2;
        t.first = views.alloc(2, 1);
        if (t.first == kNone) {
            ok = false;
            break;
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};   // (u0: the level's blocks, from its first layer's)
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.FirstElement = a.offset / 4;
        u.Buffer.NumElements = (UINT)((bytes - a.offset) / 4);
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        view_uav(astc.in.get(), nullptr, &u, view_at(t.first));
        // (u1: the level of the run's layers, its texels as bytes: the decoder's rgba8ui image (#2314), an UINT view of the
        // R8G8B8A8_TYPELESS texture, an sRGB one's too)
        D3D12_UNORDERED_ACCESS_VIEW_DESC o{};
        o.Format = DXGI_FORMAT_R8G8B8A8_UINT;
        o.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        o.Texture2DArray.MipSlice = a.level;
        o.Texture2DArray.FirstArraySlice = layer0;
        o.Texture2DArray.ArraySize = layers;
        view_uav(res, nullptr, &o, view_at(t.first + 1));
        l = cmd();   // (the views' take may have sent the open list: the copy went with it)
        if (!l) {
            ok = false;
            break;
        }
        buffer_use(l, astc.in.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_heaps(l);
        if (compute_root_at != flushes) {
            compute_root_use(l);
            compute_root_at = flushes;
        }
        set_pso(l, astc.pso.get());
        uint32_t push[kPushWords]{};
        std::memcpy(push, a.push, sizeof a.push);
        l->SetComputeRoot32BitConstants(0, kPushWords, push, 0);
        dxil_spirv_compute_runtime_data rt{};
        rt.group_count_x = a.groups[0], rt.group_count_y = a.groups[1], rt.group_count_z = layers;
        uint32_t words[kRuntimeWords]{};
        std::memcpy(words, &rt, sizeof rt);
        l->SetComputeRoot32BitConstants(1, kRuntimeWords, words, 0);
        set_tables(l, true, astc.p, &t);
        const CrumbFor crumb("the ASTC decoder", 0);
        l->Dispatch(a.groups[0], a.groups[1], layers);
    }
    diag_aside_end();
    return ok;
}

// The bounce's homes go back to their pools as far as the views changed them. Beside the homes' buffer a shadow of it holds each
// home as its pool has it (what was copied in, and what went back), and a home a view wrote is compared with its shadow on the
// GPU as it goes back (back_diff.comp): each block of 256 bytes where they differ is written to the pool and to the shadow, the
// others are left as the pool has them. In Zora's River the homes went back whole, 68 MB a frame over PCIe, 7 ms of the GPU's
// 31.5 a frame, and the views had changed 1.4 MB of it, in 2.8 MB of blocks. The comparisons' views are
// sets of three at kDiffViews, taken in turn and each again once the GPU passed the list that used it: a take from the view
// ring may send the open list, and live_back runs as it is sent. A home whose set is still the open list's goes back whole.
// RX_D3D12_WHOLE_BACK=1: no shadows, the homes go back whole
namespace {
struct BackDiff {
    Program p;
    Ref<ID3D12PipelineState> pso;
    bool tried = false;
    uint64_t next = 0;               // (the next set of views)
    uint64_t used[kDiffSets] = {};   // (each set: the timeline value of the last list that used it)
} homes_diff;

// doc: docs/d3d12.md#51-the-way-back
bool back_diff_ready() {
    if (homes_diff.tried) return homes_diff.pso.get() != nullptr;
    homes_diff.tried = true;
    if (env_on("RX_D3D12_WHOLE_BACK")) {
        logf("d3d12: RX_D3D12_WHOLE_BACK: the bounce's homes go back to their pools whole");
        return false;
    }
    if (!home_buf) return false;
    std::string why;
    const std::vector<uint32_t> spirv = without_non_writable(BACK_DIFF_COMP_SPV, sizeof BACK_DIFF_COMP_SPV / 4);
    if (!builtin_program(spirv.data(), spirv.size(), homes_diff.p, why)) {
        logf("d3d12: the homes' comparison does not translate (%s): they go back to their pools whole", why.c_str());
        return false;
    }
    const Stage& st = homes_diff.p.stages[0];
    if (st.count[kCbv] || st.count[kSrv] || st.count[kUav] != 3 || st.count[kSampler]) {
        logf("d3d12: the homes' comparison's registers are not three UAVs (%u, %u, %u, %u): they go back to their pools whole",
             st.count[kCbv], st.count[kSrv], st.count[kUav], st.count[kSampler]);
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root_compute.get();
    d.CS = {st.dxil.data(), st.dxil.size()};
    if (!device_ok(dev.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(homes_diff.pso.put())),
                   "CreateComputePipelineState (the homes' comparison)")) {
        debug_messages();
        homes_diff.pso.reset();
        return false;
    }
    D3D12_HEAP_PROPERTIES dp{};
    dp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = homes.heap.size;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (!rd.Width || FAILED(dev.dev->CreateCommittedResource(&dp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                             IID_PPV_ARGS(shadow_buf.put())))) {
        logf("d3d12: no VRAM for the homes' shadows (%llu MB): they go back to their pools whole",
             (unsigned long long)(rd.Width >> 20));
        homes_diff.pso.reset();
        return false;
    }
    name_object(shadow_buf.get(), "the homes' shadows");
    logf("d3d12: the bounce's homes go back to their pools as far as the views changed them: compared on the GPU with their "
         "shadows (%llu MB of VRAM), in blocks of 256 bytes (RX_D3D12_WHOLE_BACK=1: whole)", (unsigned long long)(rd.Width >> 20));
    return true;
}

void back_diffs(ID3D12GraphicsCommandList* l, const std::vector<LiveRange>& out, std::vector<uint8_t>& diffed) {
    if (!homes_diff.pso || !shadow_buf) return;
    bool any = false;
    for (size_t i = 0; i < out.size(); i++) {
        const LiveRange& r = out[i];
        const uint64_t n = r.hi - r.lo;
        if (!r.dirty || r.buf != home_buf.get() || !n || (n & 3) || (r.pool_off & 3) || n / 4 > (1ull << 27)) continue;
        const uint64_t set = homes_diff.next % kDiffSets;
        if (homes_diff.used[set] > dev.signaled) {   // (the open list's own: its views are still to be read)
            st_diff_whole++;
            continue;
        }
        if (dev.fence->GetCompletedValue() < homes_diff.used[set]) st_diff_waits++, gpu_wait(homes_diff.used[set]);
        homes_diff.used[set] = dev.signaled + 1;   // (the open list's value: cmd_flush signals it)
        homes_diff.next++;
        const uint64_t slot = kDiffViews + 3 * set;
        ID3D12Resource* pool = static_cast<ID3D12Resource*>(r.pool);
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};   // (u0 the home, u1 its shadow, u2 the pool's range)
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.FirstElement = r.at / 4;
        u.Buffer.NumElements = (UINT)(n / 4);
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        view_uav(home_buf.get(), nullptr, &u, {view_cpu.ptr + (SIZE_T)slot * view_step});
        view_uav(shadow_buf.get(), nullptr, &u, {view_cpu.ptr + (SIZE_T)(slot + 1) * view_step});
        u.Buffer.FirstElement = r.pool_off / 4;
        view_uav(pool, nullptr, &u, {view_cpu.ptr + (SIZE_T)(slot + 2) * view_step});
        buffer_use(l, home_buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        buffer_use(l, shadow_buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        buffer_use(l, pool, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!any) {   // (the views' stores into the homes before the reads)
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            l->ResourceBarrier(1, &b);
            set_heaps(l);
            if (compute_root_at != flushes) {
                compute_root_use(l);
                compute_root_at = flushes;
            }
            set_pso(l, homes_diff.pso.get());
        }
        const uint64_t groups = (n / 4 + 4095) / 4096;   // (a tile of 4096 words a group)
        const uint32_t gx = (uint32_t)std::min<uint64_t>(groups, 65535), gy = (uint32_t)((groups + 65534) / 65535);
        uint32_t push[kPushWords]{};
        push[0] = (uint32_t)(n / 4);
        l->SetComputeRoot32BitConstants(0, kPushWords, push, 0);
        dxil_spirv_compute_runtime_data rt{};
        rt.group_count_x = gx, rt.group_count_y = gy, rt.group_count_z = 1;
        uint32_t words[kRuntimeWords]{};
        std::memcpy(words, &rt, sizeof rt);
        l->SetComputeRoot32BitConstants(1, kRuntimeWords, words, 0);
        l->SetComputeRootDescriptorTable(2, view_gpu_at(0));   // (no CBV, no SRV, no sampler)
        l->SetComputeRootDescriptorTable(3, view_gpu_at(0));
        l->SetComputeRootDescriptorTable(4, {view_gpu.ptr + slot * view_step});
        l->SetComputeRootDescriptorTable(5, samp_gpu);
        const CrumbFor crumb("the write-back's compare", 0);
        l->Dispatch(gx, gy, 1);
        diffed[i] = 1, any = true;
        st_diffed_bytes += (int64_t)n;
    }
    if (any) {   // (the pools' and the shadows' blocks before what reads them next)
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        l->ResourceBarrier(1, &b);
    }
}
}  // namespace

namespace {
// (NOP_DISPATCH_INDIRECT) The group counts go to the GPU's dispatch and to the runtime data's counts (spirv_to_dxil's
// NumWorkgroups), so each indirect dispatch copies the game's three words twice into a slot of a buffer of its own, which the
// command signature reads: the root constants first, then the dispatch. The mesh draws' dispatches and draws take slots of it
// too (draw_signature: a draw's four words)
constexpr uint32_t kIndirectSlots = 256, kIndirectStride = 24;
Ref<ID3D12Resource> indirect_args;
Ref<ID3D12CommandSignature> dispatch_signature, draw_signature;
uint32_t indirect_next = 0;

/// The next slot's offset (a slot is used again 256 slots on: its copy's transition orders it after the last read of it)
uint64_t indirect_slot() { return (uint64_t)(indirect_next++ % kIndirectSlots) * kIndirectStride; }

bool indirect_ready() {
    static bool tried;
    if (tried) return dispatch_signature.get() != nullptr && draw_signature.get() != nullptr;
    tried = true;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = (UINT64)kIndirectSlots * kIndirectStride;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(indirect_args.put())),
                   "CreateCommittedResource (the indirect arguments)"))
        return false;
    D3D12_INDIRECT_ARGUMENT_DESC a[2]{};
    a[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    a[0].Constant.RootParameterIndex = 1;   // (the runtime data: group_count_x, _y, _z first)
    a[0].Constant.DestOffsetIn32BitValues = 0;
    a[0].Constant.Num32BitValuesToSet = 3;
    a[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC d{};
    d.ByteStride = kIndirectStride;
    d.NumArgumentDescs = 2;
    d.pArgumentDescs = a;
    if (!device_ok(dev.dev->CreateCommandSignature(&d, root_compute.get(), IID_PPV_ARGS(dispatch_signature.put())),
                   "CreateCommandSignature (indirect dispatches)")) {
        debug_messages();
        return false;
    }
    D3D12_INDIRECT_ARGUMENT_DESC da{};
    da.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    D3D12_COMMAND_SIGNATURE_DESC dd{};
    dd.ByteStride = 16;
    dd.NumArgumentDescs = 1;
    dd.pArgumentDescs = &da;
    if (!device_ok(dev.dev->CreateCommandSignature(&dd, nullptr, IID_PPV_ARGS(draw_signature.put())),
                   "CreateCommandSignature (the mesh draws' draws)")) {
        debug_messages();
        return false;
    }
    return true;
}

/// A slot of the ring with three words at src + off copied twice (a dispatch's group counts: the runtime data's, then the
/// dispatch's), ready to be read. src, a buffer the shaders reach through raw views (a pool opened in place, the mesh draws'
/// records), is left in UNORDERED_ACCESS for them: the work that reads the arguments may take views of it
// (the draw log) the logged frame's indirect draws and dispatches: their arguments' address, and a copy of them made on the GPU
// where it reads them (args_seen, a readback buffer: 16 bytes a slot), logged once the GPU ran the frame (draw_log_after)
struct ArgsLogged {
    int number;
    const char* what;
    uint64_t addr;
    int slot;   // (-1: no copy)
};
std::vector<ArgsLogged> args_logged;
Ref<ID3D12Resource> args_seen;
const uint8_t* args_seen_map;
constexpr uint32_t kArgsSeen = 2048;

void args_watch(ID3D12GraphicsCommandList* l, ID3D12Resource* args, uint64_t off, uint32_t bytes, const char* what,
                uint64_t addr) {
    int slot = -1;
    static bool tried;
    if (!tried) {
        tried = true;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = kArgsSeen * 16;
        rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* p = nullptr;
        const D3D12_RANGE all{0, (SIZE_T)rd.Width};
        if (SUCCEEDED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(args_seen.put()))) &&
            SUCCEEDED(args_seen->Map(0, &all, &p)))
            args_seen_map = static_cast<const uint8_t*>(p), name_object(args_seen.get(), "the draw log's indirect arguments");
        else
            args_seen.reset();
    }
    if (args_seen && args_logged.size() < kArgsSeen && bytes <= 16) {
        slot = (int)args_logged.size();
        buffer_use(l, args, D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(args_seen.get(), (uint64_t)slot * 16, args, off, bytes);
        buffer_use(l, args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);   // (as the pools' views take it)
    }
    args_logged.push_back({logged_draws, what, addr, slot});
}

uint64_t dispatch_args_from(ID3D12GraphicsCommandList* l, ID3D12Resource* src, uint64_t off) {
    const uint64_t slot = indirect_slot();
    buffer_use(l, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
    buffer_use(l, indirect_args.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyBufferRegion(indirect_args.get(), slot, src, off, 12);
    l->CopyBufferRegion(indirect_args.get(), slot + 12, src, off, 12), list_copied();
    crumb_args(l, src, off, 12, slot);
    buffer_use(l, indirect_args.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    buffer_use(l, src, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return slot;
}
}  // namespace

static uint64_t dispatch_key;   // (the program dispatch_one took: the logs name its key)

namespace {
// (d3d_unwritten.h) What the dispatches left out were to write: their storage buffers, not what
// they store through guest pointers
Unwritten unwritten;   // (replay_mu)

int64_t presents_now() {
    int64_t now = 0;
    frame_info(&now, nullptr, nullptr, nullptr);
    return now;
}

template <class F>
void written_ranges(const State& s, const Program& p, F&& each) {
    for (const Stage& st : p.stages)
        for (const auto& d : st.info.storage_buffers_descriptors)
            for (uint32_t k = 0; d.is_written && k < std::min(std::max(1u, d.count), 64u); k++) {
                uint64_t addr = 0, size = 0;
                bool bare = false;
                if (storage_bound(s, st, d, k, &addr, &size, &bare)) each(addr & ~15ull, addr + size);
            }
}
void args_unwritten(const State& s, const Program& p) {
    const int64_t now = presents_now();
    written_ranges(s, p, [&](uint64_t lo, uint64_t hi) { unwritten.left(lo, hi, now); });
}
void args_written(const State& s, const Program& p) {
    if (!unwritten.empty()) written_ranges(s, p, [](uint64_t lo, uint64_t hi) { unwritten.written(lo, hi); });
}
/// The storage images p was to write (d3d_light_whole.h)
void light_left_out(const State& s, const Program& p) {
    for (const Stage& st : p.stages)
        for (const auto& d : st.info.image_descriptors) {
            nvn_tex t;
            nvn_view v;
            bool has_view = false;
            const uint32_t h = d.is_written && d.count == 1 ? handle_of(s, st, d, 0) : 0;
            if (h && texture_of((int)(h & 0xFFFFF), &t, &v, &has_view)) light_unmade(&t);
        }
}
/// (dispatch_one) Whatever way a dispatch is left out (its pipeline being made, a program that does not translate or ran out of
/// memory, one the driver refused, its own counts unwritten), what it was to write is unwritten, or the indirect work after it runs
/// with counts nobody made; settled: it ran, was stood in for, or had nothing to write
struct LeftOut {
    const State& s;
    const Program* p = nullptr;
    void settled() { p = nullptr; }
    ~LeftOut() {
        if (p) args_unwritten(s, *p), light_left_out(s, *p);
    }
};
}  // namespace

/// (longshot) The menu's Anti-aliasing row Off: the game's own anti-aliasing left out as the Vulkan back end leaves it out
/// (gpu/vk/vk_draw.cpp game_aa_left_out, whose program keys are this back end's too). Of its three programs, 26fe0c70ab9fc547
/// finds the edges, 685adb41edc19de7 makes the blend weights from them, and 6637ac1d052d22d4 blends and encodes the picture the
/// upscale takes: the weights' dispatch is replaced by a clear of its image, so the third passes the picture through. The edges
/// are still found, so a weights dispatch that is not replaced always has this frame's. true: the dispatch is left out
static bool game_aa_left_out(const State& s, const Program& p) {
    if (p.key != 0x685adb41edc19de7ull || !game_aa_off()) return false;
    if (p.stages.empty() || p.stages[0].info.image_descriptors.size() != 1) return false;
    const Stage& st = p.stages[0];
    nvn_tex t;
    nvn_view v;
    bool has_view = false;
    const uint32_t h = handle_of(s, st, st.info.image_descriptors[0], 0);
    if (!h || !texture_of((int)(h & 0xFFFFF), &t, &v, &has_view) || t.d.format != NVN_FORMAT_RGBA8)
        return false;   // (not the image this was written for: the pass runs as the game has it)
    Target* out = target_for(&t);
    if (!out || out->depth) return false;
    const Attachment a = target_view(out, has_view ? &v : nullptr);
    if (!a.t) return false;
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return false;
    // (cleared at each frame's weights dispatch: whatever an earlier frame with the pass on left there would be blended)
    target_level_state(out, a.level, 1, D3D12_RESOURCE_STATE_RENDER_TARGET);
    out->e5 = false, out->drawn = true;   // (the GPU's content from here on, as after the dispatch's stores)
    target_rendered(out);
    const float none[4]{};
    l->ClearRenderTargetView(a.view, none, 0, nullptr);
    static bool told;
    if (!told) told = true, logf("d3d12: the game's own anti-aliasing is left out (the Anti-aliasing row is Off)");
    return true;
}


static bool dispatch_one(const State& s, uint64_t indirect = 0) {
    dispatch_key = 0;
    if (!setup()) return left(st_other, "the draws' setup failed");
    const uint8_t no_types[8]{};
    LeftOut gone{s};
    const Program* p = program_for(s, true, no_types, &gone.p);
    if (p) gone.p = p;
    // (its program waited for, as the Vulkan back end's: a dispatch left out is work never done again. Its pipeline, made by
    // the driver's compiler (2 s on one here), only briefly: the dispatch is left out while it is made, as the Vulkan back
    // end's is (a pass over the scene, it shows a frame later). RX_D3D12_COMPUTE_WAIT=1: waited for too, as on the console, where
    // each took 0.3 to 1.5 s: 127 left out in one frame)
    if (p) program_wait_ahead(*p), dispatch_key = p->key, log_global_memory(*p);
    const bool translated = p && !p->failed && p->compute && !p->stages.empty();
    if (translated && program_hung(p->key)) return left(st_other, "it hung the GPU in an earlier run");
    const CrumbFor crumb("a dispatch", p ? p->key : 0);
    if (translated && game_aa_left_out(s, *p)) return gone.settled(), st_drawn++, left_why = "the Anti-aliasing row is Off", true;
    static const bool gate_compute_env = env_on("RX_D3D12_GATE_COMPUTE");
    const bool gate_compute = narrow_wave() || gate_compute_env;
    if (translated && gate_compute && program_uses_guest_warps(*p) && !p->compute_emulated) {
        static std::atomic<int> told{0};
        if (told++ < 8)
            logf("d3d12: dispatches: program %016llx left out: a guest 32-lane warp stage needs the compute rasteriser; "
                 "workgroup %ux%ux%u, %zu stages",
                 (unsigned long long)p->key, p->workgroup[0], p->workgroup[1], p->workgroup[2], p->stages.size());
        return left(st_other, "a guest 32-lane warp stage needs the compute rasteriser");
    }
    bool fresh = false;
    Pipe* pipe = translated ? compute_pipeline(*p, &fresh) : nullptr;
    static const bool compute_wait = env_on("RX_D3D12_COMPUTE_WAIT");
    if (pipe && !compute_pipe_ready(*pipe, fresh, compute_wait)) return left_pending("its pipeline is being made", kWorkLeftDispatch);
    ID3D12PipelineState* pso = pipe ? pipe->pso.get() : nullptr;
    if (!pso) {
        if (upscale_stub(s)) return gone.settled(), st_drawn++, st_stubbed++, left_why = "the upscale stand-in", true;
        return left(translated ? st_no_pipeline : st_no_program, translated ? "no pipeline" : "its program does not translate");
    }
    const uint32_t x = std::min(s.grid[0], 65535u), y = std::min(s.grid[1], 65535u), z = std::min(s.grid[2], 65535u);
    if (!indirect && (!x || !y || !z)) return gone.settled(), left(st_other, "an empty grid");
    uint64_t arg_off = 0, arg_avail = 0;
    ID3D12Resource* args = indirect ? inplace_buffer(indirect, &arg_off, &arg_avail, 12) : nullptr;
    if (indirect && (!args || arg_avail < 12)) return left(st_other, "its arguments are not in a pool opened in place");
    if (indirect && !indirect_ready()) return left(st_other, "no indirect dispatches here");
    if (indirect && unwritten.holds(indirect, 12, presents_now()))
        return left_pending("the dispatch that writes its group counts is left out", kWorkLeftDispatch);
    diag_dispatch("program", p->key);   // (its pass; the bounce's copies are passes of their own: diag_aside)
    Tables tables[1];
    static const bool no_bounce = env_on("RX_D3D12_NO_ATOMIC_BOUNCE");
    bounce_here = !no_bounce && bounce.size;
    live_prepare(s, *p, indirect, indirect ? 12 : 0);
    const bool taken = take_all([&] { return program_tables(s, *p, tables); });
    bounce_here = false;
    if (!taken) return left(st_other, "the rings (views)");
    // (its push block, whose answer picks the pipeline with RX_D3D12_GP_TABLE=4: S's for a dispatch that must search, as
    // compute_pipe_ready says, as T's)
    uint32_t push[kPushWords];
    const bool search = push_block(*p, 0, 0, push);
    if (search && gp_two(*p)) {
        if (p->search_failed) return left(st_no_program, "its search does not translate");
        if (!p->search.empty()) {
            bool fresh_s = false;
            Pipe* sp = stage_pipeline(p->search[0], p->key, true, &fresh_s);
            if (!compute_pipe_ready(*sp, fresh_s, compute_wait))
                return left_pending("its search's pipeline is being made", kWorkLeftDispatch);
            if (!(pso = sp->pso.get())) return left(st_no_pipeline, "no pipeline");
            st_gp_searching++;
        }
    }
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return left(st_other, "no command list");
    set_heaps(l);
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    set_pso(l, pso);
    l->SetComputeRoot32BitConstants(0, kPushWords, push, 0);
    {
        dxil_spirv_compute_runtime_data rt{};
        if (!indirect) rt.group_count_x = x, rt.group_count_y = y, rt.group_count_z = z;   // (indirect: the signature's)
        uint32_t words[kRuntimeWords]{};
        static_assert(sizeof rt <= sizeof words, "the runtime data in its root constants");
        std::memcpy(words, &rt, sizeof rt);
        l->SetComputeRoot32BitConstants(1, kRuntimeWords, words, 0);
    }
    set_tables(l, true, *p, tables);
    if (markers >= 2) {
        char m[96];
        snprintf(m, sizeof m, "dispatch: program %llu, key %016llx, %s %ux%ux%u", (unsigned long long)s.prog.serial,
                 (unsigned long long)p->key, indirect ? "indirect" : "grid", x, y, z);
        diag_mark(m);
    }
    const bool count_blocks = dlog && blocks_buf.get() && !blocks_copied && p->key == blocks_key();   // (RX_D3D12_BLOCKS)
    if (count_blocks) blocks_copy(l, 0);
    if (indirect) {
        live_source(indirect, 12, &args, &arg_off);
        const uint64_t slot = dispatch_args_from(l, args, arg_off);
        if (dlog) args_watch(l, args, arg_off, 12, "dispatch", indirect);
        l->ExecuteIndirect(dispatch_signature.get(), 1, indirect_args.get(), slot, nullptr, 0);
    } else {
        l->Dispatch(x, y, z);
    }
    args_written(s, *p);
    gone.settled();
    serial_barrier(l);
    if (count_blocks) blocks_copy(l, 1), blocks_copied = true, blocks_number = logged_draws;
    if (live_mode() == 0) live_back_all(l);
    st_drawn++;
    return true;
}

bool dispatch(const State& s) {
    if (!logging_now()) return dispatch_one(s);
    std::string tex;
    dlog = &tex, left_why = nullptr;
    const bool ok = dispatch_one(s);
    dlog = nullptr;
    char head[300];
    snprintf(head, sizeof head, "d3d12: dispatch %d: %s; program %llu, key %016llx, grid %ux%ux%u;", logged_draws++,
             ok ? (left_why ? left_why : "runs") : left_why ? left_why : "left out", (unsigned long long)s.prog.serial,
             (unsigned long long)dispatch_key, s.grid[0], s.grid[1], s.grid[2]);
    log_long(head + tex);
    return ok;
}

// doc: docs/d3d12.md#53-buffer-copies-in-the-streams-order
// ---------------------------------------------------------------- the game's buffer copies and clears (d3d_buffer_copy.h)
namespace {
/// Guest memory [lo, hi) as its pool has it: the live copies over it go back, and where it is to be written, the homes over it are given up
void pool_settled(uint64_t lo, uint64_t hi, bool written) {
    std::vector<LiveRange> out;
    live.take_over(lo, hi, &out);
    bool dirty = false;
    for (const LiveRange& r : out) dirty |= r.dirty;
    live_back(dirty ? cmd() : nullptr, out);
    if (written)
        for (const uint64_t at : homes.over(lo, hi)) homes.drop(at);
}

/// record(l, buffer, offset) for each buffer that holds [dst, dst + n): its pool's and, where the pool has one, its VRAM mirror, whose reads
/// would find the bytes before it. Each is ready to be copied into, and is the shaders' again after it
template <class F>
bool buffers_written(uint64_t dst, uint64_t n, F&& record) {
    uint64_t at = 0, avail = 0;
    ID3D12Resource* const pool = inplace_buffer(dst, &at, &avail, n);
    ID3D12GraphicsCommandList* const l = cmd();
    if (!pool || avail < n || !l) return false;
    ID3D12Resource* mirror = nullptr;
    if (const auto it = mirrors.find(pool); it != mirrors.end()) mirror = it->second.buf.get();
    diag_aside("the game's buffer copies");
    for (ID3D12Resource* const to : {pool, mirror}) {
        if (!to) continue;
        buffer_use(l, to, D3D12_RESOURCE_STATE_COPY_DEST);
        record(l, to, at);
        buffer_use(l, to, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    list_copied();
    diag_aside_end();
    return true;
}
}  // namespace

bool buffer_copy_gpu(uint64_t dst, uint64_t src, uint64_t n) {
    using buffer_copy::Held, buffer_copy::Way;
    if (!n || n > buffer_copy::kMost || !setup()) return false;
    if (!inplace_for_write(dst, dst + n)) return false;
    const Held from = inplace_held(src, src + n), to = Held::All;   // (as it is after that: its runs may be one now)
    uint64_t at = 0, avail = 0;
    ID3D12Resource* source = from == Held::All ? inplace_buffer(src, &at, &avail, n) : nullptr;
    const Way way = buffer_copy::way(from, to, source && source == inplace_buffer(dst, &avail, &avail, n), src, dst, n);
    if (way == Way::Cpu || !copy_pools_mark_spare(dst, dst + n)) return false;
    // (what it takes from a ring first: that may send the open list)
    uint64_t scratch = 0;
    if (way == Way::Snapshot) {
        uint8_t* const q = ring_upload(n, 256, &source, &at);
        if (!q) return false;
        ub_read(src, q, n);
    } else if (way == Way::Scratch && (scratch = bounce.alloc(n, 256)) == kNone) {
        return false;
    }
    if (from == Held::All) pool_settled(src, src + n, false);
    pool_settled(dst, dst + n, true);
    ID3D12GraphicsCommandList* const l = cmd();
    if (!l) return false;
    if (way != Way::Snapshot) buffer_use(l, source, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (way == Way::Scratch) {
        buffer_use(l, bounce_buf.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(bounce_buf.get(), scratch, source, at, n);
        buffer_use(l, bounce_buf.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
        source = bounce_buf.get(), at = scratch;
    }
    const bool made = buffers_written(dst, n, [&](ID3D12GraphicsCommandList* list, ID3D12Resource* into, uint64_t offset) {
        list->CopyBufferRegion(into, offset, source, at, n);
    });
    if (way != Way::Snapshot) buffer_use(l, source, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);   // (as the pools' views take it)
    // (d3d_unwritten.h: counts nobody wrote are that in the copy too)
    if (unwritten.holds(src, n, presents_now())) unwritten.left(dst, dst + n, presents_now());
    else unwritten.written(dst, dst + n);
    return made;
}

bool buffer_clear_gpu(uint64_t dst, uint64_t n, uint32_t value) {
    if (!n || n > buffer_copy::kMost || !setup() || !inplace_for_write(dst, dst + n)) return false;
    if (!copy_pools_mark_spare(dst, dst + n)) return false;
    const uint64_t have = buffer_copy::pattern_bytes(n);
    ID3D12Resource* pattern = nullptr;
    uint64_t at = 0;
    uint8_t* const q = ring_upload(have, 256, &pattern, &at);
    if (!q) return false;
    for (uint64_t i = 0; i < have; i += 4) std::memcpy(q + i, &value, 4);
    pool_settled(dst, dst + n, true);
    const bool made = buffers_written(dst, n, [&](ID3D12GraphicsCommandList* l, ID3D12Resource* into, uint64_t offset) {
        buffer_copy::pieces(n, have, [&](uint64_t from, uint64_t bytes) { l->CopyBufferRegion(into, offset + from, pattern, at, bytes); });
    });
    unwritten.written(dst, dst + n);
    return made;
}

bool dispatch_indirect(const State& s, uint64_t addr) {
    if (!logging_now()) return dispatch_one(s, addr);
    std::string tex;
    dlog = &tex, left_why = nullptr;
    const bool ok = dispatch_one(s, addr);
    dlog = nullptr;
    char head[300];
    snprintf(head, sizeof head, "d3d12: dispatch %d (indirect at %#llx): %s; program %llu, key %016llx;", logged_draws++,
             (unsigned long long)addr, ok ? (left_why ? left_why : "runs") : left_why ? left_why : "left out",
             (unsigned long long)s.prog.serial, (unsigned long long)dispatch_key);
    log_long(head + tex);
    return ok;
}

// ---------------------------------------------------------------- mesh draws (Eden's compute fallback)

namespace {
// (gpu/vk/vk_draw.cpp fallback_record; docs/d3d12.md section 7) A mesh draw's task and mesh stages run as compute dispatches that
// write records, a primitive corner each, into one records buffer every mesh draw takes in turn; the program's made vertex stage
// draws them with an indirect draw, a vertex a record. The records' header (MESH_FALLBACK_HEADER_WORDS) is the draw's arguments
// (its vertex count: the records taken), the records' allocator, and the mesh stage's dispatch (the mesh workgroups the task stage
// started); each draw sets it from a template. The payload buffer: a map from the mesh dispatch to the slots the task threads
// started, then each task workgroup's payload. The stages reach both through pointers in the push block (Mesa's: a heap index
// above a byte offset), the views at kRecordsView and kPayloadView. D3D12 reads no buffer as indirect arguments while a view of it
// is in use, so the header's arguments are copied into the indirect ring first
struct Fallback {
    Ref<ID3D12Resource> records, payload, consts;
    uint64_t payload_bytes = 0;
    bool tried = false;
} fb;
constexpr uint64_t kOnesAt = 32;   // (in consts: two 1s after the header's template, for an indirect draw's {count, 1, 1})
/// The header's template, then the two 1s: the draw's command (no vertices, one instance), the allocator at 0, the mesh dispatch
/// (no workgroups, its y and z 1)
constexpr uint32_t kHeaderTemplate[10] = {0, 1, 0, 0, 0, 0, 1, 1, 1, 1};

/// A buffer of `bytes` in a heap of `type` (default: one views may write; upload: one the CPU writes)
bool make_buffer(Ref<ID3D12Resource>& out, uint64_t bytes, D3D12_HEAP_TYPE type, const char* what) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = type;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = bytes;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (type == D3D12_HEAP_TYPE_DEFAULT) rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_RESOURCE_STATES state = type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COMMON;
    if (device_ok(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(out.put())), what)) {
        name_object(out.get(), "%s", what);
        return true;
    }
    out.reset();
    return false;
}

// (longshot, compute rasteriser) A one-shot stream-output capture of the vertex stage, to see what geometry the
// compute rasteriser will have to consume. RX_D3D12_SO_CAPTURE=<program key, hex> with RX_D3D12_LOG_DRAWS:
// the logged frame's matching draw is issued a second time with a stream-output PSO, and the records are read
// back when draw_log_after runs. This is a diagnostic step; the normal draw still runs.
struct SoCaptureBuffers {
    Ref<ID3D12Resource> buf, seen, zero;
    const float* seen_map = nullptr;
    uint64_t bytes = 32ull << 20;
    bool ready = false, failed = false;
} so_cap;
uint32_t so_capture_count = 0, so_capture_stride = 0;
std::vector<uint32_t> so_capture_attrs;

bool so_capture_buffers() {
    if (so_cap.ready) return true;
    if (so_cap.failed) return false;
    if (!make_buffer(so_cap.buf, so_cap.bytes + 8, D3D12_HEAP_TYPE_DEFAULT, "the stream-output capture buffer")) {
        so_cap.failed = true;
        return false;
    }
    if (!make_buffer(so_cap.zero, 256, D3D12_HEAP_TYPE_UPLOAD, "the stream-output zero counter")) {
        so_cap.buf.reset();
        so_cap.failed = true;
        return false;
    }
    {
        void* zp = nullptr;
        const D3D12_RANGE none{0, 0};
        if (FAILED(so_cap.zero->Map(0, &none, &zp)) || !zp) {
            so_cap.buf.reset(), so_cap.zero.reset();
            so_cap.failed = true;
            return false;
        }
        std::memset(zp, 0, 256);
        so_cap.zero->Unmap(0, nullptr);
    }
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = so_cap.bytes;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* m = nullptr;
    const D3D12_RANGE all{0, (SIZE_T)so_cap.bytes};
    if (FAILED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(so_cap.seen.put()))) ||
        FAILED(so_cap.seen->Map(0, &all, &m))) {
        so_cap.buf.reset(), so_cap.zero.reset(), so_cap.seen.reset();
        so_cap.failed = true;
        return false;
    }
    so_cap.seen_map = static_cast<const float*>(m);
    name_object(so_cap.buf.get(), "RX_D3D12_SO_CAPTURE's stream output");
    name_object(so_cap.seen.get(), "RX_D3D12_SO_CAPTURE's stream output, read back");
    so_cap.ready = true;
    logf("d3d12: SO capture: a %llu MB stream-output buffer", (unsigned long long)(so_cap.bytes >> 20));
    return true;
}

// (longshot, compute rasteriser) A wrapped fragment's records/output/validity buffers and its first dispatch. These are
// diagnostic until the rasteriser writes records into them: zero records exercise the generated compute module with
// the draw's own resources, and the two output buffers are left for the rasteriser's resolve pass.
constexpr uint64_t kWrapRecordBytes = 32ull * 20 * 16;
constexpr uint64_t kWrapOutputBytes = 32ull * 16;
constexpr uint64_t kWrapValidBytes = 32ull * 4;
// (the rasteriser reads captured vertex records from the same buffer, past the 32 wrapper records)
constexpr uint64_t kWrapBufferBytes = 4ull << 20;
constexpr uint64_t kWrapVertexOffset = 1ull << 20;
constexpr uint64_t kWrapMaxGroups = 320ull * 360ull;   // (2560x1440 in 8x4 tiles)
constexpr uint64_t kWrapChunkGroups = 16384ull;       // (chunked compute buffers; ~218 MB total)
struct WrapBuffers {
    Ref<ID3D12Resource> records, geometry, outputs, valid, bitset, upload, seen, so_counter;
    const float* seen_map = nullptr;
    uint64_t record_alloc = kWrapRecordBytes, vertex_offset = kWrapVertexOffset;
    uint64_t geometry_bytes = 0;
    uint64_t output_bytes = kWrapOutputBytes, valid_bytes = kWrapValidBytes;
    uint64_t bitset_bytes = 0;
    bool seen_pending = false;
    bool ready = false, failed = false, copied = false, bitset_dirty = false;
} wrap_buffers;

bool so_capture_draw(const SoCaptureDraw& d) {
    if (!d.p || d.p->stages.size() < 2 || d.p->stages[0].dxil.empty() || d.p->stages[1].dxil.empty()) return false;
    const bool direct = wrap_buffers.ready;
    if (!direct && !so_capture_buffers()) return false;
    ID3D12Resource* const so_dst = direct ? wrap_buffers.geometry.get() : so_cap.buf.get();
    const uint64_t so_size = direct ? wrap_buffers.geometry_bytes : so_cap.bytes;
    ID3D12Resource* const so_zero = direct ? wrap_buffers.upload.get() : so_cap.zero.get();
    struct SoSigCache {
        std::vector<uint32_t> attrs;
        std::vector<D3D12_SO_DECLARATION_ENTRY> decl;
        uint32_t stride = 0;
        bool valid = false;
    };
    static std::unordered_map<uint64_t, SoSigCache> so_sigs;
    auto& sig_entry = so_sigs[d.p->key];
    if (!sig_entry.valid) {
        std::vector<InputSignature> sig;
        if (!dxil_input_signature(d.p->stages[1].dxil, sig)) {
            logf("d3d12: SO capture: program %016llx: its fragment DXIL has no input signature",
                 (unsigned long long)d.p->key);
            return false;
        }
        for (const InputSignature& in : sig)
            if (in.name == "TEXCOORD" && in.index < 32) sig_entry.attrs.push_back(in.index);
        static const bool log_so_attrs = env_on("RX_D3D12_LOG_SO_ATTRS");
        if (log_so_attrs) {
            std::string s;
            for (const InputSignature& in : sig) {
                char b[96];
                snprintf(b, sizeof b, " %s[%u] sys%u reg%u", in.name.c_str(), in.index, in.system, in.reg);
                s += b;
            }
            logf("d3d12: SO capture: program %016llx inputs:%s", (unsigned long long)d.p->key, s.c_str());
        }
        std::sort(sig_entry.attrs.begin(), sig_entry.attrs.end());
        sig_entry.attrs.erase(std::unique(sig_entry.attrs.begin(), sig_entry.attrs.end()), sig_entry.attrs.end());
        sig_entry.stride = (uint32_t)(1 + sig_entry.attrs.size()) * 16;
        sig_entry.decl.push_back({0, "SV_Position", 0, 0, 4, 0});
        for (uint32_t at : sig_entry.attrs) sig_entry.decl.push_back({0, "TEXCOORD", at, 0, 4, 0});
        sig_entry.valid = true;
    }
    const uint32_t stride = sig_entry.stride;
    const uint64_t records = (uint64_t)d.count * d.instances;
    if (!records || records * stride > so_size) {
        logf("d3d12: SO capture: program %016llx: %llu records of %u bytes do not fit in %llu bytes",
             (unsigned long long)d.p->key, (unsigned long long)records, stride, (unsigned long long)so_size);
        return false;
    }
    static std::unordered_map<ID3D12PipelineState*, ID3D12PipelineState*> so_pipes_fast;
    ID3D12PipelineState* so_pso = nullptr;
    if (d.normal_pso) {
        if (const auto fit = so_pipes_fast.find(d.normal_pso); fit != so_pipes_fast.end()) so_pso = fit->second;
    }
    if (!so_pso) {
        uint32_t stride_word = stride;
        D3D12_STREAM_OUTPUT_DESC so{};
        so.pSODeclaration = sig_entry.decl.data();
        so.NumEntries = (UINT)sig_entry.decl.size();
        so.pBufferStrides = &stride_word;
        so.NumStrides = 1;
        so.RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = root_graphics.get();
        pd.VS = {d.p->stages[0].dxil.data(), (UINT)d.p->stages[0].dxil.size()};
        pd.StreamOutput = so;
        pd.BlendState = d.fx->blend;
        pd.SampleMask = d.fx->sample_mask;
        pd.RasterizerState = d.fx->raster;
        pd.DepthStencilState = d.fx->depth;
        pd.InputLayout = {d.il->e, d.il->n};
        pd.IBStripCutValue = d.fx->strip_cut;
        pd.PrimitiveTopologyType = d.fx->topology_type;
        pd.NumRenderTargets = d.tg->nrt;
        for (UINT i = 0; i < d.tg->nrt && i < 8; i++) pd.RTVFormats[i] = d.tg->rtv[i];
        pd.DSVFormat = d.tg->dsv;
        pd.SampleDesc.Count = (UINT)d.tg->samples;
        pd.SampleDesc.Quality = 0;
        static std::map<std::pair<uint64_t, uint64_t>, ID3D12PipelineState*> so_pipes;
        const PipeKey pk = pipe_key(pd);
        const auto cached = so_pipes.find({pk.a, pk.b});
        if (cached != so_pipes.end()) {
            so_pso = cached->second;
        } else {
            Ref<ID3D12PipelineState> made;
            bool stored = false;
            const HRESULT hr = make_pipeline(pd, made, &stored);
            if (FAILED(hr)) {
                logf("d3d12: SO capture: program %016llx: the stream-output pipeline failed (%#lx)",
                     (unsigned long long)d.p->key, (unsigned long)hr);
                return false;
            }
            so_pso = made.p;
            so_pso->AddRef();
            so_pipes.emplace(std::make_pair(pk.a, pk.b), so_pso);
        }
        if (d.normal_pso) so_pipes_fast[d.normal_pso] = so_pso;
    }
    if (direct) {
        buffer_use(d.l, wrap_buffers.so_counter.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        d.l->CopyBufferRegion(wrap_buffers.so_counter.get(), 0, so_zero, 0, 8);
        buffer_use(d.l, wrap_buffers.so_counter.get(), D3D12_RESOURCE_STATE_STREAM_OUT);
        buffer_use(d.l, so_dst, D3D12_RESOURCE_STATE_STREAM_OUT);
    } else {
        buffer_use(d.l, so_dst, D3D12_RESOURCE_STATE_COPY_DEST);
        d.l->CopyBufferRegion(so_dst, so_size, so_zero, 0, 8);
        buffer_use(d.l, so_dst, D3D12_RESOURCE_STATE_STREAM_OUT);
    }
    set_pso(d.l, so_pso);
    D3D12_STREAM_OUTPUT_BUFFER_VIEW view{};
    view.BufferLocation = so_dst->GetGPUVirtualAddress();
    view.SizeInBytes = (so_size / stride) * stride;
    view.BufferFilledSizeLocation =
        direct ? wrap_buffers.so_counter->GetGPUVirtualAddress() : (so_dst->GetGPUVirtualAddress() + so_size);
    d.l->SOSetTargets(0, 1, &view);
    if (d.indexed)
        d.l->DrawIndexedInstanced(d.count, d.instances, 0, (INT)d.base_vertex, d.base_instance);
    else
        d.l->DrawInstanced(d.count, d.instances, d.start, d.base_instance);
    d.l->SOSetTargets(0, 0, nullptr);
    if (d.restore_pso) set_pso(d.l, d.normal_pso);
    const bool log_so = so_capture_want(*d.p);
    if (log_so && (so_cap.seen || so_capture_buffers())) {
        buffer_use(d.l, so_dst, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d.l->CopyBufferRegion(so_cap.seen.get(), 0, so_dst, 0, records * stride);
        buffer_use(d.l, so_dst, D3D12_RESOURCE_STATE_STREAM_OUT);
        so_capture_attrs = sig_entry.attrs;
        so_capture_count = (uint32_t)records;
        so_capture_stride = stride;
        so_capture_pending.store(true);
        logf("d3d12: SO capture: program %016llx, %u records, stride %u, %zu attributes", (unsigned long long)d.p->key,
             so_capture_count, stride, so_capture_attrs.size());
    }
    SoGeometry& geom = so_geoms[d.p->key];
    geom.count = (uint32_t)records;
    geom.stride = stride;
    if (geom.attrs != sig_entry.attrs) geom.attrs = sig_entry.attrs;
    if (direct) {
        for (auto& kv : so_geoms) {
            if (kv.first != d.p->key) kv.second.ready = false;
        }
        geom.offset = 0;
        geom.alloc_bytes = (records * stride + 15ull) & ~15ull;
        geom.has_offset = true;
        geom.ready = true;
        so_pending_key = 0;
    } else {
        geom.ready = false;
        so_pending_key = d.p->key;
    }
    return true;
}

/// A raw view of a whole buffer at heap slot `slot` (one of kReservedViews, not the ring's)
void whole_view(ID3D12Resource* r, uint64_t bytes, uint64_t slot) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = (UINT)(bytes / 4);
    u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    view_uav(r, nullptr, &u, {view_cpu.ptr + (SIZE_T)slot * view_step});
}

/// The records buffer, and a payload buffer of `payload` bytes at least: made again larger when it is not, once the GPU is idle
/// (the draws in flight read the old one through the same view)
uint64_t fallback_records_bytes() {
    using namespace Shader::Backend::SPIRV;
    return MeshFallbackRecordsBytes() + (MeshFallbackCounters() ? WARP_COUNTER_BYTES : 0);
}

bool fallback_ready(uint64_t payload) {
    using namespace Shader::Backend::SPIRV;
    static_assert(MESH_FALLBACK_DRAW_WORD == 0 && MESH_FALLBACK_ALLOC_WORD == 4 && MESH_FALLBACK_DISPATCH_WORD == 5 &&
                      MESH_FALLBACK_HEADER_WORDS == 8 && kOnesAt == MESH_FALLBACK_HEADER_WORDS * 4,
                  "the records' header as the template has it");
    translator_init();
    if (!fb.tried) {
        fb.tried = true;
        const uint64_t bytes = fallback_records_bytes();
        if (!make_buffer(fb.records, bytes, D3D12_HEAP_TYPE_DEFAULT, "CreateCommittedResource (the mesh draws' records)") ||
            !make_buffer(fb.consts, 256, D3D12_HEAP_TYPE_UPLOAD, "CreateCommittedResource (the mesh draws' header)"))
            return fb.records.reset(), fb.consts.reset(), false;
        uint32_t* w = nullptr;
        const D3D12_RANGE none{0, 0};
        if (!device_ok(fb.consts->Map(0, &none, reinterpret_cast<void**>(&w)), "Map (the mesh draws' header)"))
            return fb.records.reset(), fb.consts.reset(), false;
        std::memcpy(w, kHeaderTemplate, sizeof kHeaderTemplate);
        fb.consts->Unmap(0, nullptr);
        whole_view(fb.records.get(), bytes, kRecordsView);
        logf("d3d12: mesh draws: Eden's compute fallback, a %llu MB records buffer", (unsigned long long)(bytes >> 20));
    }
    if (!fb.records) return false;
    if (fb.payload_bytes >= payload) return true;
    const uint64_t fb_min = (uint64_t)std::clamp(env_int("RX_D3D12_FB_PAYLOAD_MB", 16), 4, 64) << 20;
    const uint64_t bytes = std::max<uint64_t>((payload + (1ull << 20) - 1) & ~((1ull << 20) - 1), fb_min);
    if (fb.payload) {
        const int64_t t0 = work_clock();
        gpu_wait(cmd_flush(), true);
        work_add(kWorkRingWait, work_clock() - t0);
    }
    fb.payload_bytes = 0;
    if (!make_buffer(fb.payload, bytes, D3D12_HEAP_TYPE_DEFAULT, "CreateCommittedResource (the mesh draws' payloads)")) return false;
    fb.payload_bytes = bytes;
    whole_view(fb.payload.get(), bytes, kPayloadView);
    logf("d3d12: mesh draws: a %llu MB payload buffer", (unsigned long long)(bytes >> 20));
    return true;
}

void uav_barrier(ID3D12GraphicsCommandList* l) {
    count_barriers(kBarrierUav, 1);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    l->ResourceBarrier(1, &b);
}

/// A compute stage's group counts in the runtime data (spirv_to_dxil's NumWorkgroups): a direct dispatch's (an indirect one sets
/// them from its arguments)
void compute_runtime(ID3D12GraphicsCommandList* l, uint32_t x, uint32_t y, uint32_t z) {
    dxil_spirv_compute_runtime_data rt{};
    rt.group_count_x = x, rt.group_count_y = y, rt.group_count_z = z;
    uint32_t words[kRuntimeWords]{};
    static_assert(sizeof rt <= sizeof words, "the runtime data in its root constants");
    std::memcpy(words, &rt, sizeof rt);
    l->SetComputeRoot32BitConstants(1, kRuntimeWords, words, 0);
}

bool wrap_buffers_ready() {
    if (wrap_buffers.ready) return true;
    if (wrap_buffers.failed) return false;
    static const bool so_full = env_on("RX_D3D12_SO_FULL");
    const bool full = so_full || (dev.caps.wave_min < 32 && wave16_renderer_selected());
    const uint64_t groups = full ? kWrapChunkGroups : 1;
    wrap_buffers.vertex_offset = 0;
    wrap_buffers.record_alloc = full ? groups * kWrapRecordBytes : kWrapBufferBytes;
    wrap_buffers.geometry_bytes = full ? (32ull << 20) : (4ull << 20);
    wrap_buffers.output_bytes = full ? groups * kWrapOutputBytes : kWrapOutputBytes;
    wrap_buffers.valid_bytes = full ? groups * kWrapValidBytes : kWrapValidBytes;
    wrap_buffers.bitset_bytes = full ? groups * kWrapTriWords * 4ull : 4ull;
    if (!make_buffer(wrap_buffers.records, wrap_buffers.record_alloc, D3D12_HEAP_TYPE_DEFAULT, "the wrapped fragment's records") ||
        !make_buffer(wrap_buffers.geometry, wrap_buffers.geometry_bytes, D3D12_HEAP_TYPE_DEFAULT, "the wrapped fragment's vertex records") ||
        !make_buffer(wrap_buffers.so_counter, 256, D3D12_HEAP_TYPE_DEFAULT, "the wrapped fragment's SO counter") ||
        !make_buffer(wrap_buffers.outputs, wrap_buffers.output_bytes, D3D12_HEAP_TYPE_DEFAULT, "the wrapped fragment's outputs") ||
        !make_buffer(wrap_buffers.valid, wrap_buffers.valid_bytes, D3D12_HEAP_TYPE_DEFAULT, "the wrapped fragment's validity") ||
        !make_buffer(wrap_buffers.bitset, wrap_buffers.bitset_bytes, D3D12_HEAP_TYPE_DEFAULT, "the wrapped fragment's tile bits") ||
        !make_buffer(wrap_buffers.upload, kWrapRecordBytes, D3D12_HEAP_TYPE_UPLOAD, "the wrapped fragment's zero records")) {
        wrap_buffers.failed = true;
        logf("d3d12: wrapped fragment: buffers could not be made");
        return false;
    }
    logf("d3d12: wrapped fragment: records %#llx (%llu MB), geometry %#llx (%llu MB), bits %#llx (%llu MB)",
         (unsigned long long)wrap_buffers.records->GetGPUVirtualAddress(), (unsigned long long)(wrap_buffers.record_alloc >> 20),
         (unsigned long long)wrap_buffers.geometry->GetGPUVirtualAddress(), (unsigned long long)(wrap_buffers.geometry_bytes >> 20),
         (unsigned long long)wrap_buffers.bitset->GetGPUVirtualAddress(), (unsigned long long)(wrap_buffers.bitset_bytes >> 20));
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        const auto at = [&](uint64_t k) {
            return D3D12_CPU_DESCRIPTOR_HANDLE{view_cpu.ptr + (SIZE_T)(kWrapViews + k) * view_step};
        };
        u.Buffer.NumElements = (UINT)(wrap_buffers.geometry_bytes / 4);
        view_uav(wrap_buffers.geometry.get(), nullptr, &u, at(0));
        u.Buffer.NumElements = (UINT)(wrap_buffers.bitset_bytes / 4);
        view_uav(wrap_buffers.bitset.get(), nullptr, &u, at(1));
        u.Buffer.NumElements = (UINT)(wrap_buffers.record_alloc / 4);
        view_uav(wrap_buffers.records.get(), nullptr, &u, at(2));
        u.Buffer.NumElements = (UINT)(wrap_buffers.geometry_bytes / 4);
        view_uav(wrap_buffers.geometry.get(), nullptr, &u, at(3));
    }
    void* p = nullptr;
    const D3D12_RANGE none{0, 0};
    if (FAILED(wrap_buffers.upload->Map(0, &none, &p)) || !p) {
        wrap_buffers.failed = true;
        logf("d3d12: wrapped fragment: zero records could not be mapped");
        return false;
    }
    std::memset(p, 0, (size_t)kWrapRecordBytes);
    wrap_buffers.upload->Unmap(0, nullptr);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = kWrapRecordBytes;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const D3D12_RANGE all{0, (SIZE_T)kWrapRecordBytes};
    void* seen = nullptr;
    if (FAILED(dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(wrap_buffers.seen.put()))) ||
        FAILED(wrap_buffers.seen->Map(0, &all, &seen))) {
        wrap_buffers.failed = true;
        logf("d3d12: wrapped fragment: the records readback could not be made");
        return false;
    }
    wrap_buffers.seen_map = static_cast<const float*>(seen);
    wrap_buffers.ready = true;
    logf("d3d12: wrapped fragment: records, output and validity buffers made%s",
         full ? " for the full tile grid" : "");
    return true;
}

// The compute rasteriser's own depth buffer, one R32_FLOAT array per 2D depth target. The game's
// depth target is a depth-stencil resource (no typed UAV), so a depth-writing 2D draw cannot write
// it from a compute pass. Tests and writes use this array; the game's depth target stays untouched
// for the draws that still run on the graphics path. Clears of the game's depth target clear it too.
struct PrivateDepth {
    Ref<ID3D12Resource> buf;
    uint32_t width = 0, height = 0;
    uint64_t table = 0;   // (four reserved views: geometry, bits, records, depth)
    uint64_t synced_seq = ~0ull;
};
std::map<Target*, PrivateDepth> private_depths;
std::map<Target*, float> depth_clear_values;
std::set<Target*> depth_write_targets;
std::vector<uint64_t> private_depth_free_tables;
uint64_t private_depths_made = 0;

void compute_depth_target_freed_impl(Target* t) {
    if (!t) return;
    if (const auto it = private_depths.find(t); it != private_depths.end()) {
        private_depth_free_tables.push_back(it->second.table);
        private_depths.erase(it);
    }
    depth_clear_values.erase(t);
    depth_write_targets.erase(t);
    depth_write_seq.erase(t);
}

void private_depth_clear_now(ID3D12GraphicsCommandList* l, PrivateDepth& d, float depth) {
    const SIZE_T cpu = (SIZE_T)(d.table + 3) * view_step, gpu = (SIZE_T)(d.table + 3) * view_step;
    uint32_t bits = 0;
    std::memcpy(&bits, &depth, sizeof bits);
    const UINT value[4] = {bits, bits, bits, bits};
    l->ClearUnorderedAccessViewUint({view_gpu.ptr + gpu}, {view_cpu.ptr + cpu}, d.buf.get(), value, 0, nullptr);
    uav_barrier(l);
}

PrivateDepth* private_depth_for(Target* t, ID3D12GraphicsCommandList* l) {
    if (!t || !t->depth || !t->d.width || !t->d.height || t->d.target != NVN_TEXTURE_TARGET_2D ||
        t->d.samples > 1 || t->levels != 1 || t->d.depth != 1 || !wrap_buffers.ready)
        return nullptr;
    const auto it = private_depths.find(t);
    if (it != private_depths.end() && it->second.width == t->d.width && it->second.height == t->d.height)
        return &it->second;
    const bool have_existing = it != private_depths.end();
    if (!have_existing && private_depth_free_tables.empty() && private_depths_made >= kMaxPrivateDepths) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: compute depth: too many depth targets (%llu)", (unsigned long long)private_depths_made);
        return nullptr;
    }
    auto [slot, inserted] = private_depths.try_emplace(t);
    PrivateDepth& d = slot->second;
    if (inserted || d.width != t->d.width || d.height != t->d.height) {
        if (!make_buffer(d.buf, (uint64_t)t->d.width * t->d.height * 4ull, D3D12_HEAP_TYPE_DEFAULT,
                         "the compute rasteriser's depth"))
            return nullptr;
        d.width = t->d.width, d.height = t->d.height;
        d.synced_seq = ~0ull;
        if (inserted) {
            if (!private_depth_free_tables.empty()) {
                d.table = private_depth_free_tables.back();
                private_depth_free_tables.pop_back();
            } else {
                d.table = kPrivateDepthViews + 4ull * private_depths_made++;
            }
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        const auto at = [&](uint64_t k) {
            return D3D12_CPU_DESCRIPTOR_HANDLE{view_cpu.ptr + (SIZE_T)(d.table + k) * view_step};
        };
        u.Buffer.NumElements = (UINT)(wrap_buffers.geometry_bytes / 4);
        view_uav(wrap_buffers.geometry.get(), nullptr, &u, at(0));
        u.Buffer.NumElements = (UINT)(wrap_buffers.bitset_bytes / 4);
        view_uav(wrap_buffers.bitset.get(), nullptr, &u, at(1));
        u.Buffer.NumElements = (UINT)(wrap_buffers.record_alloc / 4);
        view_uav(wrap_buffers.records.get(), nullptr, &u, at(2));
        u.Buffer.NumElements = (UINT)((uint64_t)t->d.width * t->d.height);
        view_uav(d.buf.get(), nullptr, &u, at(3));
        if (l) {
            buffer_use(l, d.buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            float clear = 0.0f;
            if (const auto c = depth_clear_values.find(t); c != depth_clear_values.end()) clear = c->second;
            private_depth_clear_now(l, d, clear);
        }
        logf("d3d12: compute depth: %ux%u buffer %#llx, table %llu", t->d.width, t->d.height,
             (unsigned long long)d.buf->GetGPUVirtualAddress(), (unsigned long long)d.table);
    }
    return &d;
}

void compute_depth_clear_impl(Target* t, uint32_t level, float depth) {
    if (!t || !t->depth || t->d.target != NVN_TEXTURE_TARGET_2D || t->d.samples > 1 || level != 0 || t->levels != 1)
        return;
    depth_clear_values[t] = depth;
    static std::atomic<int> told{0};
    if (told++ < 8)
        logf("d3d12: compute depth clear: target %#llx fmt %d levels %u depth %f", (unsigned long long)t->gpu,
             (int)t->format, t->levels, depth);
    const auto it = private_depths.find(t);
    if (it == private_depths.end()) return;
    if (ID3D12GraphicsCommandList* l = cmd()) {
        set_heaps(l);
        buffer_use(l, it->second.buf.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        private_depth_clear_now(l, it->second, depth);
        it->second.synced_seq = depth_write_seq[t];
    }
}

bool wrap_view_fill(const Program& p, Tables& t) {
    if (!wrap_buffers.ready || p.stages.size() < 2) return false;
    const uint32_t base = p.stages[1].count[kUav];
    const uint32_t added = p.compute_fragment.count[kUav] > base ? p.compute_fragment.count[kUav] - base : 0;
    if (!added || added > 3 || base + added > t.n[kUav]) return false;
    const uint64_t uav0 = t.first + t.n[kCbv] + t.n[kSrv];
    for (uint32_t i = 0; i < added; i++) {
        ID3D12Resource* r = i == 0   ? wrap_buffers.records.get()
                            : i == 1 ? wrap_buffers.outputs.get()
                                     : wrap_buffers.valid.get();
        const uint64_t bytes = i == 0 ? wrap_buffers.record_alloc
                              : i == 1 ? wrap_buffers.output_bytes
                                       : wrap_buffers.valid_bytes;
        if (!r) return false;
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = (UINT)(bytes / 4);
        u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        view_uav(r, nullptr, &u, view_at(uav0 + base + i));
    }
    return true;
}

Pipe* raster_test_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(RASTER_TEST_COMP_SPV, sizeof RASTER_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment rasteriser test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 4 || prog.stages[0].count[kSrv] != 1 ||
                 prog.stages[0].count[kSampler] != 1) {
            logf("d3d12: fragment rasteriser test pass has an unexpected resource layout");
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment rasteriser test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

Pipe* bin_test_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(FRAGMENT_BIN_TEST_COMP_SPV, sizeof FRAGMENT_BIN_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment binning test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 2) {
            logf("d3d12: fragment binning test pass has an unexpected resource layout (%u UAVs)",
                 prog.stages.empty() ? 0u : prog.stages[0].count[kUav]);
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment binning test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

bool dispatch_wrapped_fragment(ID3D12GraphicsCommandList* l, const Program& p, const Tables& t, const uint32_t* push,
                               const D3D12_VIEWPORT& vp, int triangle, bool front_ccw, uint32_t cull_mode,
                               Target* depth_target, bool depth_test, bool depth_write, uint32_t depth_func,
                               float depth_near, float depth_far, uint32_t tri_offset,
                               const DrawTargets* resolve_tg, int resolve_kind) {
    if (!wrap_buffers.ready || !root_compute) return false;
    if (p.stages.size() < 2) return false;
    const uint32_t base = p.stages[1].count[kUav];
    if (base >= t.n[kUav]) return false;
    SoGeometry* geom = nullptr;
    if (const auto it = so_geoms.find(p.key); it != so_geoms.end()) geom = &it->second;
    bool use_so = geom && (geom->ready || so_pending_key == p.key) && geom->count >= 3 && geom->stride >= 16;
    if (use_so && geom->attrs.size() > 18) use_so = false;
    for (size_t i = 0; use_so && i < geom->attrs.size(); i++)
        if (geom->attrs[i] != i) use_so = false;
    if (use_so && !geom->ready) {
        const uint64_t bytes = (uint64_t)geom->count * geom->stride;
        if (bytes > wrap_buffers.geometry_bytes) {
            static std::atomic<int> told{0};
            if (told++ < 8)
                logf("d3d12: wrapped fragment %016llx: geometry too large (%llu > %llu bytes)",
                     (unsigned long long)p.key, (unsigned long long)bytes, (unsigned long long)wrap_buffers.geometry_bytes);
            return false;
        }
        for (auto& kv : so_geoms) {
            if (kv.first != p.key) kv.second.ready = false;
        }
        geom->offset = 0;
        geom->alloc_bytes = (bytes + 15ull) & ~15ull;
        geom->has_offset = true;
    }
    const bool is_peel = (triangle == -3);
    const bool is_tiled = (triangle == -2 || is_peel);
    if (!use_so && (is_tiled || triangle >= 0 || (dev.caps.wave_min < 32 && wave16_renderer_selected()))) {
        static std::atomic<int> told{0};
        if (told++ < 8)
            logf("d3d12: wrapped fragment %016llx: skipped (no valid SO geometry; attrs=%zu)",
                 (unsigned long long)p.key, geom ? geom->attrs.size() : 0);
        return false;
    }
    const uint32_t tiles_x = std::max(1u, (uint32_t)std::ceil(vp.Width / 8.0));
    const uint32_t tiles_y = std::max(1u, (uint32_t)std::ceil(vp.Height / 4.0));
    static const bool so_full_env = env_on("RX_D3D12_SO_FULL");
    const bool full = use_so && (so_full_env || (dev.caps.wave_min < 32 && wave16_renderer_selected()));
    const uint32_t total_groups = full ? std::min<uint32_t>(tiles_x * tiles_y, (uint32_t)kWrapMaxGroups) : 1u;
    bool fresh = false;
    Pipe* pe = stage_pipeline(p.compute_fragment, p.key, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 8) logf("d3d12: wrapped fragment %016llx: no compute pipeline for dispatch", (unsigned long long)p.key);
        return false;
    }
    uint32_t batch_vert_off_vec4 = use_so ? (uint32_t)(geom->offset / 16) : 0u;
    uint32_t batch_vert_count = use_so ? geom->count : 0u;
    uint32_t tri_count = 0;
    uint32_t words = 0;
    const bool run_bin = is_tiled && full && wrap_buffers.bitset;
    if (run_bin) {
        const uint32_t total_tris = (uint32_t)(geom->count / 3u);
        if (tri_offset >= total_tris) return false;
        tri_count = std::min<uint32_t>(total_tris - tri_offset, kWrapMaxTriangles);
        if (!tri_count) return false;
        batch_vert_off_vec4 = (uint32_t)(geom->offset / 16) + tri_offset * 3u * (geom->stride / 16);
        batch_vert_count = tri_count * 3u;
        words = (tri_count + 31u) / 32u;
        const uint32_t max_chunk = std::min<uint32_t>(total_groups, (uint32_t)kWrapChunkGroups);
        if ((uint64_t)max_chunk * words * 4 > wrap_buffers.bitset_bytes) {
            static std::atomic<int> told{0};
            if (told++ < 8)
                logf("d3d12: wrapped fragment %016llx: its %u triangles do not fit the tile bitset (%llu words)",
                     (unsigned long long)p.key, tri_count, (unsigned long long)max_chunk * words);
            return false;
        }
    }
    Pipe* bp = run_bin ? bin_test_pipeline() : nullptr;
    if (run_bin && !bp) return false;
    Pipe* rp = raster_test_pipeline();
    if (!rp) return false;
    set_heaps(l);
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    PrivateDepth* pd = nullptr;
    bool use_game_depth = false;
    uint64_t depth_slot = ~0ull;
    if (depth_target) {
        static const bool force_private_depth = env_on("RX_D3D12_FORCE_PRIVATE_DEPTH");
        const bool need_private = depth_write || force_private_depth;
        if (need_private) {
            pd = private_depth_for(depth_target, l);
            if (!pd) {
                static std::atomic<int> told{0};
                if (told++ < 8)
                    logf("d3d12: wrapped fragment %016llx: no private depth buffer for its depth target",
                         (unsigned long long)p.key);
                return false;
            }
            if (depth_write) depth_write_targets.insert(depth_target);
        } else {
            use_game_depth = true;
            if (!t.n[kSampler]) {
                static std::atomic<int> told{0};
                if (told++ < 8)
                    logf("d3d12: wrapped fragment %016llx: a depth-tested draw has no sampler for the rasteriser's depth read",
                         (unsigned long long)p.key);
                return false;
            }
            depth_slot = views.alloc(1, 1);
            if (!depth_srv(depth_target, view_at(depth_slot))) {
                static std::atomic<int> told{0};
                if (told++ < 8)
                    logf("d3d12: wrapped fragment %016llx: its depth target cannot be an SRV for the rasteriser's depth test",
                         (unsigned long long)p.key);
                return false;
            }
        }
    }
    if (!wrap_buffers.copied) {
        buffer_use(l, wrap_buffers.records.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(wrap_buffers.records.get(), 0, wrap_buffers.upload.get(), 0, kWrapRecordBytes);
        wrap_buffers.copied = true;
    }
    if (use_so && !geom->ready) {
        buffer_use(l, wrap_buffers.geometry.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        buffer_use(l, so_cap.buf.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(wrap_buffers.geometry.get(), geom->offset, so_cap.buf.get(), 0,
                            (uint64_t)geom->count * geom->stride);
        geom->ready = true;
        so_pending_key = 0;
    }
    const D3D12_GPU_DESCRIPTOR_HANDLE wrap_table{view_gpu.ptr + (SIZE_T)kWrapViews * view_step};
    const D3D12_GPU_DESCRIPTOR_HANDLE raster_table =
        pd ? D3D12_GPU_DESCRIPTOR_HANDLE{view_gpu.ptr + (SIZE_T)pd->table * view_step} : wrap_table;
    buffer_use(l, wrap_buffers.records.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    buffer_use(l, wrap_buffers.geometry.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    buffer_use(l, wrap_buffers.outputs.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    buffer_use(l, wrap_buffers.valid.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (wrap_buffers.bitset) buffer_use(l, wrap_buffers.bitset.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (pd) {
        const uint64_t cur_seq = depth_write_seq[depth_target];
        if (pd->synced_seq != cur_seq) {
            const uint64_t sync_slot = views.alloc(1, 1);
            if (depth_srv(depth_target, view_at(sync_slot))) {
                set_pso(l, rp->pso.get());
                uint32_t sp[kPushWords]{};
                sp[0] = 4u;
                sp[4] = pd->height;
                const float sv[4] = {0.0f, 0.0f, (float)pd->width, (float)pd->height};
                std::memcpy(&sp[6], sv, sizeof sv);
                sp[18] = pd->width;
                const uint32_t sg = ((pd->width + 7u) / 8u) * ((pd->height + 3u) / 4u);
                l->SetComputeRootDescriptorTable(3, view_gpu_at(sync_slot));
                l->SetComputeRootDescriptorTable(
                    5, {samp_gpu.ptr + (UINT64)(t.n[kSampler] ? t.samplers : 0u) * samp_step});
                l->SetComputeRootDescriptorTable(4, {view_gpu.ptr + (SIZE_T)pd->table * view_step});
                for (uint32_t off = 0; off < sg; off += (uint32_t)kWrapChunkGroups) {
                    const uint32_t chunk = std::min<uint32_t>(sg - off, (uint32_t)kWrapChunkGroups);
                    sp[21] = off;
                    l->SetComputeRoot32BitConstants(0, kPushWords, sp, 0);
                    compute_runtime(l, chunk, 1, 1);
                    l->Dispatch(chunk, 1, 1);
                }
                uav_barrier(l);
                pd->synced_seq = cur_seq;
            }
        }
    }
    const bool has_demote =
        p.stages.size() >= 2 && p.compute_fragment.count[kUav] > p.stages[1].count[kUav] + 2u;
    const bool defer_depth_write = depth_write && has_demote && pd != nullptr;
    static const float equal_eps = [] {
        const char* e = getenv("RX_D3D12_DEPTH_EPS");
        return (e && *e) ? strtof(e, nullptr) : 1e-4f;
    }();
    static const uint32_t peel_cap = (uint32_t)std::max(1, env_int("RX_D3D12_PEEL_LAYERS", 8));
    for (uint32_t group_offset = 0; group_offset < total_groups; group_offset += (uint32_t)kWrapChunkGroups) {
        const uint32_t groups = std::min<uint32_t>(total_groups - group_offset, (uint32_t)kWrapChunkGroups);
        if (run_bin) {
            const uint64_t total_words = (uint64_t)groups * words;
            set_pso(l, bp->pso.get());
            l->SetComputeRootDescriptorTable(4, wrap_table);
            uint32_t bin_push[kPushWords]{};
            if (wrap_buffers.bitset_dirty || is_peel) {
                bin_push[0] = 0u;
                bin_push[4] = (uint32_t)total_words;
                constexpr uint64_t kClearChunkWords = 32768ull * 32ull;
                for (uint64_t woff = 0; woff < total_words; woff += kClearChunkWords) {
                    const uint64_t wchunk = std::min<uint64_t>(total_words - woff, kClearChunkWords);
                    bin_push[12] = (uint32_t)woff;
                    l->SetComputeRoot32BitConstants(0, kPushWords, bin_push, 0);
                    l->Dispatch((uint32_t)((wchunk + 31u) / 32u), 1, 1);
                }
                uav_barrier(l);
            }
            wrap_buffers.bitset_dirty = is_peel;
            bin_push[0] = 1u;
            bin_push[1] = batch_vert_off_vec4;
            bin_push[2] = geom->stride / 16;
            bin_push[3] = tri_count;
            bin_push[4] = words;
            bin_push[5] = tiles_x;
            bin_push[6] = tiles_y;
            bin_push[7] = groups;
            const float v[4] = {vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height};
            std::memcpy(&bin_push[8], v, sizeof v);
            bin_push[12] = group_offset;
            l->SetComputeRoot32BitConstants(0, kPushWords, bin_push, 0);
            l->Dispatch((tri_count + 31u) / 32u, 1, 1);
            uav_barrier(l);
        }
        const uint32_t layers = (is_peel && full) ? std::min<uint32_t>(tri_count, peel_cap) : 1u;
        for (uint32_t layer = 0; layer < layers; ++layer) {
            set_pso(l, rp->pso.get());
            uint32_t raster_push[kPushWords]{};
            if (use_so) {
                if (is_peel) raster_push[0] = full ? 6u : 1u;
                else if (triangle == -2) raster_push[0] = full ? 3u : 1u;
                else raster_push[0] = triangle >= 0 ? 2u : 1u;
                raster_push[1] = batch_vert_off_vec4;
                raster_push[2] = geom->stride / 16;
                raster_push[3] = (uint32_t)geom->attrs.size();
                raster_push[4] = batch_vert_count;
                raster_push[5] = full ? 1u : 0u;
                const float v[4] = {vp.TopLeftX, vp.TopLeftY, vp.Width, vp.Height};
                std::memcpy(&raster_push[6], v, sizeof v);
                raster_push[10] = is_peel ? layer : (triangle >= 0 ? (uint32_t)triangle : 0u);
                raster_push[11] = front_ccw ? 1u : 0u;
                raster_push[12] = cull_mode;
            }
            raster_push[13] = depth_test ? 1u : 0u;
            raster_push[14] = depth_func;
            raster_push[17] = depth_write ? (defer_depth_write ? 2u : 1u) : 0u;
            raster_push[18] = pd ? pd->width : 0u;
            raster_push[19] = use_game_depth ? 1u : 0u;
            std::memcpy(&raster_push[15], &depth_near, sizeof depth_near);
            std::memcpy(&raster_push[16], &depth_far, sizeof depth_far);
            std::memcpy(&raster_push[20], &equal_eps, sizeof equal_eps);
            raster_push[21] = group_offset;
            l->SetComputeRoot32BitConstants(0, kPushWords, raster_push, 0);
            compute_runtime(l, groups, 1, 1);
            if (use_game_depth) {
                l->SetComputeRootDescriptorTable(3, view_gpu_at(depth_slot));
                l->SetComputeRootDescriptorTable(5, {samp_gpu.ptr + (UINT64)t.samplers * samp_step});
            }
            // (the rasteriser's geometry, record and tile-bit UAVs, then its private depth buffer)
            l->SetComputeRootDescriptorTable(4, raster_table);
            l->Dispatch(groups, 1, 1);
            uav_barrier(l);
            if (use_so && !wrap_buffers.seen_pending && group_offset == 0 && layer == 0) {
                buffer_use(l, wrap_buffers.records.get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
                l->CopyBufferRegion(wrap_buffers.seen.get(), 0, wrap_buffers.records.get(), 0, kWrapRecordBytes);
                buffer_use(l, wrap_buffers.records.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                wrap_buffers.seen_pending = true;
            }
            set_pso(l, pe->pso.get());
            l->SetComputeRoot32BitConstants(0, kPushWords, push, 0);
            compute_runtime(l, groups, 1, 1);
            set_stage_tables(l, true, 0, t);
            l->Dispatch(groups, 1, 1);
            uav_barrier(l);
            if (defer_depth_write) {
                set_pso(l, rp->pso.get());
                uint32_t dp[kPushWords]{};
                dp[0] = 5u;
                dp[4] = pd->height;
                dp[18] = pd->width;
                l->SetComputeRoot32BitConstants(0, kPushWords, dp, 0);
                compute_runtime(l, groups, 1, 1);
                l->SetComputeRootDescriptorTable(4, raster_table);
                l->Dispatch(groups, 1, 1);
                uav_barrier(l);
            }
            if (resolve_tg && resolve_kind) dispatch_compute_resolve(l, p, *resolve_tg, vp, resolve_kind, groups);
        }
    }
    static std::atomic<int> told{0};
    if (told++ < 8)
        logf("d3d12: fragment rasteriser test pass: wrote %u 8x4 tile(s) of records for program %016llx%s",
             total_groups, (unsigned long long)p.key, use_so ? " from the captured vertex records" : "");
    int left = wrap_budget().load();
    while (left > 0 && !wrap_budget().compare_exchange_weak(left, left - 1)) {}
    static std::atomic<int> told_wrap{0};
    if (told_wrap++ < 8)
        logf("d3d12: wrapped fragment %016llx: dispatched %u 32-lane workgroup(s) over the rasteriser's records",
             (unsigned long long)p.key, total_groups);
    return true;
}

Pipe* resolve_test_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(RESOLVE_TEST_COMP_SPV, sizeof RESOLVE_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment resolve test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 3) {
            logf("d3d12: fragment resolve test pass has an unexpected resource layout (%u UAVs)",
                 prog.stages.empty() ? 0u : prog.stages[0].count[kUav]);
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment resolve test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

Pipe* resolve_2d_test_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(RESOLVE_2D_TEST_COMP_SPV, sizeof RESOLVE_2D_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment 2D resolve test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 3) {
            logf("d3d12: fragment 2D resolve test pass has an unexpected resource layout (%u UAVs)",
                 prog.stages.empty() ? 0u : prog.stages[0].count[kUav]);
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment 2D resolve test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

Pipe* resolve_2d_overwrite_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(RESOLVE_2D_OVERWRITE_TEST_COMP_SPV, sizeof RESOLVE_2D_OVERWRITE_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment 2D overwrite resolve test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 3) {
            logf("d3d12: fragment 2D overwrite resolve test pass has an unexpected resource layout (%u UAVs)",
                 prog.stages.empty() ? 0u : prog.stages[0].count[kUav]);
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment 2D overwrite resolve test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

Pipe* resolve_2d_add_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(RESOLVE_2D_ADD_TEST_COMP_SPV, sizeof RESOLVE_2D_ADD_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment 2D additive resolve test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 3) {
            logf("d3d12: fragment 2D additive resolve test pass has an unexpected resource layout (%u UAVs)",
                 prog.stages.empty() ? 0u : prog.stages[0].count[kUav]);
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment 2D additive resolve test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

Pipe* resolve_2d_array_overwrite_pipeline() {
    static std::mutex mu;
    static Program prog;
    static bool tried = false, ok = false;
    std::lock_guard<std::mutex> g(mu);
    if (!tried) {
        tried = true;
        std::string why;
        ok = builtin_program(RESOLVE_2D_ARRAY_OVERWRITE_TEST_COMP_SPV,
                             sizeof RESOLVE_2D_ARRAY_OVERWRITE_TEST_COMP_SPV / 4, prog, why);
        if (!ok) logf("d3d12: fragment 2D-array overwrite resolve test pass does not translate: %s", why.c_str());
        else if (prog.stages.empty() || prog.stages[0].count[kUav] != 3) {
            logf("d3d12: fragment 2D-array overwrite resolve test pass has an unexpected resource layout (%u UAVs)",
                 prog.stages.empty() ? 0u : prog.stages[0].count[kUav]);
            ok = false;
        }
    }
    if (!ok) return nullptr;
    bool fresh = false;
    Pipe* pe = stage_pipeline(prog.stages[0], 0, true, &fresh);
    if (!pe || !compute_pipe_ready(*pe, fresh, true) || !pe->pso) {
        static std::atomic<int> told{0};
        if (told++ < 4) logf("d3d12: fragment 2D-array overwrite resolve test pass: no compute pipeline");
        return nullptr;
    }
    return pe;
}

Pipe* resolve_pipeline_for(int kind, bool is_array) {
    if (is_array) {
        if (kind == 3 || kind == 6) return resolve_2d_array_overwrite_pipeline();
        return nullptr;
    }
    if (kind == 1) return resolve_test_pipeline();
    if (kind == 2 || kind == 4 || kind == 7) return resolve_2d_test_pipeline();
    if (kind == 3 || kind == 6) return resolve_2d_overwrite_pipeline();
    if (kind == 5 || kind == 8) return resolve_2d_add_pipeline();
    return nullptr;
}

void dispatch_compute_resolve(ID3D12GraphicsCommandList* l, const Program& p, const DrawTargets& tg,
                              const D3D12_VIEWPORT& vp, int kind, uint32_t groups_override) {
    if (!wrap_buffers.ready || !root_compute || tg.nrt != 1 || !tg.ct[0]) return;
    Target* target = tg.ct[0];
    if (!target || !target->res || !target->uav) return;
    if (tg.ct_level[0] >= target->levels) return;
    const bool is_array = is_compute_resolve_array(target);
    if (is_array && tg.ct_layer[0] >= std::max(1u, target->d.depth)) return;
    if (kind == 1 && target->format != DXGI_FORMAT_R10G10B10A2_UNORM) return;
    if (kind >= 2 && target->format != DXGI_FORMAT_R11G11B10_FLOAT) return;
    Pipe* pe = resolve_pipeline_for(kind, is_array);
    if (!pe || !pe->pso) return;
    const uint32_t tiles_x = std::max(1u, (uint32_t)std::ceil(vp.Width / 8.0));
    const uint32_t tiles_y = std::max(1u, (uint32_t)std::ceil(vp.Height / 4.0));
    const uint32_t groups = groups_override ? groups_override
                                            : std::min<uint32_t>(tiles_x * tiles_y, (uint32_t)kWrapChunkGroups);
    const uint64_t slot = views.alloc(3, 1);
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    u.Buffer.NumElements = (UINT)(wrap_buffers.record_alloc / 4);
    view_uav(wrap_buffers.records.get(), nullptr, &u, view_at(slot));
    u.Buffer.NumElements = (UINT)(wrap_buffers.output_bytes / 4);
    view_uav(wrap_buffers.outputs.get(), nullptr, &u, view_at(slot + 1));
    D3D12_UNORDERED_ACCESS_VIEW_DESC tu{};
    tu.Format = target->format;
    if (kind == 1) {
        tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        tu.Texture3D.MipSlice = 0;
        tu.Texture3D.FirstWSlice = tg.ct_layer[0];
        tu.Texture3D.WSize = 1;
    } else if (is_array) {
        tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        tu.Texture2DArray.MipSlice = tg.ct_level[0];
        tu.Texture2DArray.FirstArraySlice = tg.ct_layer[0];
        tu.Texture2DArray.ArraySize = 1;
        tu.Texture2DArray.PlaneSlice = 0;
    } else {
        tu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        tu.Texture2D.MipSlice = tg.ct_level[0];
        tu.Texture2D.PlaneSlice = 0;
    }
    view_uav(target->res.get(), nullptr, &tu, view_at(slot + 2));
    target_level_state(target, tg.ct_level[0], 1, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    set_heaps(l);
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    set_pso(l, pe->pso.get());
    compute_runtime(l, groups, 1, 1);
    l->SetComputeRootDescriptorTable(4, view_gpu_at(slot));
    l->Dispatch(groups, 1, 1);
    uav_barrier(l);
    // (as a graphics draw's target: the GPU wrote it, so a later sampler must not upload the guest's
    // old texels over it; target_refresh checks drawn)
    target->drawn = true;
    target->e5 = false;
    target_rendered(target);
    static std::atomic<int> told{0};
    if (told++ < 8)
        logf("d3d12: compute resolve: program %016llx, %u groups to target %p (%#llx, res %p)", (unsigned long long)p.key,
             groups, (void*)target, (unsigned long long)target->gpu, (void*)target->res.get());
}

// doc: docs/d3d12.md#72-mesh-batches
// ---------------------------------------------------------------- mesh batches (RX_D3D12_MESH_BATCH)
// Mesh draws in a row of the stream, into the same targets, no stage of which writes memory, recorded by the fallback together
// (mesh_batch_emit): their headers and indirect counts, their task stages, the mesh stages' dispatches the task stages counted,
// the mesh stages, the draws' arguments, then the draws in the stream's order, one barrier between steps for them all. Drawn
// one at a time, each draw's five steps wait for each other: ~30 µs a draw on the B580 when it draws nothing (2026-11-21, 73
// mesh draws a frame at the save). Each member has records of its own (slot k's buffer, MESH_FALLBACK_RECORD_WORDS, as the
// shaders bound them) and its part of the batch's payload buffer. The batch waits while nothing else is recorded: cmd, cmd_open,
// cmd_flush and target_free record it first, so what comes after its draws in the stream comes after them on the list, and what
// came before them came before. What a member takes as it joins (its views and tables, its pools' states) records nothing; a
// take that records (a texture's upload, a transition, a live copy going back) records the batch before it.
struct MeshMember {
    const Program* p = nullptr;
    ID3D12PipelineState* pso = nullptr;   // (its draw's)
    ID3D12PipelineState* cs[2]{};         // (its task and mesh stages', or its mesh stage's)
    D3D_PRIMITIVE_TOPOLOGY topology{};
    Tables ct[2], gt[2];
    uint32_t push[kPushWords]{};
    bool search = false;               // (its draw's own rule: its loads search; one that does makes the batch's members all search)
    std::vector<std::pair<uint64_t, uint64_t>> clean;   // (RX_D3D12_GP_TABLE=3 and 4: the live copies its stages bound clean, as
                                                        // its push block was made: mesh_batch_emit looks at them again)
    Pipe* spipe = nullptr;             // (RX_D3D12_GP_TABLE=4: S's pipeline for its draw, null where S's code is T's)
    Pipe* scpipe[2]{};                 // (and for its task and mesh stages)
    bool indirect = false;
    uint32_t groups = 0, task_groups = 0;   // (a direct draw's workgroups, and its task stage's)
    ID3D12Resource* args = nullptr;         // (an indirect draw's {count, first}: where the GPU reads them)
    uint64_t arg_off = 0;
    DrawTargets g;                          // (as bound: bound_as's)
    BindKept bind;
    uint32_t slot = 0;                      // (its records: slot's buffer)
    uint64_t count_at = 0, dispatch_at = 0, draw_at = 0;   // (its slots of the indirect ring, as recorded)
};
struct MeshBatch {
    std::vector<MeshMember> m;
    uint64_t payload_used = 0;    // (bytes of the payload buffer its members took)
    BatchEnd end = kEndOther;     // (why mesh_batch_emit records it: other work, unless the next mesh draw's join says)
} mesh_batch;
Ref<ID3D12Resource> batch_records[kBatchSlots];   // (slot k's records: made when a batch first has k + 1 members)
uint32_t batch_slots_made = 0;
Ref<ID3D12Resource> batch_payload;
uint64_t batch_payload_bytes = 0;

/// RX_D3D12_MESH_BATCH=<n>: the mesh draws a batch holds at most (2 to kBatchSlots, 4 unset; 0 or 1: none batched), read once
/// a list, so HOS_AB may flip it. None while a diagnosis wants each draw on its own: the draw log, RX_D3D12_MARKERS=2,
/// RX_D3D12_SERIAL
uint32_t mesh_batch_most() {
    static const int env = env_int("RX_D3D12_MESH_BATCH", 4);   // (8 drew no faster, with twice the records: docs/d3d12.md)
    static const bool serial = env_on("RX_D3D12_SERIAL");
    static uint64_t at = ~0ull;
    static uint32_t n = 0;
    if (at != flushes) {
        at = flushes;
        const bool ab = host && host->ab_value;
        n = (uint32_t)std::clamp(ab ? host->ab_value("RX_D3D12_MESH_BATCH", env) : env, 0, (int)kBatchSlots);
    }
    return n >= 2 && !dlog && markers < 2 && !serial ? n : 0;
}

/// Whether a program's mesh draws may be batched: no stage of it writes memory (what a member reads is then what it read in the
/// stream's order: no member's stage writes it)
bool mesh_batchable(const Program& p) {
    for (const Stage& st : p.stages)
        if (stage_writes_memory(st)) return false;
    for (const Stage& st : p.mesh_cs)
        if (stage_writes_memory(st)) return false;
    return true;
}

/// The payload bytes a member's task stage writes (mesh_task: its map, then a payload a task workgroup that starts a slot;
/// emit_spirv_mesh.cpp TaskEpilogue): a direct draw's task workgroups only; 0 with no task stage
uint64_t member_payload(const Program& p, bool indirect, uint32_t task_groups) {
    using namespace Shader::Backend::SPIRV;
    if (!p.mesh_task) return 0;
    const uint64_t threads = std::max<uint64_t>(p.mesh_task_threads, 1);
    const uint64_t tasks = indirect ? (MESH_FALLBACK_CAPACITY + threads - 1) / threads : task_groups;
    return ((uint64_t)MESH_FALLBACK_CAPACITY + tasks * p.mesh_payload_words) * 4;
}

/// Slot k's records (their view at kBatchViews + k): made the first time a batch has k + 1 members. null: the device made none
ID3D12Resource* batch_slot(uint32_t k) {
    using namespace Shader::Backend::SPIRV;
    if (k >= kBatchSlots) return nullptr;
    translator_init();
    while (batch_slots_made <= k) {
        const uint64_t bytes = fallback_records_bytes();
        Ref<ID3D12Resource>& r = batch_records[batch_slots_made];
        if (!make_buffer(r, bytes, D3D12_HEAP_TYPE_DEFAULT, "CreateCommittedResource (a mesh batch's records)")) return nullptr;
        whole_view(r.get(), bytes, kBatchViews + batch_slots_made);
        batch_slots_made++;
        logf("d3d12: mesh batches: %u slots of records, %llu MB each", batch_slots_made, (unsigned long long)(bytes >> 20));
    }
    return batch_records[k].get();
}

/// The batch's payload buffer, `bytes` at least (its view at kBatchViews + kBatchSlots): made again larger when it is not, once
/// the GPU is idle (the batch waiting recorded first, cmd_flush). Before a draw's take: that sends the open list
bool batch_payload_ready(uint64_t bytes) {
    if (batch_payload_bytes >= bytes) return true;
    const uint64_t want = std::max<uint64_t>((bytes + (1ull << 20) - 1) & ~((1ull << 20) - 1), 64ull << 20);
    if (batch_payload) {
        const int64_t t0 = work_clock();
        gpu_wait(cmd_flush(), true);
        work_add(kWorkRingWait, work_clock() - t0);
    }
    batch_payload_bytes = 0;
    if (!make_buffer(batch_payload, want, D3D12_HEAP_TYPE_DEFAULT, "CreateCommittedResource (a mesh batch's payloads)")) return false;
    batch_payload_bytes = want;
    whole_view(batch_payload.get(), want, kBatchViews + kBatchSlots);
    logf("d3d12: mesh batches: a %llu MB payload buffer", (unsigned long long)(want >> 20));
    return true;
}

/// Whether a draw's targets are in the states binding them takes (bind_targets would record no transition): a member's draw
/// is recorded later, after what its stages read went to theirs
bool targets_ready(const DrawTargets& g, const Attachment& depth, bool depth_read) {
    for (UINT i = 0; i < g.nrt && i < 8; i++)
        if (g.ct[i] && !target_level_is(g.ct[i], g.ct_level[i], D3D12_RESOURCE_STATE_RENDER_TARGET)) return false;
    if (!g.ds) return true;
    const bool ro = depth_read && depth_view_read_only(depth).ptr;
    return target_level_is(g.ds, g.ds_level, ro ? kDepthSampled : D3D12_RESOURCE_STATE_DEPTH_WRITE);
}

/// A buffer's state on the open list as buffer_use keeps it (COMMON: none yet)
D3D12_RESOURCE_STATES buffer_state(ID3D12Resource* r) {
    const auto it = buffer_uses.find(r);
    return it != buffer_uses.end() && it->second.list == flushes ? it->second.state : D3D12_RESOURCE_STATE_COMMON;
}

/// Transitions and UAV barriers gathered for one ResourceBarrier call, each transition kept as buffer_use keeps it
struct Barriers {
    std::vector<D3D12_RESOURCE_BARRIER> b;
    void use(ID3D12Resource* r, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER x;
        if (buffer_transition(r, to, &x)) b.push_back(x);
    }
    void uav(ID3D12Resource* r) {
        count_barriers(kBarrierUav, 1);
        D3D12_RESOURCE_BARRIER x{};
        x.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        x.UAV.pResource = r;
        b.push_back(x);
    }
    void send(ID3D12GraphicsCommandList* l) {
        if (!b.empty()) l->ResourceBarrier((UINT)b.size(), b.data());
        b.clear();
    }
};

/// (mesh_one) A mesh draw joins the batch, its draw recorded later (mesh_batch_emit): the batch waiting is recorded first when
/// the draw's targets are not its, it holds `most`, or the payload buffer has no room left for the draw's `payload` bytes. x: all
/// but its slot and its records' and payload's pointers in its push block, set here. false: it did not join (no records for its
/// slot), and is drawn on its own
bool mesh_batch_join(MeshMember& x, uint32_t most, uint64_t payload) {
    using namespace Shader::Backend::SPIRV;
    MeshBatch& b = mesh_batch;
    if (!b.m.empty()) {
        const MeshMember& f = b.m.front();
        const bool same = f.g.nrt == x.g.nrt && !std::memcmp(f.g.rtvh, x.g.rtvh, sizeof(D3D12_CPU_DESCRIPTOR_HANDLE) * x.g.nrt) &&
                          (f.g.ds != nullptr) == (x.g.ds != nullptr) && (!x.g.ds || f.bind.dsv.ptr == x.bind.dsv.ptr);
        BatchEnd why = kBatchEnds;
        if (!same) why = kEndTargets;
        else if (b.m.size() >= most) why = kEndFull;
        else if (payload && ((b.payload_used + 255) & ~255ull) + payload > batch_payload_bytes) why = kEndPayload;
        if (why != kBatchEnds) b.end = why, mesh_batch_emit();
    }
    const uint32_t slot = (uint32_t)b.m.size();
    if (!batch_slot(slot)) return false;
    const uint64_t off = payload ? (b.payload_used + 255) & ~255ull : 0;
    if (payload) b.payload_used = off + payload;
    x.slot = slot;
    uint8_t* w = reinterpret_cast<uint8_t*>(x.push);
    const uint64_t pay = (kBatchViews + kBatchSlots) << 32 | off, rec = (kBatchViews + slot) << 32;
    std::memcpy(w + MESH_FALLBACK_PAYLOAD_PUSH_OFFSET, &pay, 8);
    std::memcpy(w + MESH_FALLBACK_RECORDS_PUSH_OFFSET, &rec, 8);
    b.m.push_back(x);
    mesh_batch_pending = true;
    return true;
}
// ---------------------------------------------------------------- the mesh draws' immediate writes

/// The open list as ID3D12GraphicsCommandList6 (WriteBufferImmediate): asked once a list
ID3D12GraphicsCommandList6* list6(ID3D12GraphicsCommandList* l) {
    static ID3D12GraphicsCommandList* asked = nullptr;
    static Ref<ID3D12GraphicsCommandList6> as6;
    if (l != asked) {
        asked = l;
        if (FAILED(l->QueryInterface(IID_PPV_ARGS(as6.put())))) as6.reset();
    }
    return as6.get();
}

/// (mesh_batch_emit, mesh_one) A mesh draw's header from its template and an indirect draw's {count, 1, 1}'s 1s, written by
/// the command processor with WriteBufferImmediate, all of a batch's in one call: a copy each from the template was a blit
/// (on the B580 about 4 us each, 0.3 ms a frame). Each buffer is in COPY_DEST, as for a copy. A driver without
/// WriteBufferImmediate (caps.write_immediate) gets those copies
struct Immediates {
    D3D12_WRITEBUFFERIMMEDIATE_PARAMETER w[kBatchSlots * (Shader::Backend::SPIRV::MESH_FALLBACK_HEADER_WORDS + 4)];
    UINT n = 0;
    struct Copy {
        ID3D12Resource* to;
        uint64_t at, from, bytes;   // (from: in fb.consts)
    };
    std::vector<Copy> copies;
    void header(ID3D12Resource* records) {
        if (!dev.caps.write_immediate) return copies.push_back({records, 0, 0, kOnesAt});   // (the header ends there)
        const D3D12_GPU_VIRTUAL_ADDRESS at = records->GetGPUVirtualAddress();
        for (uint32_t i = 0; i < Shader::Backend::SPIRV::MESH_FALLBACK_HEADER_WORDS; i++) w[n++] = {at + 4 * i, kHeaderTemplate[i]};
    }
    void ones(ID3D12Resource* ring, uint64_t slot) {   // (the {count, 1, 1} at slot and slot + 12)
        if (!dev.caps.write_immediate) {
            for (const uint64_t o : {4, 16}) copies.push_back({ring, slot + o, kOnesAt, 8});
            return;
        }
        const D3D12_GPU_VIRTUAL_ADDRESS at = ring->GetGPUVirtualAddress() + slot;
        for (const uint64_t o : {4, 8, 16, 20}) w[n++] = {at + o, 1};
    }
    void send(ID3D12GraphicsCommandList* l) {
        if (n) list6(l)->WriteBufferImmediate(n, w, nullptr), list_copied();
        n = 0;
        for (const Copy& c : copies) l->CopyBufferRegion(c.to, c.at, fb.consts.get(), c.from, c.bytes);
        if (!copies.empty()) list_copied();
        copies.clear();
    }
};

}  // namespace

void compute_depth_clear(Target* t, uint32_t level, float depth) { compute_depth_clear_impl(t, level, depth); }
void compute_depth_written(Target* t) { depth_write_seq[t]++; }
void compute_depth_target_freed(Target* t) { compute_depth_target_freed_impl(t); }

bool mesh_batch_pending = false;

// doc: docs/d3d12.md#72-mesh-batches
void mesh_batch_emit() {
    using namespace Shader::Backend::SPIRV;
    if (!mesh_batch_pending) return;
    mesh_batch_pending = false;   // (first: what is recorded below asks for the list)
    MeshBatch& b = mesh_batch;
    std::vector<MeshMember>& ms = b.m;
    const BatchEnd why = b.end;
    b.end = kEndOther;
    ID3D12GraphicsCommandList* l = ms.empty() ? nullptr : cmd();
    if (!l) {
        ms.clear(), b.payload_used = 0;
        return;
    }
    st_batches++, st_batched += (int64_t)ms.size(), st_batch_ends[why]++;
    set_heaps(l);
    const bool aside = diag_aside("the mesh fallback: its task and mesh stages");   // (RX_D3D12_GPU_TIMES: as one draw's)
    ID3D12Resource* const payloads = batch_payload.get();
    const auto records = [](const MeshMember& x) { return batch_records[x.slot].get(); };
    bool counts = false, tasks = false;
    for (const MeshMember& x : ms) counts |= x.indirect, tasks |= x.p->mesh_task;
    if (gp_decides()) {   // (RX_D3D12_GP_TABLE=3 and 4: side by side, one member that searches makes them all search)
        bool search = false;
        for (MeshMember& x : ms) {   // (a clean live copy a member bound, written since its push block was made: it searches)
            if (!x.search && list_switches().gp_draws == 0)
                for (const auto& [lo, hi] : x.clean)
                    if (const LiveRange* r = live.holding(lo, hi); r && r->dirty) {
                        x.search = true, gp_rule.searched++, gp_rule.by[kGpBatch]++;
                        break;
                    }
            search |= x.search;
        }
        if (search)
            for (MeshMember& x : ms) {
                if (gp_per_draw(*x.p)) gp_push_search(x.push);   // (3: the pushed bit)
                if (!gp_two(*x.p) || (!x.spipe && !x.scpipe[0] && !x.scpipe[1])) continue;
                // (4: S's pipelines, asked for as it joined: waited for here where not made yet, as a batch leaves no member out;
                // T's where the device refused one, as there is no other)
                if (x.spipe && pipe_wait(*x.spipe) && x.spipe->pso) x.pso = x.spipe->pso.get();
                for (size_t k = 0; k < 2; k++) {
                    if (x.scpipe[k] && pipe_wait(*x.scpipe[k]) && x.scpipe[k]->pso) x.cs[k] = x.scpipe[k]->pso.get();
                }
                st_gp_searching++;
            }
    }
    Barriers br;
    // 1. each header from its template (the transitions order it after the last batch's draw of that slot), and an indirect
    // draw's {count, first} as a dispatch's {count, 1, 1}
    for (const MeshMember& x : ms) {
        br.use(records(x), D3D12_RESOURCE_STATE_COPY_DEST);
        if (x.indirect) br.use(x.args, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    if (counts) br.use(indirect_args.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    // (the payloads: the last batch's mesh stages on this list read where these task stages write)
    if (tasks && buffer_state(payloads) == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) br.uav(payloads);
    br.send(l);
    diag_mesh_step(l, 0, "1a. the transitions before the copies in");   // (RX_D3D12_GPU_TIMES=<presents>,draws: each step timed)
    static Immediates im;
    for (MeshMember& x : ms) {
        im.header(records(x));
        if (!x.indirect) continue;
        x.count_at = indirect_slot();
        im.ones(indirect_args.get(), x.count_at);
        for (const uint64_t at : {x.count_at, x.count_at + 12}) l->CopyBufferRegion(indirect_args.get(), at, x.args, x.arg_off, 4);
    }
    im.send(l);
    list_copied();
    diag_mesh_step(l, 0, "1b. the headers written, the counts copied in");
    for (const MeshMember& x : ms) {
        br.use(records(x), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (x.indirect) br.use(x.args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);   // (as the pools' views take it)
    }
    if (counts) br.use(indirect_args.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    if (tasks) br.use(payloads, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    br.send(l);
    diag_mesh_step(l, 0, "1c. the transitions after the copies in");
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    if (tasks) {
        // 2. the task stages: each thread that keeps a meshlet takes an index of its member's mesh dispatch in its header, and
        // writes its slot there in its part of the payload buffer's map
        for (const MeshMember& x : ms) {
            if (!x.p->mesh_task) continue;
            const CrumbFor crumb("a mesh draw", x.p->key);
            set_pso(l, x.cs[0]);
            set_stage_tables(l, true, 0, x.ct[0]);
            l->SetComputeRoot32BitConstants(0, kPushWords, CsPush(x.push).w, 0);
            if (x.indirect) {
                compute_runtime(l, 0, 0, 0);   // (the counts: the signature's)
                l->ExecuteIndirect(dispatch_signature.get(), 1, indirect_args.get(), x.count_at, nullptr, 0);
            } else {
                compute_runtime(l, x.task_groups, 1, 1);
                l->Dispatch(x.task_groups, 1, 1);
            }
            diag_mesh_step(l, x.p->key, x.indirect ? "2. task stage (indirect)" : "2. task stage");
        }
        // 3. the mesh stages' dispatches, as the task stages counted them (after their payloads and maps: the UAV barrier)
        br.uav(nullptr);
        for (const MeshMember& x : ms)
            if (x.p->mesh_task) br.use(records(x), D3D12_RESOURCE_STATE_COPY_SOURCE);
        br.use(indirect_args.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        br.send(l);
        diag_mesh_step(l, 0, "3a. the UAV barrier and transitions before the counts copied out");
        for (MeshMember& x : ms) {
            if (!x.p->mesh_task) continue;
            x.dispatch_at = indirect_slot();
            for (const uint64_t at : {x.dispatch_at, x.dispatch_at + 12})   // (the runtime data's counts, then the dispatch's)
                l->CopyBufferRegion(indirect_args.get(), at, records(x), MESH_FALLBACK_DISPATCH_WORD * 4, 12);
        }
        list_copied();
        diag_mesh_step(l, 0, "3b. the mesh dispatches' counts copied out");
        br.use(indirect_args.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        for (const MeshMember& x : ms)
            if (x.p->mesh_task) br.use(records(x), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        br.send(l);
    }
    // 4. the mesh stages: the workgroups each task stage started, or the draw's
    for (const MeshMember& x : ms) {
        const CrumbFor crumb("a mesh draw", x.p->key);
        set_pso(l, x.cs[x.p->mesh_task ? 1 : 0]);
        set_stage_tables(l, true, 0, x.ct[x.p->mesh_task ? 1 : 0]);
        l->SetComputeRoot32BitConstants(0, kPushWords, CsPush(x.push).w, 0);
        if (x.p->mesh_task || x.indirect) {
            compute_runtime(l, 0, 0, 0);
            l->ExecuteIndirect(dispatch_signature.get(), 1, indirect_args.get(), x.p->mesh_task ? x.dispatch_at : x.count_at, nullptr,
                               0);
        } else {
            compute_runtime(l, x.groups, 1, 1);
            l->Dispatch(x.groups, 1, 1);
        }
        diag_mesh_step(l, x.p->key, x.p->mesh_task ? "4. mesh stage (after a task stage)" : x.indirect ? "4. mesh stage (indirect)"
                                                                                                      : "4. mesh stage");
    }
    if (aside) diag_aside_end();
    const bool drawn_aside = diag_aside("the mesh fallback: its draw");
    // 5. the draws' arguments, out of each header once its mesh stage is done with it
    for (const MeshMember& x : ms) br.use(records(x), D3D12_RESOURCE_STATE_COPY_SOURCE);
    br.use(indirect_args.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    br.send(l);
    diag_mesh_step(l, 0, "5a. the transitions before the arguments copied out");
    for (MeshMember& x : ms) {
        x.draw_at = indirect_slot();
        l->CopyBufferRegion(indirect_args.get(), x.draw_at, records(x), MESH_FALLBACK_DRAW_WORD * 4, 16);
    }
    list_copied();
    diag_mesh_step(l, 0, "5b. the draws' arguments copied out");
    br.use(indirect_args.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    for (const MeshMember& x : ms) br.use(records(x), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    br.send(l);
    // 6. the draws, in the stream's order: the records taken, a vertex each
    if (graphics_root_at != flushes) {
        graphics_root_use(l);
        graphics_root_at = flushes;
    }
    for (const MeshMember& x : ms) {
        const CrumbFor crumb("a mesh draw", x.p->key);
        set_pso(l, x.pso);
        set_topology(l, x.topology);
        D3D12_VIEWPORT vp[16];
        targets_set(l, x.bind.s, x.g, x.bind.dsv, vp);
        l->SetGraphicsRoot32BitConstants(0, kPushWords, x.push, 0);
        dxil_spirv_vertex_runtime_data rt{};   // (the records from vertex 0, one instance)
        rt.viewport_width = vp[0].Width;
        rt.viewport_height = vp[0].Height;
        uint32_t words[kRuntimeWords]{};
        std::memcpy(words, &rt, sizeof rt);
        l->SetGraphicsRoot32BitConstants(1, kRuntimeWords, words, 0);
        set_tables(l, false, *x.p, x.gt);
        l->ExecuteIndirect(draw_signature.get(), 1, indirect_args.get(), x.draw_at, nullptr, 0);
        diag_mesh_step(l, x.p->key, "6. draw");
    }
    if (drawn_aside) diag_aside_end();
    ms.clear(), b.payload_used = 0;
}

static bool mesh_one(const State& s, const Attachment color[8], const Attachment& depth, const MeshArgs& m) {
    using namespace Shader::Backend::SPIRV;
    static const bool off = env_on("RX_D3D12_NO_MESH");
    if (off) return left(st_other, "RX_D3D12_NO_MESH");
    if (!s.has_prog) return left(st_other, "no program");
    if (m.count_addr) return left(st_other, "a mesh draw with a count (left out, as the Vulkan back end's fallback leaves it)");
    const bool indirect = m.kind != 0;
    if (indirect && !m.indirect) return left(st_other, "an indirect mesh draw with no arguments");
    if (!setup()) return left(st_other, "the draws' setup failed");
    DrawTargets tg;
    if (!draw_targets(color, depth, &tg) && !bare_targets(s, &tg)) return left(st_other, "no target");
    if ((temporal_on || world_on.load(std::memory_order_relaxed)) && tg.nrt && tg.ct[0] && tg.ds)   // (as draw_one's)
        temporal_note_scene(tg.ct[0], tg.rtv[0], tg.width, tg.height, tg.ds, tg.ds_level, s.ubo[0][0].addr, s.ubo[0][0].size);
    const Program* p = program_for(s, false, tg.types);
    if (!p || p->stages.empty()) return left(st_no_program, "its program does not translate");
    if (!p->mesh || p->mesh_cs.size() != (p->mesh_task ? 2u : 1u)) return left(st_other, "a mesh draw of a program with no mesh stage");
    if (program_hung(p->key)) return left(st_other, "it hung the GPU in an earlier run");
    const CrumbFor crumb("a mesh draw", p->key);
    if (narrow_wave()) {
        bool need_raster = false;
        for (const Stage& st : p->stages)
            if (!st.wave16_safe && subgroup_use(st.info)) need_raster = true;
        for (const Stage& st : p->search)
            if (!st.wave16_safe && subgroup_use(st.info)) need_raster = true;
        if (!Shader::Backend::SPIRV::mesh_fallback_shared_warp && program_uses_guest_warps(*p))
            need_raster = true;
        if (need_raster) {
            static std::atomic<int> told{0};
            if (told++ < 8)
                logf("d3d12: mesh draws: program %016llx left out: its fragment stage needs 32-lane warps",
                     (unsigned long long)p->key);
            return left(st_other, "a guest 32-lane warp stage needs the compute rasteriser");
        }
    }
    if (dlog) {
        char b[64];
        snprintf(b, sizeof b, " key %016llx;", (unsigned long long)p->key);
        *dlog += b;
        log_global_memory(*p);
    }
    // its workgroups: a direct draw's count; an indirect one's {count, first} where the GPU wrote them, in a pool opened in place
    const uint32_t capacity = MESH_FALLBACK_CAPACITY;
    const uint32_t groups = indirect ? 0u : (uint32_t)std::clamp(m.y, 0, (int)capacity);
    if (!indirect && !groups) return true;   // (nothing to draw)
    uint64_t arg_off = 0, arg_avail = 0;
    ID3D12Resource* args = indirect ? inplace_buffer(m.indirect, &arg_off, &arg_avail, 8) : nullptr;
    if (indirect && (!args || arg_avail < 8 || (arg_off & 3))) return left(st_other, "its arguments are not in a pool opened in place");
    if (!indirect_ready()) return left(st_other, "no indirect draws here");
    if (indirect && unwritten.holds(m.indirect, 8, presents_now()))
        return left_pending("the dispatch that writes its workgroup count is left out", kWorkLeftMesh);
    // the pipelines: the task and mesh stages', and the draw's
    D3D_PRIMITIVE_TOPOLOGY topology;
    int drawn_as = p->mesh_prim;
    if (!topology_of(p->mesh_prim, &topology, &drawn_as)) return left(st_other, "its primitive");
    Fixed fx;
    fixed_state(s, drawn_as, -1, tg.rtv, tg.dsv, tg.samples, &fx);
    const InputLayout no_inputs{};
    // (the three started at once on the workers; the draw left out while they are made, mesh_pipes_ready, and a depth-only draw
    // while its list's colour draw is)
    const MeshRole role = mesh_role(*p, fx, tg, indirect ? m.indirect : 0);
    MeshLeft ends{p->key, m.indirect, role};
    if (role == MeshRole::DepthOnly && mesh_lists.held(m.indirect, presents_now()))
        return left_pending("its list's colour draw is left out", kWorkLeftMesh);
    // (its translation's back half is made on a worker, as a draw's program's: the draw left out meanwhile when may_leave_out
    // says so, its list held as while its pipelines are made; else waited for. Its DXIL is read once it is made)
    if (!program_made(*p)) {
        if (may_leave_out(tg, *p, true)) return left_pending("its program is being translated", kWorkLeftMesh);
        wait_cause = nullptr;
        program_wait_ahead(*p);
    }
    if (p->failed) return left(st_no_program, "its program does not translate");
    Pipe* pipe = graphics_pipeline(*p, fx, no_inputs, tg.rtv, tg.nrt, tg.dsv, tg.samples);
    Pipe* cpipe[2]{};
    bool fresh[2]{};
    for (size_t k = 0; k < p->mesh_cs.size(); k++) cpipe[k] = stage_pipeline(p->mesh_cs[k], p->key, false, &fresh[k]);
    if (!mesh_pipes_ready(tg, *p, *pipe, cpipe, fresh)) return left_pending("its pipelines are being made", kWorkLeftMesh);
    ID3D12PipelineState* pso = pipe->pso.get();
    if (!pso) return left(st_no_pipeline, "no pipeline");
    ID3D12PipelineState* cs[2]{};
    for (size_t k = 0; k < p->mesh_cs.size(); k++)
        if (!(cs[k] = cpipe[k]->pso.get())) return left(st_no_pipeline, "no pipeline for its task or mesh stage");
    const uint64_t threads = p->mesh_task_threads;
    const uint64_t payload = p->mesh_task ? (uint64_t)capacity * 4 + (capacity + threads - 1) / threads * p->mesh_payload_words * 4 : 4;
    if (!fallback_ready(payload)) return left(st_other, "no records or payload buffer");
    // (RX_D3D12_MESH_BATCH: recorded with the mesh draws in a row around it, mesh_batch_join; its part of the batch's payloads
    // made room for before its take, which that may send the list before)
    // (RX_D3D12_GP_TABLE=4: not one whose search did not translate, as another member's search would make it search)
    const uint32_t batch_most = mesh_batch_most();
    const bool writes = batch_most && !mesh_batchable(*p);
    if (writes) st_alone_writes++;
    const bool batchable = batch_most && !writes && !(gp_two(*p) && p->search_failed);
    const uint32_t task_groups =
        indirect ? 0u : std::min<uint32_t>(groups, std::max<uint32_t>(1, (uint32_t)(capacity / std::max<uint64_t>(threads, 1))));
    const uint64_t batch_payload_need = batchable ? member_payload(*p, indirect, task_groups) : 0;
    if (batch_payload_need && !batch_payload_ready(batch_payload_need)) return left(st_other, "no payload buffer for a mesh batch");
    // what it takes from the rings: each stage's tables, and the task stage's view of an indirect draw's arguments (it reads the
    // first workgroup there)
    Tables ct[2], gt[2];
    uint64_t input = kNone;
    live_prepare(s, *p, indirect ? m.indirect : 0, indirect ? 8 : 0);
    bool depth_read = false;   // (the draw's fragment stage samples the level of its depth target it tests against: draw_one's)
    const bool taken = take_all([&] {
        for (size_t k = 0; k < p->mesh_cs.size(); k++)
            if (!stage_tables(s, p->mesh_cs[k], &ct[k])) return false;
        draw_depth = depth_read_only_on() ? tg.ds : nullptr, draw_depth_level = tg.ds_level, draw_depth_sampled = false;
        colour_note(tg, fx.blend);   // (its draw's stages: the task and mesh stages are dispatches before it)
        const bool drawn = program_tables(s, *p, gt);
        depth_read = draw_depth && draw_depth_sampled, draw_depth = nullptr;
        if (!drawn) return false;
        input = kNone;
        if (indirect && p->mesh_task) {
            input = views.alloc(1, 1);
            if (input == kNone) return false;
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.Format = DXGI_FORMAT_R32_TYPELESS;
            u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            u.Buffer.FirstElement = arg_off / 4;
            u.Buffer.NumElements = 2;
            u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            view_uav(args, nullptr, &u, view_at(input));
        }
        return true;
    });
    const uint8_t unbound = colour_taken(p->key, tg);
    if (!taken) return left(st_other, "the rings (views)");
    if (depth_read) {   // (bound read-only: draw_one's; its pipeline as mesh_pipes_ready says, the others made)
        Pipe* ro = read_only_depth_pipe(*p, fx, no_inputs, tg, pipe);
        if (!mesh_pipes_ready(tg, *p, *ro, cpipe, fresh)) return left_pending("its pipeline is being made", kWorkLeftMesh);
        if (!(pso = ro->pso.get())) return left(st_no_pipeline, "no pipeline");
        pipe = ro;
    }
    // the push block, and the fallback's pointers in it: the draw's first workgroup for the task stage (an indirect draw's: the task
    // stage reads it from its arguments), the payload, the records, an indirect draw's arguments
    uint32_t push[kPushWords];
    bool search = push_block(*p, tg.width, tg.height, push);
    // (RX_D3D12_GP_TABLE=3 and 4: a clean live copy is the pool's bytes, and no member of a batch writes memory
    // (mesh_batchable); a member keeps its clean copies, and mesh_batch_emit makes it search if one is written by the time the
    // batch is recorded. Drawn alone, the push block's look is the last)
    // (RX_D3D12_GP_TABLE=4: S's pipelines, where S's code is not T's. A draw that must search draws with them, made as T's are,
    // mesh_pipes_ready; a member of a batch asks for them too, which another member's search makes search: mesh_batch_emit)
    Pipe* spipe = nullptr;
    Pipe* scpipe[2]{};
    if (gp_two(*p) && (search || batchable)) {
        if (search && p->search_failed) return left(st_no_program, "its search does not translate");
        Pipe* sc[2]{};
        bool sfresh[2]{};
        for (size_t k = 0; k < p->mesh_cs.size(); k++) {
            sc[k] = cpipe[k];
            if (k < p->mesh_cs_search.size()) sc[k] = scpipe[k] = stage_pipeline(p->mesh_cs_search[k], p->key, false, &sfresh[k]);
        }
        if (!p->search.empty()) {
            spipe = graphics_pipeline(*p, fx, no_inputs, tg.rtv, tg.nrt, tg.dsv, tg.samples, true);
            if (depth_read) spipe = read_only_depth_pipe(*p, fx, no_inputs, tg, spipe, true);
        }
        if (search && (spipe || scpipe[0] || scpipe[1])) {
            if (!mesh_pipes_ready(tg, *p, spipe ? *spipe : *pipe, sc, sfresh))
                return left_pending("its search's pipelines are being made", kWorkLeftMesh);
            if ((spipe && !spipe->pso) || (scpipe[0] && !scpipe[0]->pso) || (scpipe[1] && !scpipe[1]->pso))
                return left(st_no_pipeline, "no pipeline for its search");
        }
    }
    {
        static_assert(MESH_FALLBACK_PUSH_END <= kPushWords * 4, "the fallback's pointers in the push block");
        uint8_t* b = reinterpret_cast<uint8_t*>(push);
        const uint32_t first = indirect ? 0u : (uint32_t)std::max(m.x, 0);
        const uint64_t pay = kPayloadView << 32, rec = kRecordsView << 32;
        const uint64_t in = input != kNone ? (input + kReservedViews) << 32 : 0;
        std::memcpy(b + MESH_FIRST_PUSH_OFFSET, &first, 4);
        std::memcpy(b + MESH_FALLBACK_PAYLOAD_PUSH_OFFSET, &pay, 8);
        std::memcpy(b + MESH_FALLBACK_RECORDS_PUSH_OFFSET, &rec, 8);
        std::memcpy(b + MESH_FALLBACK_INDIRECT_INPUT_PUSH_OFFSET, &in, 8);
    }
    if (batchable) {   // (its targets in the states its draw takes: else drawn now, its own transitions after its stages)
        static MeshMember x;   // (replay_mu; copied as it joins)
        DrawTargets own;
        x.g = bound_as(tg, unbound, &own);
        if (targets_ready(x.g, depth, depth_read)) {
            x.p = p, x.pso = pso, x.cs[0] = cs[0], x.cs[1] = cs[1], x.topology = topology;
            std::copy(ct, ct + 2, x.ct), std::copy(gt, gt + 2, x.gt);
            std::memcpy(x.push, push, sizeof push);
            x.search = search, x.spipe = spipe, x.scpipe[0] = scpipe[0], x.scpipe[1] = scpipe[1];   // (T's until the batch says)
            x.clean = gp_rule.clean;
            x.indirect = indirect, x.groups = groups, x.task_groups = task_groups;
            x.args = args, x.arg_off = arg_off;
            if (indirect) live_source(m.indirect, 8, &x.args, &x.arg_off);
            D3D12_VIEWPORT unused[16];
            bind_targets(nullptr, s, x.g, depth, unused, depth_read, &x.bind);   // (marked drawn now; bound as it is recorded)
            if (mesh_batch_join(x, batch_most, batch_payload_need)) {
                if (tg.ds && s.ds.dw) depth_write_seq[tg.ds]++;
                st_drawn++;
                st_mesh_fallback++;
                return ends.drawn = true;
            }
        } else {
            st_alone_states++;
        }
    }
    if (search && (spipe || scpipe[0] || scpipe[1])) {   // (RX_D3D12_GP_TABLE=4: drawn on its own with S's pipelines, made above)
        if (spipe) pso = spipe->pso.get();
        for (size_t k = 0; k < 2; k++)
            if (scpipe[k]) cs[k] = scpipe[k]->pso.get();
        st_gp_searching++;
    }
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return left(st_other, "no command list");
    set_heaps(l);
    diag_aside("the mesh fallback: its task and mesh stages");   // (RX_D3D12_GPU_TIMES: the halves timed apart)
    ID3D12Resource* const records = fb.records.get();
    ID3D12Resource* const payloads = fb.payload.get();
    // 1. the header from its template (the transition orders it after the last mesh draw's reads)
    buffer_use(l, records, D3D12_RESOURCE_STATE_COPY_DEST);
    static Immediates im;
    im.header(records), im.send(l);
    buffer_use(l, records, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    buffer_use(l, payloads, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (compute_root_at != flushes) {
        compute_root_use(l);
        compute_root_at = flushes;
    }
    l->SetComputeRoot32BitConstants(0, kPushWords, CsPush(push).w, 0);
    // an indirect draw's {count, first} as a dispatch's {count, 1, 1}
    bool watched = false;
    if (indirect) live_source(m.indirect, 8, &args, &arg_off);
    const auto count_args = [&] {
        if (dlog && !watched) watched = true, args_watch(l, args, arg_off, 8, "mesh draw", m.indirect);
        const uint64_t slot = indirect_slot();
        buffer_use(l, args, D3D12_RESOURCE_STATE_COPY_SOURCE);
        buffer_use(l, indirect_args.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        for (const uint64_t at : {slot, slot + 12}) l->CopyBufferRegion(indirect_args.get(), at, args, arg_off, 4), list_copied();
        im.ones(indirect_args.get(), slot), im.send(l);
        crumb_args(l, args, arg_off, 8, slot);   // ({count, first})
        buffer_use(l, indirect_args.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        buffer_use(l, args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        return slot;
    };
    // 2. the task stage: its workgroups the draw's count; each thread that keeps a meshlet takes an index of the mesh dispatch in
    // the header and writes its slot there in the payload buffer's map
    if (p->mesh_task) {
        set_pso(l, cs[0]);
        set_stage_tables(l, true, 0, ct[0]);
        if (indirect) {
            const uint64_t slot = count_args();
            compute_runtime(l, 0, 0, 0);   // (the counts: the signature's)
            l->ExecuteIndirect(dispatch_signature.get(), 1, indirect_args.get(), slot, nullptr, 0);
        } else {
            const uint32_t n = std::min<uint32_t>(groups, std::max<uint32_t>(1, capacity / p->mesh_task_threads));
            compute_runtime(l, n, 1, 1);
            l->Dispatch(n, 1, 1);
        }
        uav_barrier(l);   // (its payloads and map before the mesh stage reads them)
    }
    // 3. the mesh stage: the workgroups the task stage started (their count in the header), or the draw's
    const size_t mk = p->mesh_task ? 1 : 0;
    set_pso(l, cs[mk]);
    set_stage_tables(l, true, 0, ct[mk]);
    if (p->mesh_task) {
        const uint64_t slot = dispatch_args_from(l, records, MESH_FALLBACK_DISPATCH_WORD * 4);
        compute_runtime(l, 0, 0, 0);
        l->ExecuteIndirect(dispatch_signature.get(), 1, indirect_args.get(), slot, nullptr, 0);
    } else if (indirect) {
        const uint64_t slot = count_args();
        compute_runtime(l, 0, 0, 0);
        l->ExecuteIndirect(dispatch_signature.get(), 1, indirect_args.get(), slot, nullptr, 0);
    } else {
        compute_runtime(l, groups, 1, 1);
        l->Dispatch(groups, 1, 1);
    }
    diag_aside_end();
    diag_aside("the mesh fallback: its draw");
    // 4. the draw: the records taken, a vertex each (its arguments copied out of the header once the mesh stage is done with them)
    const uint64_t draw_slot = indirect_slot();
    buffer_use(l, records, D3D12_RESOURCE_STATE_COPY_SOURCE);
    buffer_use(l, indirect_args.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyBufferRegion(indirect_args.get(), draw_slot, records, MESH_FALLBACK_DRAW_WORD * 4, 16), list_copied();
    crumb_args(l, records, MESH_FALLBACK_DRAW_WORD * 4, 16, draw_slot);
    buffer_use(l, indirect_args.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    buffer_use(l, records, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (graphics_root_at != flushes) {
        graphics_root_use(l);
        graphics_root_at = flushes;
    }
    set_pso(l, pso);
    set_topology(l, topology);
    D3D12_VIEWPORT vp[16];
    DrawTargets own;
    bind_targets(l, s, bound_as(tg, unbound, &own), depth, vp, depth_read);
    l->SetGraphicsRoot32BitConstants(0, kPushWords, push, 0);
    {
        dxil_spirv_vertex_runtime_data rt{};   // (the records from vertex 0, one instance)
        rt.viewport_width = vp[0].Width;
        rt.viewport_height = vp[0].Height;
        uint32_t words[kRuntimeWords]{};
        std::memcpy(words, &rt, sizeof rt);
        l->SetGraphicsRoot32BitConstants(1, kRuntimeWords, words, 0);
    }
    set_tables(l, false, *p, gt);
    l->ExecuteIndirect(draw_signature.get(), 1, indirect_args.get(), draw_slot, nullptr, 0);
    if (tg.ds && s.ds.dw) depth_write_seq[tg.ds]++;
    serial_barrier(l);
    diag_aside_end();
    st_drawn++;
    st_mesh_fallback++;
    return ends.drawn = true;
}

// doc: docs/d3d12.md#45-indirect-draws
// ---------------------------------------------------------------- the game's indirect draws (d3d_draw_indirect.h)
namespace {
// The records a call's draws are read from, and its count after them. Every call uses the same ones: a copy into them waits for the
// draws that read them before (their state changes between the two). The draws' numbers go in once, and nothing writes them again
struct {
    Ref<ID3D12Resource> records, numbers;   // (numbers: indirect::numbered, in an upload heap)
    Ref<ID3D12CommandSignature> signature[2][2];   // ([indexed][the runtime data's words set too])
    bool tried = false, ready = false, numbered = false;
} ind;
constexpr uint64_t kCountAt = (uint64_t)indirect::kMostDraws * indirect::kRecordBytes;

bool draw_args_ready() {
    if (ind.tried) return ind.ready;
    ind.tried = true;
    void* at = nullptr;
    const D3D12_RANGE none{0, 0};
    if (!make_buffer(ind.records, kCountAt + 256, D3D12_HEAP_TYPE_DEFAULT, "CreateCommittedResource (the indirect draws' records)") ||
        !make_buffer(ind.numbers, kCountAt, D3D12_HEAP_TYPE_UPLOAD, "CreateCommittedResource (the indirect draws' numbers)") ||
        !device_ok(ind.numbers->Map(0, &none, &at), "Map (the indirect draws' numbers)"))
        return false;
    indirect::numbered(static_cast<uint32_t*>(at), indirect::kMostDraws);
    ind.numbers->Unmap(0, nullptr);
    static_assert(offsetof(dxil_spirv_vertex_runtime_data, first_vertex) == 0 && offsetof(dxil_spirv_vertex_runtime_data, base_instance) == 4,
                  "the two words at indirect::kBase, set together");
    for (const bool indexed : {false, true}) {
        D3D12_INDIRECT_ARGUMENT_DESC d[3]{};
        d[0].Type = d[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
        d[0].Constant.RootParameterIndex = d[1].Constant.RootParameterIndex = 1;   // (the runtime data)
        d[0].Constant.Num32BitValuesToSet = 2;
        d[1].Constant.DestOffsetIn32BitValues = offsetof(dxil_spirv_vertex_runtime_data, draw_id) / 4;
        d[1].Constant.Num32BitValuesToSet = 1;
        d[2].Type = indexed ? D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED : D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
        D3D12_COMMAND_SIGNATURE_DESC sd{};
        sd.ByteStride = indirect::kRecordBytes, sd.NumArgumentDescs = 1, sd.pArgumentDescs = d + 2;
        if (!device_ok(dev.dev->CreateCommandSignature(&sd, nullptr, IID_PPV_ARGS(ind.signature[indexed][0].put())),
                       "CreateCommandSignature (indirect draws)"))
            return debug_messages(), false;
        sd.NumArgumentDescs = 3, sd.pArgumentDescs = d;
        const HRESULT hr = dev.dev->CreateCommandSignature(&sd, root_graphics.get(), IID_PPV_ARGS(ind.signature[indexed][1].put()));
        if (FAILED(hr)) {   // (vkd3d-proton on a driver without VK_EXT_device_generated_commands)
            ind.signature[indexed][1].reset();
            logf("d3d12: indirect %s: the driver sets no root constants from their arguments (%#lx): those of programs that read the vertex's "
                 "or the instance's number are left out", indexed ? "indexed draws" : "draws", (unsigned long)hr);
        }
    }
    return ind.ready = true;
}

/// The signature a program's indirect draws take: the plain one when no stage reads the runtime data. null: the driver has none
ID3D12CommandSignature* draw_args_signature(const Program& p, bool indexed) {
    bool reads = false;
    for (const Stage& st : p.stages) reads |= st.runtime_data;
    return ind.signature[indexed][reads].get();
}

/// (draw_one) What keeps an indirect draw from being drawn, and its plan; null: nothing does
const char* draw_args_why(const DrawArgs& a, indirect::Plan* plan) {
    static const bool off = env_on("RX_D3D12_NO_DRAW_INDIRECT");
    if (off) return "RX_D3D12_NO_DRAW_INDIRECT: an indirect draw";
    *plan = indirect::plan(a.max, a.stride, a.indexed);
    if (plan->why) return plan->why;
    if (!draw_args_ready()) return "no records for indirect draws";
    uint64_t at = 0, avail = 0;
    if (!inplace_buffer(a.indirect, &at, &avail, plan->span()) || avail < plan->span()) return "its indirect arguments are in no pool opened in place";
    if (a.count_addr && (!inplace_buffer(a.count_addr, &at, &avail, 4) || avail < 4)) return "its count is in no pool opened in place";
    // (counts a dispatch that was left out was to write: d3d_unwritten.h)
    if (unwritten.holds(a.indirect, plan->span(), presents_now()) || (a.count_addr && unwritten.holds(a.count_addr, 4, presents_now())))
        return "the dispatch that writes its arguments was left out";
    return nullptr;
}

/// (draw_one) The game's arguments and count copied into the records
bool draw_args_take(ID3D12GraphicsCommandList* l, const DrawArgs& a, const indirect::Plan& plan) {
    if (!l) return false;
    const auto from = [&](uint64_t addr, uint64_t bytes, uint64_t* off) -> ID3D12Resource* {
        uint64_t avail = 0;
        ID3D12Resource* r = inplace_buffer(addr, off, &avail, bytes);
        if (!r || avail < bytes) return nullptr;
        live_source(addr, bytes, &r, off);
        return r;
    };
    uint64_t args_at = 0, count_at = 0;
    ID3D12Resource* const args = from(a.indirect, plan.span(), &args_at);
    ID3D12Resource* const count = a.count_addr ? from(a.count_addr, 4, &count_at) : nullptr;
    if (!args || (a.count_addr && !count)) return false;
    if (!ind.numbered) {
        ind.numbered = true;
        buffer_use(l, ind.records.get(), D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(ind.records.get(), 0, ind.numbers.get(), 0, kCountAt);
        buffer_use(l, ind.records.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);   // (the copies below come after it)
    }
    buffer_use(l, ind.records.get(), D3D12_RESOURCE_STATE_COPY_DEST);
    buffer_use(l, args, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (uint32_t k = 0; k < plan.draws; k++) {
        indirect::Copy c[2];
        indirect::copies(plan, k, c);
        for (const indirect::Copy& x : c) l->CopyBufferRegion(ind.records.get(), x.to, args, args_at + x.from, x.bytes);
    }
    if (count) {
        buffer_use(l, count, D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(ind.records.get(), kCountAt, count, count_at, 4);
    }
    list_copied();
    buffer_use(l, args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);   // (as the pools' views take them)
    if (count) buffer_use(l, count, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    return true;
}

void draw_args_issue(ID3D12GraphicsCommandList* l, const DrawArgs& a, const indirect::Plan& plan, const Program& p) {
    ID3D12CommandSignature* const sig = draw_args_signature(p, a.indexed);
    const uint64_t at = sig == ind.signature[a.indexed][0].get() ? indirect::kArgs * 4 : 0;   // (the plain one: from the draw's own words)
    buffer_use(l, ind.records.get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    l->ExecuteIndirect(sig, plan.draws, ind.records.get(), at, a.count_addr ? ind.records.get() : nullptr, a.count_addr ? kCountAt : 0);
}
}  // namespace

bool draw_mesh(const State& s, const Attachment color[8], const Attachment& depth, const MeshArgs& m) {
    if (!logging_now()) return mesh_one(s, color, depth, m);
    std::string tex;
    dlog = &tex, left_why = nullptr;
    const bool ok = mesh_one(s, color, depth, m);
    dlog = nullptr;
    uint32_t g[2]{};   // (an indirect draw's {count, first} as guest memory holds them now: a GPU pass may write them still)
    if (m.kind != 0 && m.indirect) ub_read(m.indirect, g, sizeof g);
    char head[300];
    if (m.kind != 0)
        snprintf(head, sizeof head, "d3d12: draw %d (mesh): %s; program %llu, kind %d: indirect at %#llx, now %u from %u;",
                 logged_draws++, ok ? "drawn" : left_why ? left_why : "left out", (unsigned long long)s.prog.serial, m.kind,
                 (unsigned long long)m.indirect, g[0], g[1]);
    else
        snprintf(head, sizeof head, "d3d12: draw %d (mesh): %s; program %llu, kind %d: direct %d from %d;", logged_draws++,
                 ok ? "drawn" : left_why ? left_why : "left out", (unsigned long long)s.prog.serial, m.kind, m.y, m.x);
    log_long(head + tex);
    return ok;
}

std::function<void()> draw_log_after() {
    const bool so = so_capture_pending.load();
    const bool so_records = wrap_buffers.seen_pending;
    if (args_logged.empty() && !blocks_copied && !so && !so_records) return nullptr;
    std::vector<ArgsLogged> args = std::move(args_logged);
    args_logged.clear();
    const bool blocks = blocks_copied;
    const int blocks_at = blocks_number;
    std::vector<uint32_t> labels = blocks ? blocks_labels() : std::vector<uint32_t>();
    std::vector<Probe> probes = blocks && probe_seen_map ? blocks_probes() : std::vector<Probe>();
    const uint32_t so_count = so_capture_count, so_stride = so_capture_stride;
    std::vector<uint32_t> so_attrs = so_capture_attrs;
    const float* so_map = so_cap.seen_map;
    if (so) so_capture_pending.store(false);
    const float* so_records_map = wrap_buffers.seen_map;
    if (so_records) wrap_buffers.seen_pending = false;
    blocks_copied = false;
    return [args = std::move(args), blocks, blocks_at, labels = std::move(labels), probes = std::move(probes), so, so_count,
            so_stride, so_attrs = std::move(so_attrs), so_map, so_records, so_records_map] {
        if (!probes.empty()) {   // (RX_D3D12_PROBE: each value's threads, range and commonest values)
            std::string w = "d3d12: the logged frame ran: RX_D3D12_PROBE's values, by thread:";
            for (size_t k = 0; k < probes.size(); k++) {
                const Probe& pr = probes[k];
                char t[400];
                if (!pr.kind) {
                    snprintf(t, sizeof t, " %u: not placed;", pr.id);
                    w += t;
                    continue;
                }
                const uint32_t* v = probe_seen_map + (size_t)k * kProbeThreads;
                std::unordered_map<uint32_t, uint32_t> seen;
                size_t threads = 0, finite = 0;
                double sum = 0;
                float lo = INFINITY, hi = -INFINITY;
                int64_t ilo = INT64_MAX, ihi = INT64_MIN;
                for (uint32_t th = 0; th < kProbeThreads; th++) {
                    if (v[th] == kProbeUnset) continue;
                    threads++, seen[v[th]]++;
                    if (pr.kind == 'f') {
                        float f;
                        std::memcpy(&f, &v[th], 4);
                        if (std::isfinite(f)) finite++, sum += f, lo = std::min(lo, f), hi = std::max(hi, f);
                    } else {
                        const int64_t x = pr.kind == 'i' ? (int64_t)(int32_t)v[th] : (int64_t)v[th];
                        ilo = std::min(ilo, x), ihi = std::max(ihi, x);
                    }
                }
                std::vector<std::pair<uint32_t, uint32_t>> most(seen.begin(), seen.end());
                std::sort(most.begin(), most.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
                int at = snprintf(t, sizeof t, " %u (%c): %zu threads", pr.id, pr.kind, threads);
                if (threads && pr.kind == 'f')
                    at += snprintf(t + at, sizeof t - at, ", %zu finite, %g to %g, mean %g", finite, lo, hi, finite ? sum / finite : 0.0);
                else if (threads)
                    at += snprintf(t + at, sizeof t - at, ", %lld to %lld", (long long)ilo, (long long)ihi);
                at += snprintf(t + at, sizeof t - at, ", %zu values; commonest:", seen.size());
                for (size_t m = 0; m < most.size() && m < 6 && at < (int)sizeof t - 40; m++) {
                    float f;
                    std::memcpy(&f, &most[m].first, 4);
                    if (pr.kind == 'f')
                        at += snprintf(t + at, sizeof t - at, " %g x%u", f, most[m].second);
                    else
                        at += snprintf(t + at, sizeof t - at, " %#x x%u", most[m].first, most[m].second);
                }
                w += t, w += ";";
            }
            log_long(w);
        }
        if (blocks) {   // (RX_D3D12_BLOCKS: the counts after the dispatch less those before it)
            const uint32_t* a = blocks_seen_map;
            const uint32_t* b = blocks_seen_map + kBlocksMax;
            std::string w;
            size_t started = 0;
            for (size_t i = 0; i < labels.size() && i < kBlocksCounted; i++) {
                const uint32_t d = b[i] - a[i];
                if (!d) continue;
                started++;
                char t[32];
                snprintf(t, sizeof t, " %u:%u;", labels[i], d);
                w += t;
            }
            std::string widths;
            for (uint32_t k = 0; k < 128; k++) {
                const uint32_t d = b[kBlocksCounted + k] - a[kBlocksCounted + k];
                if (!d) continue;
                char t[48];
                snprintf(t, sizeof t, "%s%u threads at %u lanes", widths.empty() ? "" : ", ", d, k);
                widths += t;
            }
            char h[300];
            snprintf(h, sizeof h,
                     "d3d12: the logged frame ran: program %016llx's work up to %d: waves: %s; the threads that started each block of "
                     "its entry point (label: threads), %zu of its %zu blocks started:",
                     (unsigned long long)blocks_key(), blocks_at, widths.empty() ? "none counted" : widths.c_str(), started,
                     labels.size());
            log_long(std::string(h) + w);
        }
        if (so && so_map && so_count && so_stride >= 16) {   // (RX_D3D12_SO_CAPTURE: the captured vertex records)
            std::string w = "d3d12: the logged frame ran: SO capture, " + std::to_string(so_count) + " records, stride " +
                            std::to_string(so_stride) + " bytes, attributes:";
            for (uint32_t at : so_attrs) w += " " + std::to_string(at);
            w += ";";
            const uint32_t floats = so_stride / 4;
            const uint32_t show = std::min<uint32_t>(so_count, 3);
            for (uint32_t v = 0; v < show; v++) {
                const float* r = so_map + (size_t)v * floats;
                char b[256];
                snprintf(b, sizeof b, " v%u pos %g %g %g %g", v, r[0], r[1], r[2], r[3]);
                w += b;
                for (size_t k = 0; k < so_attrs.size() && 4 * (k + 1) + 3 < floats; k++) {
                    const float* q = r + 4 * (k + 1);
                    snprintf(b, sizeof b, "; t%u %g %g %g %g", so_attrs[k], q[0], q[1], q[2], q[3]);
                    w += b;
                }
                w += ";";
            }
            log_long(w);
        }
        if (so_records && so_records_map) {   // (the rasteriser's tile, written from the captured vertex records)
            std::string w = "d3d12: the logged frame ran: rasteriser records, 32 lanes:";
            uint32_t active = 0;
            for (uint32_t lane = 0; lane < 32; lane++) {
                const float* r = so_records_map + (size_t)lane * 80;
                const bool a = r[76] != 0.0f;
                active += a ? 1u : 0u;
                if (lane < 4) {
                    char b[200];
                    snprintf(b, sizeof b, " lane %u active %d frag %g %g %g %g;", lane, a ? 1 : 0, r[72], r[73], r[74], r[75]);
                    w += b;
                }
            }
            w += " active lanes: " + std::to_string(active);
            log_long(w);
        }
        if (args.empty()) return;
        // (as the GPU read them, where it did; then guest memory's, after the frame)
        std::string line = "d3d12: the logged frame ran: its indirect arguments as read, then in guest memory after it:";
        for (const ArgsLogged& a : args) {
            uint32_t seen[3]{}, now[3]{};
            if (a.slot >= 0) std::memcpy(seen, args_seen_map + (size_t)a.slot * 16, sizeof seen);
            const bool mapped = host->gpu_read(a.addr, now, sizeof now);
            char b[120];
            snprintf(b, sizeof b, " %s %d: %s%u %u %u, %s%u %u %u;", a.what, a.number, a.slot >= 0 ? "" : "(no copy) ", seen[0], seen[1],
                     seen[2], mapped ? "" : "(not mapped) ", now[0], now[1], now[2]);
            line += b;
        }
        log_long(line);
    };
}

bool draw_log_on() { return logging_now(); }
int64_t draw_log_frame() { return log_frame(); }

void draw_log_present(int64_t number, int64_t frame_draws) {
    // (N[:after]: the frame `after` presents (5) past the first with N draws; the first few after a load may not be the game's
    // steady frames yet)
    static const char* e = getenv("RX_D3D12_LOG_DRAWS_BUSY");
    static const int64_t busy = e ? atoll(e) : 0;
    static const int64_t after = e && strchr(e, ':') ? std::max<int64_t>(1, atoll(strchr(e, ':') + 1)) : 5;
    static bool armed;
    if (busy <= 0 || armed || frame_draws < busy || log_frame() >= 0) return;
    armed = true;
    log_at = number + after;
    logf("d3d12: present %lld had %lld draws: the draw log takes the frame after present %lld", (long long)number,
         (long long)frame_draws, (long long)(number + after));
}

void barrier() {
    ID3D12GraphicsCommandList* l = cmd();
    if (!l) return;
    count_barriers(kBarrierGameUav, 1);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = nullptr;
    l->ResourceBarrier(1, &b);
}

std::string left_out_why() { return left_whys.line(); }
std::string left_out_lately() { return left_lately.line(); }
void left_lately_note(const char* why) { left_lately.note(why); }
std::string pipelines_variety() {
    std::string s = pipe_variety.line();
    if (const int64_t same = st_pipes_same.load(std::memory_order_relaxed); same && !s.empty()) s += "; " + std::to_string(same) + " taken from another program";
    return s;
}

void draw_stats(int64_t* drawn, int64_t* no_program, int64_t* no_pipeline, int64_t* other) {
    if (drawn) *drawn = st_drawn.load();
    if (no_program) *no_program = st_no_program.load();
    if (no_pipeline) *no_pipeline = st_no_pipeline.load();
    if (other) *other = st_other.load();
}

void draw_counts(int64_t* passes, int64_t* mesh) {
    if (passes) *passes = bound_targets.passes;
    if (mesh) *mesh = st_mesh_fallback.load();
}


void draw_spans(std::vector<VaSpan>& out) {
    const std::pair<ID3D12Resource*, const char*> all[] = {
        {upload_buf.get(), "the upload ring"},          {storage_buf.get(), "the storage ring"},
        {bounce_buf.get(), "the bounce ring"},          {home_buf.get(), "the bounce's homes"},
        {pages_buf.get(), "guest memory's page table"}, {constants_buf.get(), "the attributes' constants"},
        {indirect_args.get(), "the indirect arguments"}, {fb.records.get(), "the mesh draws' records"},
        {fb.payload.get(), "the mesh draws' payloads"}, {fb.consts.get(), "the mesh draws' header"},
        {upload_vram_buf.get(), "the upload ring in VRAM"},
        {blocks_buf.get(), "RX_D3D12_BLOCKS' counts"},   {probe_buf.get(), "RX_D3D12_PROBE's values"},
        {args_seen.get(), "the indirect arguments' copies"}, {shadow_buf.get(), "the homes' shadows"},
        {batch_payload.get(), "the mesh batches' payloads"}};
    for (const auto& [r, what] : all)
        if (r) out.push_back({r->GetGPUVirtualAddress(), r->GetGPUVirtualAddress() + desc_of(r).Width, what});
    for (const Ref<ID3D12Resource>& r : batch_records)   // (RX_D3D12_MESH_BATCH: a slot's)
        if (r) out.push_back({r->GetGPUVirtualAddress(), r->GetGPUVirtualAddress() + desc_of(r.get()).Width, "a mesh batch's records"});
    // (and the shader-visible heaps, by their GPU handles: an address on drivers whose handles are one)
    if (view_gpu.ptr) out.push_back({view_gpu.ptr, view_gpu.ptr + (uint64_t)kViews * view_step, "the shaders' views (its heap)"});
    for (const auto& h : samp_heaps)
        if (h) {
            const uint64_t at = gpu_start(h.get()).ptr;
            out.push_back({at, at + (uint64_t)kSamplers * samp_step, "the shaders' samplers (a heap of them)"});
        }
}

void list_state_lost() {
    heaps_set_at = graphics_root_at = compute_root_at = pso_at = topology_at = ~0ull;
    bound_targets.list = ~0ull;
}

// (the draws' checks before the host is told this back end starts: the same setup a draw makes lazily, but now, so an adapter
// that cannot draw falls back to Vulkan instead of presenting nothing; F1 of the port's review)
bool draw_path_ready() { return setup(); }

uint64_t draw_vram_census() {
    uint64_t total_fixed = 0;
    const auto add = [&](const char* name, ID3D12Resource* r) {
        if (!r) return;
        const uint64_t w = desc_of(r).Width;
        total_fixed += w;
        logf("d3d12: vram census:   %-28s %7.1f MB", name, w / 1048576.0);
    };
    add("upload_buf (SYS)", upload_buf.get());
    add("upload_vram_buf (VRAM)", upload_vram_buf.get());
    add("storage_buf (GPU_UPLOAD)", storage_buf.get());
    add("bounce_buf (DEFAULT)", bounce_buf.get());
    add("home_buf (DEFAULT)", home_buf.get());
    add("shadow_buf (DEFAULT)", shadow_buf.get());
    add("pages_buf (GPU_UPLOAD)", pages_buf.get());
    add("mirror_pages_buf (GPU_UPLOAD)", mirror_pages_buf.get());
    add("indirect_args", indirect_args.get());
    add("args_seen", args_seen.get());
    add("fb.records", fb.records.get());
    add("fb.payload", fb.payload.get());
    add("fb.consts", fb.consts.get());
    add("batch_payload", batch_payload.get());
    uint64_t brec = 0;
    size_t brec_n = 0;
    for (const Ref<ID3D12Resource>& r : batch_records)
        if (r) brec += desc_of(r.get()).Width, brec_n++;
    if (brec) {
        total_fixed += brec;
        logf("d3d12: vram census:   %-28s %7.1f MB (%zu bufs)", "batch_records", brec / 1048576.0, brec_n);
    }
    uint64_t mbytes = 0;
    for (const auto& [_, m] : mirrors)
        if (m.buf) mbytes += desc_of(m.buf.get()).Width;
    if (mbytes) {
        total_fixed += mbytes;
        logf("d3d12: vram census:   %-28s %7.1f MB (%zu pools)", "mirrors (GPU_UPLOAD)", mbytes / 1048576.0, mirrors.size());
    }
    const uint64_t vh = (uint64_t)views_cap * view_step;
    const uint64_t sh = (uint64_t)kSamplerHeaps * kSamplers * samp_step;
    logf("d3d12: vram census:   %-28s %7.1f MB (%u descs)", "view_heap", vh / 1048576.0, (unsigned)views_cap);
    logf("d3d12: vram census:   %-28s %7.1f MB (%u heaps)", "samp_heaps", sh / 1048576.0, (unsigned)kSamplerHeaps);
    logf("d3d12: vram census:   %-28s %7.1f MB (of %.1f MB reserved)", "pages_shadow (SYS)",
         pages_shadow_committed_bytes / 1048576.0, pages_shadow_bytes / 1048576.0);
    total_fixed += vh + sh;
    logf("d3d12: vram census: draw fixed total = %.1f MB; pipelines = %zu", total_fixed / 1048576.0, pipelines.size());
    return total_fixed;
}

}  // namespace d3d

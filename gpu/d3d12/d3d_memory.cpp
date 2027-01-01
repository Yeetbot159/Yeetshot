// (longshot) The Direct3D 12 back end's view of the game's memory (docs/d3d12.md, section 5): the memory pools the game made, as
// host/nvdrv.c lists them, and which of their pages the CPU wrote when (the soft write watch: what a texture's upload checks).
// A virtual pool's pages (GPU addresses from 1 TB) are checked through where each is mapped now. For M2 the GPU reads what it
// draws with from copies (d3d_draw.cpp's upload ring); the pools opened in place (OpenExistingHeapFromAddress1, which dxprobe
// measured) come with the storage buffers.
#include "d3d_internal.h"
#include "d3d_copy_pools.h"
#include "d3d_pressure.h"
#include "d3d_zero_sweep.h"

#include "d3d_pages.h"
#include "../vk/retired_give_back.h"   // (when a retired pool closes: as the Vulkan back end's retired imports go back)

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

namespace d3d {
namespace {

struct Pool {
    uint64_t lo, hi;
};
std::shared_mutex pools_mu;
std::vector<Pool> pools;           // sorted by lo
// (what host/nvdrv.c's maps generation was when the table was read, 0: never: written under pools_mu, read without it)
std::atomic<uint32_t> pools_gen{0};

/// The table again when host/nvdrv.c's changed (pools_mu not held)
void pools_refresh() {
    const uint32_t g = host->maps_generation();
    if (g && g == pools_gen.load(std::memory_order_acquire)) return;
    {
        std::shared_lock lk(pools_mu);
        if (g && g == pools_gen.load(std::memory_order_relaxed)) return;
    }
    std::vector<std::array<uint64_t, 2>> list(8192);
    int n = host->gpu_pools(reinterpret_cast<uint64_t(*)[2]>(list.data()), (int)list.size());
    while (n >= (int)list.size()) {   // (more than it held: again, larger)
        list.resize(list.size() * 2);
        n = host->gpu_pools(reinterpret_cast<uint64_t(*)[2]>(list.data()), (int)list.size());
    }
    std::vector<Pool> next;
    next.reserve(n > 0 ? (size_t)n : 0);
    for (int i = 0; i < n; i++)
        if (list[i][1]) next.push_back({list[i][0], list[i][0] + list[i][1]});
    std::sort(next.begin(), next.end(), [](const Pool& a, const Pool& b) { return a.lo < b.lo; });
    std::unique_lock lk(pools_mu);
    pools.swap(next);
    pools_gen.store(g, std::memory_order_release);
}

const Pool* pool_of(uint64_t gpu) {   // (pools_mu held)
    auto it = std::upper_bound(pools.begin(), pools.end(), gpu, [](uint64_t a, const Pool& p) { return a < p.lo; });
    if (it == pools.begin()) return nullptr;
    --it;
    return gpu >= it->lo && gpu < it->hi ? &*it : nullptr;
}

// The uniform buffer updates the GPU's timeline has not written to memory yet (NOP_UPDATE_UB: the retire thread writes them once
// the GPU passed the work before them, d3d_replay.cpp). The draws' copies read memory with them on top, in the stream's order:
// the game updates a uniform buffer between the draws that read it (UpdateUniformBuffer is a copy in the command buffer)
struct Overlay {
    uint64_t value, dst;
    std::vector<uint8_t> data;   // (a copy: the record it came from goes once its value is replayed)
};
// (replay_mu, as everything that reads or updates them: no lock of their own. The draws read their constant words through
// ub_read 4 bytes at a time, and its lock took about a tenth of the replay thread's time at the save)
std::vector<Overlay> overlays;      // (replay_mu) in the replay's order
uint64_t ub_lo = ~0ull, ub_hi = 0;  // (replay_mu) what the live ones cover
uint64_t pruned_at = 0;             // (replay_mu) the replayed value they were last pruned at

/// Those in memory now gone
void prune() {
    const uint64_t done = replayed_now();
    if (done == pruned_at) return;
    pruned_at = done;
    overlays.erase(std::remove_if(overlays.begin(), overlays.end(), [&](const Overlay& o) { return o.value <= done; }),
                   overlays.end());
    ub_lo = ~0ull, ub_hi = 0;
    for (const Overlay& o : overlays) ub_lo = std::min(ub_lo, o.dst), ub_hi = std::max(ub_hi, o.dst + o.data.size());
}

// The CPU's writes to guest memory, page by page (gpu/vk/vk_memory.cpp memory_collect_written, without its submit-time captures):
// each page the collection finds written is stamped with that collection's generation, and each 2 MB region with the newest of
// its pages', which lets a check skip a large texture's clean regions without looking at their pages. 0: never written. All of it
// under replay_mu: submits collect, draws check
constexpr uint64_t kPageShift = 12, kChunkPages = 1u << 16, kRegionPages = 512, kPages = 1ull << 27;   // (512 GB of guest space)
std::vector<std::unique_ptr<uint32_t[]>> gen_chunks;   // (kPages / kChunkPages, each made when a page in it is first stamped)
std::vector<uint32_t> region_gen;
uint32_t gen_now = 1;
bool watch_absent = false;   // (the host has no write watch: what the CPU writes after a texture's first upload is not seen)

void stamp_page(uint64_t p, uint32_t g) {
    if (p >= kPages) return;
    if (gen_chunks.empty()) gen_chunks.resize(kPages / kChunkPages), region_gen.assign(kPages / kRegionPages, 0);
    auto& c = gen_chunks[p / kChunkPages];
    if (!c) {
        c.reset(new uint32_t[kChunkPages]);
        std::fill(c.get(), c.get() + kChunkPages, 0u);
    }
    c[p % kChunkPages] = g;
    region_gen[p / kRegionPages] = g;
}

std::atomic<uint64_t> st_pool_eager_commit{0};
std::atomic<int64_t> held_asks{0}, held_ns{0};   // (how often the system was asked what guest memory is held: guest_held, and how long that took: the collection's line)
int64_t copied_runs = 0, copied_ns = 0;   // (replay_mu) the written runs that went into the pools' copies, and that part's time

}  // namespace

uint64_t pool_eager_commit_bytes() { return st_pool_eager_commit.load(std::memory_order_relaxed); }

void memory_collect_written() {
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t* pages = nullptr;
    const int64_t n = host->collect_written(&pages);
    if (n < 0 && !watch_absent) {
        watch_absent = true;
        logf("d3d12: the host has no write watch: textures are uploaded once, and what the CPU writes into them later is not seen");
    }
    if (n > 0) {
        const uint32_t g = ++gen_now;
        for (int64_t i = 0; i < n; i++) stamp_page(pages[i], g);
        homes_collected(g - 1);   // (the VRAM mirrors take what was written)
    }
    if (pages) host->free_pages(pages);
    static double ms;
    static int64_t calls, found;
    const int64_t took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    ms += (double)took / 1e6;
    work_add(kWorkCollect, took, std::max<int64_t>(n, 0) << kPageShift);   // (the frame trace's collect_ms)
    found += std::max<int64_t>(n, 0);
    if (++calls % 600 == 0) {   // (what the collection costs a submit)
        logf("d3d12: the CPU's writes collected: %.2f ms a submit, %.1f pages; into the pools' copies %.3f ms, %.1f runs; the system asked %.1f times "
             "what memory is held, %.3f ms", ms / 600, found / 600.0, copied_ns / 600e6, copied_runs / 600.0, held_asks.exchange(0, std::memory_order_relaxed) / 600.0,
             held_ns.exchange(0, std::memory_order_relaxed) / 600e6);
        ms = 0, found = 0, copied_runs = 0, copied_ns = 0;
    }
}

uint32_t memory_generation() { return gen_now; }

bool memory_written_since(uint64_t guest, uint64_t size, uint32_t gen) {
    if (!size || gen_chunks.empty()) return false;
    const uint64_t p0 = guest >> kPageShift, p1 = std::min((guest + size - 1) >> kPageShift, kPages - 1);
    for (uint64_t r = p0 / kRegionPages; r <= p1 / kRegionPages && r < region_gen.size(); r++) {
        if (region_gen[r] <= gen) continue;
        const uint64_t a = std::max(p0, r * kRegionPages), b = std::min(p1, r * kRegionPages + kRegionPages - 1);
        const auto& c = gen_chunks[a / kChunkPages];   // (a region is within one chunk)
        if (!c) continue;
        for (uint64_t p = a; p <= b; p++)
            if (c[p % kChunkPages] > gen) return true;
    }
    return false;
}

void memory_written_runs(uint64_t guest, uint64_t size, uint32_t gen, std::vector<std::pair<uint64_t, uint64_t>>* runs) {
    if (!size || gen_chunks.empty()) return;
    const uint64_t end = guest + size, p0 = guest >> kPageShift, p1 = std::min((end - 1) >> kPageShift, kPages - 1);
    bool open = false;
    uint64_t from = 0;
    const auto close = [&](uint64_t p) {   // (a run that ends before page p)
        if (open) runs->push_back({std::max(from, guest), std::min(p << kPageShift, end)}), open = false;
    };
    for (uint64_t r = p0 / kRegionPages; r <= p1 / kRegionPages && r < region_gen.size(); r++) {
        const uint64_t a = std::max(p0, r * kRegionPages), b = std::min(p1, r * kRegionPages + kRegionPages - 1);
        const auto& c = gen_chunks[a / kChunkPages];   // (a region is within one chunk)
        if (region_gen[r] <= gen || !c) {
            close(a);
            continue;
        }
        for (uint64_t p = a; p <= b; p++) {
            if (c[p % kChunkPages] <= gen) close(p);
            else if (!open) from = p << kPageShift, open = true;
        }
    }
    close(p1 + 1);
}

bool memory_watched() { return !watch_absent; }

// (GPU addresses from 1 TB are NVN's virtual pools': host/nvn_native.c VBASE, each 64 KiB page mapped to guest memory of its own,
// and mapped again as the game moves sparse textures and its transient render targets)
constexpr uint64_t kVirtualBase = 1ull << 40, kVirtualPage = 0x10000;

bool storage_written_since(uint64_t gpu, uint64_t size, uint32_t gen) {
    if (gpu < kVirtualBase) return memory_written_since(gpu, size, gen);
    for (uint64_t at = gpu; at < gpu + size;) {
        const uint64_t next = std::min((at & ~(kVirtualPage - 1)) + kVirtualPage, gpu + size);
        if (const uint64_t g = host->gpu_guest(at); g && memory_written_since(g, next - at, gen)) return true;
        at = next;
    }
    return false;
}

uint64_t storage_mapping(uint64_t gpu, uint64_t size) {
    if (gpu < kVirtualBase || !size) return 0;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t at = gpu & ~(kVirtualPage - 1); at < gpu + size; at += kVirtualPage) h = (h ^ host->gpu_guest(at)) * 0x100000001b3ull;
    return h;
}

uint32_t vmap_generation() { return host->vmap_generation ? host->vmap_generation() : 0; }

uint64_t pool_start(uint64_t gpu) {
    pools_refresh();
    std::shared_lock lk(pools_mu);
    const Pool* p = pool_of(gpu);
    return p ? p->lo : 0;
}

uint64_t pool_end(uint64_t gpu) {
    pools_refresh();
    std::shared_lock lk(pools_mu);
    const Pool* p = pool_of(gpu);
    return p ? p->hi : 0;
}

void ub_read(uint64_t gpu, void* out, size_t n) {
    if (!host->gpu_read(gpu, out, n)) {
        std::memset(out, 0, n);
        static int logged;
        if (logged++ < 16)
            logf("d3d12: a read of %zu bytes at %#llx for the GPU is not all mapped: zeros", n, (unsigned long long)gpu);
    }
    if (overlays.empty() || gpu >= ub_hi || gpu + n <= ub_lo) return;
    prune();
    for (const Overlay& o : overlays) {
        const uint64_t lo = std::max(gpu, o.dst), hi = std::min<uint64_t>(gpu + n, o.dst + o.data.size());
        if (lo < hi) std::memcpy(static_cast<uint8_t*>(out) + (lo - gpu), o.data.data() + (lo - o.dst), hi - lo);
    }
}

// ---------------------------------------------------------------- the pools opened in place

// (docs/d3d12.md section 5; gpu/vk/vk_memory.cpp import_pool) A game pool's pages opened as a heap (ID3D12Device13::
// OpenExistingHeapFromAddress1) with one buffer placed over them: the GPU reads and writes guest memory itself, so what a shader
// stores reaches later passes, indirect arguments and the CPU, and nothing is copied for it. From the pool's start rounded down to
// 64 KB (a buffer placed in an opened range needs that start) to its end rounded up; the pages there the game never touched are
// only reserved, and are committed first (a range that reaches reserved pages does not open). Pools are opened whole (the game's
// are a few hundred MB together; dxprobe: 7-27 ms for 256 MB) and closed once the game freed them. A pool gone from the game's
// table, or made again at the same start with a larger size (which opens again), is retired: command lists may still use it.
// It closes 30 s later (2 s while the system memory DXGI counts is past 85 % of its budget, until 75 %), once the GPU passed the
// list open when it was retired, as the Vulkan back end gives back its retired imports on Windows AMD and Intel
// (gpu/vk/retired_give_back.h): its page table entries go, and once the GPU passed the list open then, its buffer and heap, and
// its page views are given back (pools_present). A pool made again at its start, no larger, before then takes it back. Kept for
// the session, as before, they were 33,644 in a 21-minute session: the 8,192 page views were all taken, and each opening, the
// loads and the system memory DXGI counts grew with them. RX_D3D12_KEEP_RETIRED=1 keeps them (0: closed without the wait)
namespace {

struct SubRun {
    uint64_t lo = 0, hi = 0;      // guest addresses, 64 KB aligned
    Ref<ID3D12Heap> heap;
    Ref<ID3D12Resource> buf;
    uint8_t* copy_cpu = nullptr;  // (copy_pools: its buffer, mapped)
    std::vector<int64_t> views;
};

enum class LazyReason : uint8_t { none, parts_lazy, memory_level, no_room, zero_skip };

struct Opened {
    uint64_t lo = 0, hi = 0;      // guest addresses, 64 KB aligned
    uint64_t pool_lo = 0;         // (the start of the game's pool it was opened or taken back for)
    uint64_t pool_hi = 0;         // (and its end, as it was opened)
    Ref<ID3D12Heap> heap;
    Ref<ID3D12Resource> buf;
    // (split: only the pool's committed 64 KB runs are open, each by itself, more as the game comes to use them: pool_grow. With
    // RX_D3D12_SPLIT_SPARSE_POOLS=1, and for the copies of copy_pools. None yet: nothing of it was committed)
    bool split = false;
    std::vector<std::unique_ptr<SubRun>> subs;
    // (parts: a split pool there was no room to copy whole. Its draws open the parts they use, and pools_fill the rest once there
    // is room, from fill_at on)
    bool parts = false;
    LazyReason lazy_reason = LazyReason::none;
    int lazy_level = 0;   // (memory_level when lazy_reason is memory_level)
    bool zero_skipped = false;
    uint64_t zero_skipped_bytes = 0;
    uint64_t copy_target_bytes = 0;   // (split/parts copy: bytes that should have a copy, without holes or skipped zeros)
    uint64_t fill_at = 0;
    int64_t wide_at = 0;          // (split: when pool_widen last tried to make one buffer of its parts, on work_clock)
    uint64_t missed_lo = 0, missed_hi = 0;   // (split: what the CPU wrote where nothing was open, and there was no room to open it)
    uint32_t bare_gen = 0;        // (split: memory_generation when `bare` was last emptied)
    std::unordered_map<uint64_t, uint64_t> bare;   // (split: 64 KB block -> up to where nothing more of it was committed since)
    uint8_t* copy_cpu = nullptr;  // (copy_pools: its buffer, mapped)
    std::vector<int64_t> views;   // (its page views, one per 512 MB of it, made at its first map: pages_map; -1: none)
    int64_t retired_ms = -1;      // (when the game freed its pool, on work_clock; -1: in use)
    uint64_t retired_at = 0;      // (the open list's timeline value then)
    uint64_t closed_at = 0;       // (not 0: its entries went while this value's list was open; released once the GPU passed it)
    // (the pages the game freed under the heap since it opened: one bit per 4 KB page. The host zeroes such pages in place
    // and keeps them committed because the heap holds them; a pool nearly all of whose pages the game has freed is retired in
    // pools_present, so the pages go back to the system as a pool the game dropped from its table's do)
    std::unique_ptr<std::atomic<uint64_t>[]> freed_bits;
    uint64_t freed_total = 0;     // (the pool's pages)
    uint64_t freed_words = 0;
    std::atomic<uint64_t> freed_pages{0};
};
std::shared_mutex opened_mu;                       // (inplace_covers asks on the game's threads)
std::map<uint64_t, Opened*> opened;                // (opened_mu) by the pool's start: the newest
std::vector<std::unique_ptr<Opened>> opened_all;   // (opened_mu) every one not closed, the retired ones too
std::atomic<uint64_t> opened_gen{1};               // (bumped with each change of opened: inplace_buffer's last pool)
std::map<uint64_t, uint64_t> open_refused;         // (replay_mu) pool start -> its end, when it did not open
NoRoom no_room;                                    // (replay_mu) the pools, and the parts of split ones, there was no memory for
std::vector<Opened*> retired;                      // (replay_mu) those retired, the oldest first, until they close
std::vector<uint64_t> unsettled;                   // (replay_mu) the starts of those the game freed since pools_open_all looked
uint64_t closing_bytes = 0;                        // (replay_mu) those whose entries went, until the GPU passes them
int64_t closed_n = 0, taken_back = 0;              // (replay_mu) since the start
uint64_t closed_bytes = 0;
Ref<ID3D12Device13> dev13;
bool dev13_tried = false;
constexpr uint64_t kOpenAlign = 64 * 1024;
constexpr uint64_t kPart = 1ull << 20;     // (a part of a pool there is no room for whole, at least; as much as a snapshot holds)
uint64_t opening_lo = 0, opening_hi = 0;   // (opened_mu) the pool open_pool opens now, from before its commit to its entry in opened

/// The copied bytes of o: its whole buffer, or the sum of its open runs
uint64_t pool_copy_bytes(const Opened& o) {
    if (!o.split) return o.buf ? o.hi - o.lo : 0;
    uint64_t copied = 0;
    for (const auto& sr : o.subs) copied += sr->hi - sr->lo;
    return copied;
}
/// (opened_mu held) The copied bytes of the pools in use now
uint64_t copied_bytes_locked() {
    uint64_t copied = 0;
    for (const auto& entry : opened) copied += pool_copy_bytes(*entry.second);
    return copied;
}
std::atomic<uint64_t> peak_copied_bytes{0};
void copied_note_peak(uint64_t bytes) {
    uint64_t prev = peak_copied_bytes.load(std::memory_order_relaxed);
    while (bytes > prev && !peak_copied_bytes.compare_exchange_weak(prev, bytes, std::memory_order_relaxed)) {}
}
const char* lazy_reason_name(LazyReason reason) {
    switch (reason) {
        case LazyReason::parts_lazy: return "RX_D3D12_COPY_PARTS_LAZY=1";
        case LazyReason::memory_level: return "memory level";
        case LazyReason::no_room: return "no room for a whole copy";
        case LazyReason::zero_skip: return "zero blocks skipped";
        default: return "none";
    }
}

// Where the GPU cannot use guest memory in place, the pools have copies it uses instead (d3d_copy_pools.h keeps the two the same):
// on an Xbox Series S, which refuses OpenExistingHeapFromAddress1 (0x80070057), and in a runtime without ID3D12Device13. Without
// them a shader's writes were lost, and every indirect dispatch and mesh draw left out. Tried once, as the device is made
// (copy_pools_decide); RX_D3D12_COPY_POOLS=1: always, 0: never
std::atomic<uint64_t> memory_freed{0};   // (goes on before guest memory is freed: CopyPools::Pass::begin)
std::atomic<bool> copies_on{false};
bool copy_pools() { return copies_on.load(std::memory_order_relaxed); }
/// (CopyPools::HeldAt) Guest memory from p on that is committed, or only reserved
uint64_t guest_held(const uint8_t* p, uint64_t n, bool* held) {
    MEMORY_BASIC_INFORMATION mi{};
    const auto t0 = std::chrono::steady_clock::now();
    const bool told = VirtualQuery(p, &mi, sizeof mi) == sizeof mi;
    held_asks.fetch_add(1, std::memory_order_relaxed);
    held_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), std::memory_order_relaxed);
    if (!told) return n;
    *held = mi.State == MEM_COMMIT;
    return (uint64_t)(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize - p);
}
CopyPools& copies() {
    static CopyPools c((uint64_t)std::max(0, env_int("RX_D3D12_COPY_BASE_MB", 64)) << 20, guest_held);
    return c;
}

/// (copy_pools) A buffer of n bytes both the CPU and the GPU read and write: cached system memory, as the CPU reads what the GPU
/// wrote (an UPLOAD heap takes no UAV, and reads of a write-combined one take many times as long)
HRESULT copy_buffer(uint64_t n, ID3D12Resource** buf, uint8_t** cpu) {
    if (!memory_room(n, "a copy of the game's memory")) return E_OUTOFMEMORY;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_CUSTOM;
    hp.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK, hp.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = n;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    HRESULT hr = dev.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                  IID_PPV_ARGS(buf));
    return FAILED(hr) ? hr : (*buf)->Map(0, nullptr, reinterpret_cast<void**>(cpu));
}

/// Guest memory at p opened as a heap with one buffer placed over it
HRESULT place_buffer(uint8_t* p, uint64_t n, ID3D12Heap** heap, ID3D12Resource** buf) {
    HRESULT hr = dev13->OpenExistingHeapFromAddress1(p, (SIZE_T)n, IID_PPV_ARGS(heap));
    if (FAILED(hr)) return hr;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = n;
    rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return dev.dev->CreatePlacedResource(*heap, 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(buf));
}

/// Whether o serves its game pool up to hi. A copy is kept in step to the end of the pool it was made for, not to the end of its
/// last 64 KB: a pool made again a little larger is copied again
bool opened_to(const Opened& o, uint64_t hi) { return (copy_pools() ? (o.pool_hi + 0xFFF) & ~0xFFFull : o.hi) >= hi; }

/// (opened_mu) How many of opened_all cover each 64 KB of guest memory (theirs start and end on 64 KB: kOpenAlign), a GB's
/// counts made as a pool first reaches it. inplace_covers, asked on the game's threads at each of the game's frees, reads those
/// of the pages freed, however many are opened: it walked opened_all, which keeps the retired pools until they close (with
/// RX_D3D12_KEEP_RETIRED=1 all the session's)
struct Cover {
    std::vector<std::unique_ptr<int32_t[]>> gb;   // (by guest address >> 30: its 16,384 counts, or none yet)
    void add(uint64_t lo, uint64_t hi, int32_t by) {
        for (uint64_t c = lo >> 16; c < hi >> 16; c++) {
            const uint64_t g = c >> 14;
            if (g >= gb.size()) gb.resize(g + 1);
            if (!gb[g]) gb[g] = std::make_unique<int32_t[]>(1u << 14);
            gb[g][c & 0x3FFF] += by;
        }
    }
    /// Whether one covers part of [lo, hi) (hi > lo)
    bool any(uint64_t lo, uint64_t hi) const {
        for (uint64_t c = lo >> 16, e = ((hi - 1) >> 16) + 1; c < e; c++) {
            const uint64_t g = c >> 14;
            if (g >= gb.size()) return false;
            if (!gb[g])
                c |= 0x3FFF;   // (none in this GB: the next)
            else if (gb[g][c & 0x3FFF])
                return true;
        }
        return false;
    }
};
Cover cover;

/// Whether retired pools are kept for the session, closed at once, or closed after the wait (gpu/vk/retired_give_back.h): the
/// wait on every card, as the Vulkan back end's on Windows AMD and Intel (its NVIDIA's at once is not measured here).
/// RX_D3D12_KEEP_RETIRED=1 keeps them, as before; =0 closes them once the GPU passed them, without the wait
retired_give_back::Mode keep_mode() {
    static const retired_give_back::Mode m = [] {
        const char* v = getenv("RX_D3D12_KEEP_RETIRED");
        return retired_give_back::mode(v && *v, env_on("RX_D3D12_KEEP_RETIRED"), true, false);
    }();
    return m;
}

/// o retired (replay_mu): the game freed its pool, or made it again larger. unsettle: pools_open_all looks at its start again
void retire(Opened* o, bool unsettle) {
    o->retired_ms = work_clock() / 1000000, o->retired_at = dev.signaled + 1;
    if (unsettle) {   // (freed: its pages are something else's from now on, and nothing goes back to them)
        if (o->copy_cpu) copies().drop(o->copy_cpu, o->hi - o->lo);
        for (const auto& r : o->subs)
            if (r->copy_cpu) copies().drop(r->copy_cpu, r->hi - r->lo);
    }
    retired.push_back(o);
    if (unsettle) unsettled.push_back(o->pool_lo);
}

/// o the newest opening at pool start lo (replay_mu, opened_mu held): the one there before, smaller, retired (its pages are o's)
void opened_set(uint64_t lo, Opened* o) {
    Opened*& at = opened[lo];
    if (at && at != o && keep_mode() != retired_give_back::Mode::KEEP) retire(at, false);
    at = o;
    opened_gen.fetch_add(1, std::memory_order_release);
}

/// The bytes of [lo, hi) in guest memory that are currently MEM_COMMIT
uint64_t committed_bytes_in(uint64_t lo, uint64_t hi) {
    uint8_t* const base = host->guest_base();
    if (!base || hi <= lo) return 0;
    uint8_t* const p = base + lo;
    uint8_t* const end = base + hi;
    uint64_t total = 0;
    for (uint8_t* q = p; q < end;) {
        MEMORY_BASIC_INFORMATION mi{};
        if (VirtualQuery(q, &mi, sizeof mi) != sizeof mi) break;
        uint8_t* r_end = std::min(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize, end);
        if (mi.State == MEM_COMMIT) total += (uint64_t)(r_end - q);
        q = r_end > q ? r_end : q + 0x1000;
    }
    return total;
}

/// The pages of [p, p + n) that are only reserved, committed (false: part of it is not in the guest window's reserve)
bool commit_reserved(uint8_t* p, uint64_t n, uint64_t* committed_out = nullptr) {
    uint64_t added = 0;
    for (uint8_t* q = p; q < p + n;) {
        MEMORY_BASIC_INFORMATION mi{};
        if (VirtualQuery(q, &mi, sizeof mi) != sizeof mi || mi.State == MEM_FREE) return false;
        uint8_t* end = std::min(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize, p + n);
        if (mi.State == MEM_RESERVE) {
            if (!VirtualAlloc(q, (SIZE_T)(end - q), MEM_COMMIT, PAGE_READWRITE)) return false;
            added += (uint64_t)(end - q);
        }
        q = end;
    }
    st_pool_eager_commit.fetch_add(added, std::memory_order_relaxed);
    if (committed_out) *committed_out = added;
    return true;
}

/// The bytes of [p, p + n) that are not committed (first: where the first such page is, and its state). A heap opened over a page
/// that is not committed leaves the GPU a hole there: a page fault where a shader reads it (the debug layer's error 1112)
uint64_t not_committed(uint8_t* p, uint64_t n, uint8_t** first, DWORD* state) {
    uint64_t bytes = 0;
    for (uint8_t* q = p; q < p + n;) {
        MEMORY_BASIC_INFORMATION mi{};
        if (VirtualQuery(q, &mi, sizeof mi) != sizeof mi) {
            if (!bytes) *first = q, *state = 0;
            return bytes + (uint64_t)(p + n - q);
        }
        uint8_t* end = std::min(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize, p + n);
        if (mi.State != MEM_COMMIT) {
            if (!bytes) *first = q, *state = mi.State;
            bytes += (uint64_t)(end - q);
        }
        q = end;
    }
    return bytes;
}

/// The pool [lo, hi), opened as o, in guest memory's page table (d3d_draw.cpp page_table): each 4 KB page of it in the table's
/// windows points into a raw view of o's buffer, one view per 512 MB of it (a raw view's reach: 2^27 words), made at its first
/// map and kept until it closes. A pool opened again larger takes its pages over; the old one's views stay as good, over the
/// same memory, until it closes
void pages_map_span(ID3D12Resource* buf, uint64_t olo, uint64_t ohi, std::vector<int64_t>& views, uint64_t lo, uint64_t hi) {
    uint64_t* t = page_table();
    if (!t || !buf) return;
    constexpr uint64_t kReach = 1ull << 29;
    if (const size_t n = (size_t)((ohi - olo + kReach - 1) / kReach); views.size() < n) views.resize(n, -1);
    const uint64_t m0 = std::max(lo & ~0xFFFull, olo), m1 = std::min((hi + 0xFFF) & ~0xFFFull, ohi);
    for (uint64_t c = olo; c < ohi; c += kReach) {
        const uint64_t n = std::min(ohi - c, kReach), c0 = std::max(c, m0), c1 = std::min(c + n, m1);
        if (c0 >= c1 || mkwvk::page_table_outside(c0, c1) == c1 - c0) continue;
        int64_t& h = views[(c - olo) / kReach];
        if (h < 0) h = page_view(buf, c - olo, n);
        if (h < 0) {
            static bool told;
            if (!told) told = true, logf("d3d12: the page table has no view left for pool %#llx: pointers into it read 0", (unsigned long long)lo);
            return;
        }
        for (const mkwvk::PageWindow& w : kPagesWindows) {
            const uint64_t a0 = std::max(c0, w.base), a1 = std::min(c1, w.base + w.bytes);
            if (a0 >= a1) continue;
            const uint64_t first = w.first + ((a0 - w.base) >> 12), count = (a1 - a0 + 0xFFF) >> 12;
            uint64_t* const shadow = page_table_shadow();   // (RX_D3D12_MIRROR_PAGES: its twin's, made from these)
            if (shadow) page_table_shadow_commit(first, count);
            for (uint64_t i = 0; i < count; i++) {
                const uint64_t e = (uint64_t)h << 32 | (a0 - c + (i << 12));
                t[first + i] = e;
                if (shadow) shadow[first + i] = e;
            }
            mirror_pages_range(a0, a1);
        }
    }
}

void pages_map(Opened& o, uint64_t lo, uint64_t hi) {
    if (o.split) {
        for (auto& s : o.subs)
            if (s->buf) pages_map_span(s->buf.get(), s->lo, s->hi, s->views, lo, hi);
        return;
    }
    pages_map_span(o.buf.get(), o.lo, o.hi, o.views, lo, hi);
}

void pages_unmap_span(uint64_t olo, uint64_t ohi, const std::vector<int64_t>& views) {
    uint64_t* const t = page_table();
    uint64_t* const shadow = page_table_shadow();
    if (!t || !shadow) return;
    for (const mkwvk::PageWindow& w : kPagesWindows) {
        const uint64_t a0 = std::max(olo, w.base), a1 = std::min(ohi, w.base + w.bytes);
        if (a0 >= a1) continue;
        const uint64_t first = w.first + ((a0 - w.base) >> 12), count = (a1 - a0) >> 12;
        uint64_t from = count, to = 0;
        for (uint64_t i = 0; i < count;) {
            uint64_t r_end = first + count;
            if (!page_table_shadow_committed(first + i, &r_end)) {
                i = r_end > first ? r_end - first : count;
                continue;
            }
            const uint64_t i_end = std::min<uint64_t>(count, r_end - first);
            for (; i < i_end; i++) {
                const uint64_t e = shadow[first + i];
                if (!e || std::find(views.begin(), views.end(), (int64_t)(e >> 32)) == views.end()) continue;
                t[first + i] = 0, shadow[first + i] = 0;
                from = std::min(from, i), to = i + 1;
            }
        }
        if (from < to) mirror_pages_range(a0 + (from << 12), a0 + (to << 12));
    }
}

/// The page table's entries over o that point into its views gone, and its twin's (RX_D3D12_MIRROR_PAGES): those of a pool
/// opened since over the same pages stay. Found in the table's copy the CPU wrote (the table itself is write-combined)
void pages_unmap(const Opened& o) {
    if (o.split) {
        for (const auto& s : o.subs) pages_unmap_span(s->lo, s->hi, s->views);
        return;
    }
    pages_unmap_span(o.lo, o.hi, o.views);
}

/// The copy c of guest memory [lo, hi), whole 64 KB blocks, kept in step for the pages of it the game's pool [pool_lo, pool_hi) has:
/// the rest of its first and last block may be another pool's, which has a copy of its own
void copy_add(uint64_t lo, uint64_t hi, uint8_t* c, uint64_t pool_lo, uint64_t pool_hi) {
    const uint64_t a = std::max(lo, pool_lo & ~0xFFFull), b = std::min(hi, (pool_hi + 0xFFF) & ~0xFFFull);
    // (a copy of 200 MB is the largest thing beside the game's own memory: whether a smaller one would do)
    const bool look = b > a && b - a >= 32ull << 20;
    uint64_t empty = 0;
    copies().add(a, b, host->guest_base() + a, c + (a - lo), dev.signaled + 1, look ? &empty : nullptr);
    if (look)
        logf("d3d12: the game's memory %#llx-%#llx, copied for the GPU: %.1f of %.1f MB of it hold nothing but zeros", (unsigned long long)a,
             (unsigned long long)b, (double)empty / 1048576.0, (double)(b - a) / 1048576.0);
}

/// (replay_mu) Guest memory [lo, hi), whole 64 KB blocks, opened for split pool o, in place or as a copy; null: it did not (hr)
std::unique_ptr<SubRun> run_open(const Opened& o, uint64_t lo, uint64_t hi, HRESULT& hr, uint64_t* added) {
    auto r = std::make_unique<SubRun>();
    r->lo = lo, r->hi = hi;
    uint8_t* const p = host->guest_base() + lo;
    // (a copy's pages of the game's need no memory: what the game has not used reads as zeros in the copy too)
    if (!copy_pools() && !commit_reserved(p, hi - lo, added)) return nullptr;
    if (copy_pools()) {
        if (FAILED(hr = copy_buffer(hi - lo, r->buf.put(), &r->copy_cpu)) || !r->copy_cpu) return nullptr;
        copy_add(lo, hi, r->copy_cpu, o.pool_lo, o.pool_hi);
    } else if (FAILED(hr = place_buffer(p, hi - lo, r->heap.put(), r->buf.put()))) {
        return nullptr;
    }
    name_object(r->buf.get(), "guest pool %#llx-%#llx, a part", (unsigned long long)lo, (unsigned long long)hi);
    return r;
}

/// (replay_mu) The committed blocks of [lo, hi) of a split pool: the end of the last one that holds a committed page (and, when
/// skip_zero is set, non-zero bytes); lo: none
uint64_t committed_end(uint64_t lo, uint64_t hi, bool skip_zero = false) {
    uint8_t* const base = host->guest_base();
    if (!skip_zero) {
        uint64_t last = lo;
        for (uint64_t a = lo; a < hi;) {
            MEMORY_BASIC_INFORMATION mi{};
            if (VirtualQuery(base + a, &mi, sizeof mi) != sizeof mi) break;
            const uint64_t end = (uint64_t)(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize - base);
            if (end <= a) break;
            if (mi.State == MEM_COMMIT) last = std::min(end, hi);
            a = end;
        }
        return last;
    }
    struct Span { uint64_t lo, hi; bool readable; };
    std::vector<Span> spans;
    for (uint64_t a = lo; a < hi;) {
        MEMORY_BASIC_INFORMATION mi{};
        if (VirtualQuery(base + a, &mi, sizeof mi) != sizeof mi) break;
        const uint64_t end = (uint64_t)(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize - base);
        if (end <= a) break;
        if (mi.State == MEM_COMMIT) {
            const bool readable = mi.Protect != 0 && (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
            spans.push_back({a, std::min(end, hi), readable});
        }
        a = end;
    }
    for (size_t i = spans.size(); i-- > 0;) {
        const auto [span_lo, span_hi, readable] = spans[i];
        if (!readable) return std::min(span_hi, hi);
        const uint64_t first_block = span_lo & ~(kOpenAlign - 1);
        const uint64_t last_block = (span_hi - 1) & ~(kOpenAlign - 1);
        for (uint64_t b = last_block;; b -= kOpenAlign) {
            const uint64_t s0 = std::max(b, span_lo);
            const uint64_t s1 = std::min(b + kOpenAlign, span_hi);
            if (!block_all_zero(base + s0, (size_t)(s1 - s0))) return std::min(b + kOpenAlign, hi);
            if (b <= first_block) break;
        }
    }
    return lo;
}

/// (replay_mu) The whole blocks [a, b) of a split pool opened as one part, in place of the parts inside them (none reaches past
/// them), which close once the GPU passed them. false: it did not open (hr)
bool part_open(Opened& o, uint64_t a, uint64_t b, HRESULT& hr, uint64_t* added) {
    const int64_t t0 = work_clock();
    {
        std::unique_lock lk(opened_mu);   // (as open_pool's: the pages the game frees meanwhile are zeroed, not decommitted)
        opening_lo = a, opening_hi = b;
    }
    std::unique_ptr<SubRun> r = run_open(o, a, b, hr, added);
    const bool opened_it = r != nullptr;
    if (r) {
        // (the runs it takes the place of, as a pool of their own that the game freed: they close as one does)
        auto gone = std::make_unique<Opened>();
        gone->split = true, gone->lo = a, gone->hi = b, gone->pool_lo = ~0ull;
        // (a copy's: the pool's own pages, as the rest of its end blocks may be another pool's)
        const bool copy = copy_pools();
        pages_map_span(r->buf.get(), a, b, r->views, copy ? std::max(a, o.pool_lo) : a, copy ? std::min(b, o.pool_hi) : b);
        std::unique_lock lk(opened_mu);
        for (auto it = o.subs.begin(); it != o.subs.end();) {
            if ((*it)->lo >= a && (*it)->hi <= b) gone->subs.push_back(std::move(*it)), it = o.subs.erase(it);
            else ++it;
        }
        cover.add(a, b, 1);
        const auto at = std::find_if(o.subs.begin(), o.subs.end(), [&](const auto& x) { return x->lo > a; });
        o.subs.insert(at, std::move(r));
        if (copy) copied_note_peak(copied_bytes_locked());
        if (!gone->subs.empty()) {
            retire(gone.get(), false);
            opened_all.push_back(std::move(gone));
        }
        work_add(kWorkPoolOpen, work_clock() - t0, (int64_t)(b - a));
    }
    std::unique_lock lk(opened_mu);
    opening_lo = 0, opening_hi = 0;
    return opened_it;
}

/// (replay_mu) A split pool opened further, so that one buffer holds [lo, lo + need): the game came to use pages that were only
/// reserved when it opened (a pool opened before it was filled read as zeros there for good). What a shader writes is opened
/// whether it is committed or not, what it reads as far as it is. With the runs that touch it, which close once the GPU passed
/// them, and some room past it, a quarter of what is there, so that a pool filled bit by bit is not opened again for each.
/// false: there is more of it than is open, and it did not open
bool pool_grow(Opened& o, uint64_t lo, uint64_t need, bool written) {
    const uint64_t gen = memory_generation();
    if (o.bare_gen != gen) o.bare.clear(), o.bare_gen = (uint32_t)gen;
    uint64_t hi = std::min(lo + std::max<uint64_t>(need, 1), o.hi);
    // (what there was no room for, no_room: this range; in a pool open in parts any as large, to the MB, as each of its hundreds of
    // parts would try for itself otherwise)
    const uint64_t asked = o.parts ? o.lo : lo & ~(kOpenAlign - 1);
    const auto room_to = [&](uint64_t to) { return o.parts ? o.lo + ((to - lo + kPart - 1) & ~(kPart - 1)) : to; };
    if (!written) {
        const uint64_t block = lo & ~(kOpenAlign - 1);
        if (const auto it = o.bare.find(block); it != o.bare.end() && hi <= it->second) return true;
        if (no_room.waits(asked, room_to(hi), work_clock())) return false;   // (before the system is asked: some 0.2 ms on a console)
        const uint64_t end = committed_end(lo, hi, o.zero_skipped);
        bool held = false;
        for (const auto& r : o.subs) held = held || (r->lo <= lo && r->hi >= end);
        if (end <= lo || held) {
            uint64_t& to = o.bare[block];
            to = std::max(to, hi);
            return true;
        }
        hi = end;
    }
    const uint64_t asked_to = room_to(hi);
    if (no_room.waits(asked, asked_to, work_clock())) return false;
    const auto [a, b] = next_run(o.subs, lo, hi, o.hi, kOpenAlign, o.parts);
    HRESULT hr = S_OK;
    uint64_t added = 0;
    static int told, failed;
    const bool opened_it = part_open(o, a, b, hr, &added);
    if (!opened_it) {
        if (hr == E_OUTOFMEMORY) {
            // (a copy open in runs is one in parts from here on, so that its blocks wait together: each tried for itself, with the system
            // asked for its pages, https://github.com/yeetbot159/yeetshot/issues/59. Only what its draws use of it is opened, as before)
            if (!o.parts && copy_pools()) {
                o.parts = true, o.fill_at = o.hi;
                o.lazy_reason = LazyReason::no_room;
            }
            no_room.refused(o.parts ? o.lo : asked, room_to(hi), work_clock());
        } else o.bare[lo & ~(kOpenAlign - 1)] = hi;
        if (failed++ < 16)
            logf("d3d12: pool %#llx: %#llx-%#llx of it did not open (%#lx)", (unsigned long long)o.lo, (unsigned long long)a,
                 (unsigned long long)b, (unsigned long)hr);
    } else {
        if (told++ < 32)
            logf("d3d12: pool %#llx (%llu MB): opened further, %#llx-%#llx (%.1f MB, %.1f MB of it not used yet)", (unsigned long long)o.lo,
                 (unsigned long long)((o.hi - o.lo) >> 20), (unsigned long long)a, (unsigned long long)b, (double)(b - a) / 1048576.0,
                 (double)added / 1048576.0);
    }
    return opened_it;
}

int64_t read_short_at = 0;   // (replay_mu; work_clock: when pool_widen last found no room, pools_read_short)

/// (replay_mu) A shader reads a split pool from gpu on up to `to` through a pointer whose size nobody knows (kBareNeed): one
/// buffer made of the part gpu is in and all there are up to there. A view reaches no further than its buffer, and past it a shader
/// reads 0. The game's froxel fog finds its light probes up to ~130 MB past such a pointer and takes an overbright constant where
/// they read 0: a white haze over the picture (gpu/vk/vk_draw.cpp, the same binding). A pool of 149 MB was in 33 parts on a Series
/// S since the blocks of zeros are left out of its copy. Only with room for it, and tried again every kWideNs at most: the parts
/// stay beside it until the GPU passed them
void pool_widen(Opened& o, uint64_t gpu, uint64_t to) {
    constexpr int64_t kWideNs = 2'000'000'000;
    const SubRun *at = nullptr, *last = nullptr;
    size_t n = 0;
    for (const auto& r : o.subs) {   // (by address)
        if (gpu >= r->lo && gpu < r->hi) at = r.get();
        if (r->hi > gpu && r->lo < to) last = r.get(), n++;
    }
    if (!last || last == at) return;
    const int64_t now = work_clock();
    if (o.wide_at && now - o.wide_at < kWideNs) return;
    o.wide_at = now;
    const uint64_t a = at ? at->lo : gpu & ~(kOpenAlign - 1), end = last->hi;
    // (some room past the last part, so that a pool still being filled is not copied whole again for each part that comes)
    uint64_t b = std::min(o.hi, end + ((end - a) / 8 & ~(kOpenAlign - 1)));
    for (const auto& r : o.subs)
        if (r->lo >= end) b = std::min(b, r->lo);
    const uint64_t needs = copy_pools() ? b - a : b - a - std::min(b - a, committed_bytes_in(a, b));
    // (asked quietly: memory_room's refusal lets textures go, for something that waits)
    constexpr uint64_t kSpareMb = 192;
    const uint64_t limit = memory_limit_mb(), used = limit ? process_memory_mb() : 0;
    HRESULT hr = S_OK;
    uint64_t added = 0;
    const bool room = !limit || used + (needs >> 20) + kSpareMb <= limit;
    const uint64_t had = at ? at->hi - gpu : 0;   // (at goes with part_open)
    const bool done = room && part_open(o, a, b, hr, &added);
    if (!done) read_short_at = now;
    static int told, refused;
    if (done ? told++ < 32 : refused++ < 16)
        logf("d3d12: pool %#llx (%llu MB): a shader reads on from %#llx through a pointer, past the %.1f MB of its part: %zu parts %s "
             "%.1f MB%s", (unsigned long long)o.lo, (unsigned long long)((o.hi - o.lo) >> 20), (unsigned long long)gpu,
             (double)had / 1048576.0, n, done ? "are one now, of" : "stay apart, and it reads 0 there (light probes: a white haze): no room for",
             (double)(b - a) / 1048576.0, done ? "" : ", tried again");
}

/// The pool [lo, hi) opened (replay_mu held; null: it did not, and why is logged)
Opened* open_pool(uint64_t lo, uint64_t hi) {
    const bool copy = copy_pools();
    if (!copy) {
        if (!dev13_tried) {
            dev13_tried = true;
            if (FAILED(dev.dev->QueryInterface(IID_PPV_ARGS(dev13.put()))))
                logf("d3d12: no ID3D12Device13 in this runtime: guest memory is not opened in place, storage buffers are copies");
        }
        if (!dev13) return nullptr;
    }
    // (made again at the start of a pool the game freed, no larger, before that one closed: that one is taken back, its entries
    // made again where they went)
    const uint64_t end = (hi + kOpenAlign - 1) & ~(kOpenAlign - 1);
    for (size_t i = retired.size(); i-- > 0;) {
        Opened* const back = retired[i];
        if (copy || back->pool_lo != lo || back->hi < end) continue;   // (a copy went out of step as the game freed its pool)
        retired.erase(retired.begin() + (std::ptrdiff_t)i);
        if (back->closed_at) closing_bytes -= back->hi - back->lo;
        back->retired_ms = -1, back->retired_at = 0, back->closed_at = 0;
        back->freed_pages.store(0, std::memory_order_relaxed);
        for (uint64_t i = 0; i < back->freed_words; ++i) back->freed_bits[i].store(0, std::memory_order_relaxed);
        taken_back++;
        pages_map(*back, lo, hi);
        std::unique_lock lk(opened_mu);
        opened_set(lo, back);
        if (copy) copied_note_peak(copied_bytes_locked());
        return back;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t olo = lo & ~(kOpenAlign - 1), ohi = (hi + kOpenAlign - 1) & ~(kOpenAlign - 1);
    // (covered from here, before its pages are committed: the host zeroes the pages of it the game frees from now on rather than
    // decommitting them, inplace_covers. The game frees pages beside its pools as they are made, the 64 KB rounding's among them;
    // one decommitted after commit_reserved and before the heap took it was a hole in the heap, and a page fault in a draw later)
    struct Opening {
        Opening(uint64_t a, uint64_t b) {
            std::unique_lock lk(opened_mu);
            opening_lo = a, opening_hi = b;
        }
        ~Opening() {
            std::unique_lock lk(opened_mu);
            opening_lo = 0, opening_hi = 0;
        }
    } opening(olo, ohi);
    // (o after the opening: its heap, if one opens, goes first on every way out, while the opening still covers its pages. A heap
    // opened in place holds them, and the host's MEM_DECOMMIT of those the game frees is refused under it)
    auto o = std::make_unique<Opened>();
    o->lo = olo, o->hi = ohi;
    o->pool_lo = lo, o->pool_hi = hi;
    {
        const uint64_t pages = (o->hi - o->lo) >> 12;
        o->freed_total = pages;
        o->freed_words = (pages + 63) / 64;
        o->freed_bits = std::make_unique<std::atomic<uint64_t>[]>(o->freed_words);
    }
    uint8_t* p = host->guest_base() + o->lo;   // (below 1 TB a pool's GPU address is its guest address)
    const char* why = nullptr;
    HRESULT hr = S_OK;
    if (!host->guest_base() || o->hi > host->guest_size()) why = "it is not in the guest window";
    bool split_done = false;
    if (!why) {
        static const bool split_sparse = env_on("RX_D3D12_SPLIT_SPARSE_POOLS");
        static const bool skip_zero = env_int("RX_D3D12_COPY_SKIP_ZERO", 1) != 0;
        if (split_sparse || copy) {
            const uint64_t pool_sz = o->hi - o->lo;
            const bool drop_zeros = copy && skip_zero && pool_sz >= (4ull << 20);
            std::vector<std::pair<uint64_t, uint64_t>> runs;
            uint64_t comm_sum = 0, committed_raw = 0, raw_end = 0;
            for (uint8_t* q = p; q < p + pool_sz;) {
                MEMORY_BASIC_INFORMATION mi{};
                if (VirtualQuery(q, &mi, sizeof mi) != sizeof mi || mi.State == MEM_FREE) break;
                uint8_t* const r_end = std::min(static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize, p + pool_sz);
                if (mi.State == MEM_COMMIT) {
                    const uint64_t r0 = (o->lo + (uint64_t)(q - p)) & ~(kOpenAlign - 1);
                    const uint64_t r1 = std::min(o->hi, (o->lo + (uint64_t)(r_end - p) + kOpenAlign - 1) & ~(kOpenAlign - 1));
                    if (r1 > raw_end) committed_raw += r1 - std::max(r0, raw_end), raw_end = r1;
                    const bool readable = mi.Protect != 0 && (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
                    if (!drop_zeros || !readable) {
                        if (!runs.empty() && r0 <= runs.back().second + (256ull << 10))
                            runs.back().second = std::max(runs.back().second, r1);
                        else
                            runs.push_back({r0, r1});
                    } else {
                        for (uint64_t b = r0; b < r1; b += kOpenAlign) {
                            const uint64_t b_end = std::min(b + kOpenAlign, o->hi);
                            uint8_t* const s0 = std::max(p + (b - o->lo), q);
                            uint8_t* const s1 = std::min(p + (b_end - o->lo), r_end);
                            if (block_all_zero(s0, (size_t)(s1 - s0))) continue;
                            if (!runs.empty() && b <= runs.back().second + (256ull << 10))
                                runs.back().second = std::max(runs.back().second, b_end);
                            else
                                runs.push_back({b, b_end});
                        }
                    }
                }
                q = r_end > q ? r_end : q + 0x1000;
            }
            if (drop_zeros && runs.size() > 64) coalesce_runs(runs, 64);
            for (const auto& [r0, r1] : runs) comm_sum += r1 - r0;
            const uint64_t skipped_zero = drop_zeros && committed_raw > comm_sum ? committed_raw - comm_sum : 0;
            static const uint64_t split_min = (uint64_t)std::max(1, env_int("RX_D3D12_SPLIT_MIN_MB", 1)) << 20;
            static const uint64_t split_max = (uint64_t)std::max(0, env_int("RX_D3D12_SPLIT_MAX_MB", 0)) << 20;
            const bool size_ok = pool_sz >= split_min && (!split_max || pool_sz <= split_max);
            if (runs.empty() && pool_sz >= (1ull << 20)) {
                o->split = split_done = true;   // (nothing of it used yet: pool_grow opens what comes to be)
                o->zero_skipped_bytes = skipped_zero, o->copy_target_bytes = comm_sum;
                if (skipped_zero >= (1ull << 20))
                    o->zero_skipped = true, o->parts = true, o->fill_at = o->hi, o->lazy_reason = LazyReason::zero_skip;
            } else if (size_ok && !runs.empty() && runs.size() <= 64 && pool_sz >= (1ull << 20) && pool_sz - comm_sum >= (1ull << 20)) {
                uint64_t total_added = 0;
                bool ok = true;
                for (const auto& [r0, r1] : runs) {
                    uint64_t added = 0;
                    auto sr = run_open(*o, r0, r1, hr, &added);
                    if (!sr) {
                        ok = false;
                        break;
                    }
                    total_added += added;
                    o->subs.push_back(std::move(sr));
                }
                // (no room for all of them: those there are stay, and the draws open what they use of the rest. They were let go again,
                // and copied anew at the next try, https://github.com/yeetbot159/yeetshot/issues/48)
                if (!ok && copy && hr == E_OUTOFMEMORY) {
                    ok = true;
                    o->parts = true, o->fill_at = o->lo;
                    o->lazy_reason = LazyReason::no_room;
                }
                if (ok) {
                    o->split = split_done = true;
                    o->zero_skipped_bytes = skipped_zero, o->copy_target_bytes = comm_sum;
                    if (skipped_zero >= (1ull << 20)) {
                        o->zero_skipped = true;
                        if (!o->parts)
                            o->parts = true, o->fill_at = o->hi, o->lazy_reason = LazyReason::zero_skip;   // (pools_fill leaves the zero holes closed; CPU writes still open them)
                    }
                    static int split_told = 0;
                    if (split_told++ < 40) {
                        if (skipped_zero > 0)
                            logf("d3d12: open_pool %#llx (%llu MB): split into %zu runs (%llu MB opened, %llu MB holes left uncommitted, %.1f MB zeros skipped, %.1f MB pad-commit)",
                                 (unsigned long long)o->lo, (unsigned long long)(pool_sz >> 20), o->subs.size(),
                                 (unsigned long long)(comm_sum >> 20),
                                 (unsigned long long)((pool_sz > committed_raw ? pool_sz - committed_raw : 0) >> 20),
                                 skipped_zero / 1048576.0, total_added / 1048576.0);
                        else
                            logf("d3d12: open_pool %#llx (%llu MB): split into %zu committed runs (%llu MB opened, %llu MB holes left uncommitted, %.1f MB pad-commit)",
                                 (unsigned long long)o->lo, (unsigned long long)(pool_sz >> 20), o->subs.size(),
                                 (unsigned long long)(comm_sum >> 20), (unsigned long long)((pool_sz - comm_sum) >> 20),
                                 total_added / 1048576.0);
                    }
                } else {
                    for (const auto& r : o->subs)
                        if (r->copy_cpu) copies().drop(r->copy_cpu, r->hi - r->lo);
                    o->subs.clear();
                }
            }
        }
    }
    if (!why && !copy && !split_done) {
        uint64_t pool_added = 0;
        for (int attempt = 0; !why; attempt++) {
            uint64_t this_added = 0;
            if (!commit_reserved(p, o->hi - o->lo, &this_added)) {
                why = "its pages did not commit";
                break;
            }
            pool_added += this_added;
            if (FAILED(hr = dev13->OpenExistingHeapFromAddress1(p, (SIZE_T)(o->hi - o->lo), IID_PPV_ARGS(o->heap.put())))) {
                why = "OpenExistingHeapFromAddress1 refused it";
                break;
            }
            // (a free the host checked before the range was covered may decommit a page after commit_reserved: the heap is opened
            // again over it, committed again)
            uint8_t* first = nullptr;
            DWORD state = 0;
            const uint64_t bytes = not_committed(p, o->hi - o->lo, &first, &state);
            if (!bytes) break;
            static std::atomic<int> holes_told{0};
            if (holes_told++ < 20)
                logf("d3d12: pool %#llx-%#llx: %llu bytes from %#llx were decommitted as it opened (state %#lx): opened again",
                     (unsigned long long)o->lo, (unsigned long long)o->hi, (unsigned long long)bytes,
                     (unsigned long long)(o->lo + (uint64_t)(first - p)), (unsigned long)state);
            o->heap.reset();
            if (attempt >= 3) why = "its pages were decommitted each time it opened";
        }
        if (!why) {
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = o->hi - o->lo;
            rd.Height = 1, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (FAILED(hr = dev.dev->CreatePlacedResource(o->heap.get(), 0, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                          IID_PPV_ARGS(o->buf.put()))))
                why = "no buffer could be placed in it";
        }
        if (pool_added >= (1ull << 20)) {
            static int eager_logged = 0;
            if (eager_logged++ < 40)
                logf("d3d12: open_pool %#llx (%llu MB) eagerly committed %llu MB of untouched MEM_RESERVE pages",
                     (unsigned long long)o->lo, (unsigned long long)((o->hi - o->lo) >> 20), (unsigned long long)(pool_added >> 20));
        }
    } else if (!why && copy && !split_done) {
        static const bool parts_lazy = env_int("RX_D3D12_COPY_PARTS_LAZY", 0) != 0;
        static const uint64_t parts_min_mb = (uint64_t)std::max(0, env_int("RX_D3D12_COPY_PARTS_MIN_MB", 32)) << 20;
        const int level = parts_lazy ? 0 : memory_level();
        if ((parts_lazy || level >= 1) && o->hi - o->lo >= parts_min_mb) {
            // (large pools at low headroom: opened on use and filled a piece a present once memory is there again)
            o->split = o->parts = true, o->fill_at = o->lo, o->copy_target_bytes = o->hi - o->lo;
            if (parts_lazy) o->lazy_reason = LazyReason::parts_lazy;
            else o->lazy_reason = LazyReason::memory_level, o->lazy_level = level;
        } else if (SUCCEEDED(hr = copy_buffer(o->hi - o->lo, o->buf.put(), &o->copy_cpu)) && o->copy_cpu) {
            copy_add(o->lo, o->hi, o->copy_cpu, lo, hi);
        } else if (hr == E_OUTOFMEMORY && o->hi - o->lo > kPart) {
            // (one pool of 214 MB found no room in Hyrule Field on a Series S, and every draw copied each buffer it read there: 117 MB a
            // picture, https://github.com/yeetbot159/yeetshot/issues/48. Its draws copy the parts they use, once)
            o->buf.reset(), o->copy_cpu = nullptr;
            o->split = o->parts = true, o->fill_at = o->lo, o->copy_target_bytes = o->hi - o->lo;
            o->lazy_reason = LazyReason::no_room;
        } else {
            why = "no copy of it could be made";
        }
    }
    // (RenderDoc in the process: the buffer stays mapped. Its capture takes what the CPU writes into mapped memory at each submit,
    // and a heap opened in place is not mapped otherwise: a capture at the save took none of the game's writes into its pools,
    // mapped 79. Its replay still draws some targets otherwise than the game did: docs/d3d12-tools.md section 6.2)
    if (!why && diag_maps_pools() && o->buf) {
        void* mapped = nullptr;
        const D3D12_RANGE none{0, 0};
        static bool map_told;
        if (FAILED(hr = o->buf->Map(0, &none, &mapped)) && !map_told)
            map_told = true, logf("d3d12: pool %#llx could not be mapped (%#lx): a RenderDoc capture misses the game's writes into it",
                                  (unsigned long long)lo, (unsigned long)hr);
    }
    const auto took = std::chrono::steady_clock::now() - t0;
    const double ms = std::chrono::duration<double, std::milli>(took).count();
    work_add(kWorkPoolOpen, std::chrono::duration_cast<std::chrono::nanoseconds>(took).count(), (int64_t)(o->hi - o->lo));
    static int told;
    if (why) {
        if (hr != E_OUTOFMEMORY) open_refused[lo] = hi;
        else no_room.refused(lo, hi, work_clock());   // (tried again, but not at each use)
        if (told++ < 32)
            logf("d3d12: pool %#llx (%.1f MB) is not opened in place: %s (%#lx); its storage buffers are copies",
                 (unsigned long long)lo, (double)(hi - lo) / 1048576.0, why, (unsigned long)hr);
        return nullptr;
    }
    if (told++ < 32)
        logf("d3d12: pool %#llx (%.1f MB) %s in %.1f ms", (unsigned long long)lo, (double)(hi - lo) / 1048576.0,
             o->parts ? "copied for the GPU as far as there is room, the rest a part at a time as it is used" :
             copy     ? "copied for the GPU" : "opened in place", ms);
    if (o->heap) name_object(o->heap.get(), "guest pool %#llx-%#llx, opened in place", (unsigned long long)o->lo, (unsigned long long)o->hi);
    if (o->buf) name_object(o->buf.get(), "guest pool %#llx-%#llx", (unsigned long long)o->lo, (unsigned long long)o->hi);
    pages_map(*o, lo, hi);
    std::unique_lock lk(opened_mu);
    Opened* raw = o.get();
    if (raw->split)
        for (const auto& sr : raw->subs) cover.add(sr->lo, sr->hi, 1);
    else
        cover.add(raw->lo, raw->hi, 1);
    opened_all.push_back(std::move(o));
    opened_set(lo, raw);
    if (copy) copied_note_peak(copied_bytes_locked());
    return raw;
}

}  // namespace

ID3D12Resource* inplace_buffer(uint64_t gpu, uint64_t* offset, uint64_t* avail, uint64_t need, bool written) {
    static const bool off = env_on("RX_D3D12_NO_INPLACE");
    if (off || gpu >= kVirtualBase || dev.lost) return nullptr;
    const uint64_t reach = need & kBareNeed ? need & ~kBareNeed : 0;   // (a bare pointer's read: how far it may look)
    if (reach) need = 1;
    // (the thread's last pools, while the host's maps and the opened pools stay as they were: a view in one of them takes no
    // lock. Three shared locks a view were 3 % of the replay thread's time in Zora's River; RX_D3D12_LOCKED_LOOKUPS=1: each
    // takes them. One pool kept was not enough: a draw's views go from pool to pool, and in Castle Town's market the locks of
    // those that missed it were 2-3.7 % of the replay threads' time on the CPU)
    struct Last {
        uint64_t lo = 0, hi = 0;
        Opened* o = nullptr;
    };
    struct Kept {
        uint32_t maps = 0;
        uint64_t opened = 0;
        Last pools[8];
        unsigned next = 0;   // (the one the next miss takes)
    };
    thread_local Kept kept;
    const uint32_t maps = host->maps_generation();
    if (maps && maps == kept.maps && opened_gen.load(std::memory_order_acquire) == kept.opened && !lookups_locked())
        for (const Last& last : kept.pools)
            if (last.o && gpu >= last.lo && gpu < last.hi) {
                *offset = gpu - last.o->lo;
                *avail = last.o->hi - gpu;
                return last.o->buf.get();
            }
    const uint64_t opened_then = opened_gen.load(std::memory_order_acquire);
    pools_refresh();
    uint64_t lo, hi;
    {
        std::shared_lock lk(pools_mu);
        const Pool* p = pool_of(gpu);
        if (!p) return nullptr;
        lo = p->lo, hi = p->hi;
    }
    Opened* o = nullptr;
    {
        std::shared_lock lk(opened_mu);
        if (const auto it = opened.find(lo); it != opened.end() && opened_to(*it->second, hi)) o = it->second;
    }
    if (!o) {
        if (const auto it = open_refused.find(lo); it != open_refused.end() && it->second == hi) return nullptr;
        if (no_room.waits(lo, hi, work_clock())) return nullptr;
        if (!(o = open_pool(lo, hi))) return nullptr;
    }
    if (o->split) {
        if (reach && !written) pool_widen(*o, gpu, gpu + std::min(reach, o->hi - gpu));
        const auto held = [&]() -> const SubRun* {
            for (const auto& sr : o->subs)
                if (gpu >= sr->lo && gpu < sr->hi) return sr.get();
            return nullptr;
        };
        const SubRun* r = held();
        if (o->parts && !written) need = need == 1 ? kPart : need;   // (a bare pointer's: as much as its snapshot would hold)
        if (!r || r->hi - gpu < std::min(need, o->hi - gpu)) {
            const bool whole = pool_grow(*o, gpu, need, written);
            r = held();
            // (there is more of it, with no room: the snapshot holds more than the end of a part does)
            if (r && !whole && !written && r->hi - gpu < kPart) return nullptr;
        }
        if (!r) return nullptr;
        *offset = gpu - r->lo;
        *avail = r->hi - gpu;
        return r->buf.get();
    }
    if (kept.maps != maps || kept.opened != opened_then) {   // (the maps or the opened pools changed: none of the kept ones holds)
        kept = Kept{};
        kept.maps = maps, kept.opened = opened_then;
    }
    kept.pools[kept.next++ % 8] = {lo, hi, o};   // (a pool opened just now moved opened_gen past opened_then: the next view looks again)
    *offset = gpu - o->lo;
    *avail = o->hi - gpu;
    return o->buf.get();
}

bool inplace_current(ID3D12Resource* buf, uint64_t lo, uint64_t hi) {
    pools_refresh();
    static std::vector<Pool> in;   // (replay_mu) the game's pools that start in [lo, hi): a buffer starts at its pool's start
    in.clear();                    // rounded down to 64 KB
    {
        std::shared_lock lk(pools_mu);
        for (auto it = std::lower_bound(pools.begin(), pools.end(), lo, [](const Pool& p, uint64_t a) { return p.lo < a; });
             it != pools.end() && it->lo < hi; ++it)
            in.push_back(*it);
    }
    std::shared_lock lk(opened_mu);
    for (const Pool& p : in)   // (as inplace_buffer finds a pool's buffer)
        if (const auto it = opened.find(p.lo); it != opened.end() && opened_to(*it->second, p.hi)) {
            if (it->second->buf.get() == buf) return true;
            for (const auto& r : it->second->subs)
                if (r->buf.get() == buf) return true;
        }
    return false;
}

void pools_open_all() {
    static const bool off = env_on("RX_D3D12_NO_INPLACE");
    static uint32_t done = 0;
    static bool once = false;
    static int told = 0;
    // (by start, the pools the last look left opened or outside the page table: while a pool's range is the same it stays so, as
    // one opened again at their start is larger, and a look passes over it; one the game freed since, retired, is looked at
    // again (unsettled). The game maps and unmaps memory several times a frame, and the look after each change went over every
    // pool, a shared lock and two lookups each: 4-7.5 % of the replay threads' time on the CPU walking in Castle Town's market.
    // A pool made again at its start, within what is opened there, is mapped again: of its pages, those past the one before
    // pointed nowhere, or into a pool opened over them before, which closes)
    static std::vector<Pool> all, settled, next;
    if (off || dev.lost) return;
    const uint32_t g = host->maps_generation();
    if (once && g == done) return;
    once = true, done = g;
    pools_refresh();
    {
        std::shared_lock lk(pools_mu);
        all = pools;
    }
    if (!unsettled.empty()) {
        std::sort(unsettled.begin(), unsettled.end());
        settled.erase(std::remove_if(settled.begin(), settled.end(),
                                     [](const Pool& p) { return std::binary_search(unsettled.begin(), unsettled.end(), p.lo); }),
                      settled.end());
        unsettled.clear();
    }
    int made = 0, refused = 0;
    uint64_t bytes = 0;
    next.clear();
    auto s = settled.cbegin();
    for (const Pool& p : all) {
        while (s != settled.cend() && s->lo < p.lo) ++s;
        const bool same = s != settled.cend() && s->lo == p.lo && s->hi == p.hi;
        if (same || p.lo >= kVirtualBase || mkwvk::page_table_outside(p.lo, p.hi) == p.hi - p.lo) {
            next.push_back(p);
            continue;
        }
        Opened* at = nullptr;
        {
            std::shared_lock lk(opened_mu);
            if (const auto it = opened.find(p.lo); it != opened.end() && opened_to(*it->second, p.hi)) at = it->second;
        }
        if (at) {
            pages_map(*at, p.lo, p.hi);
        } else {
            if (const auto it = open_refused.find(p.lo); it != open_refused.end() && it->second == p.hi) continue;
            if (no_room.waits(p.lo, p.hi, work_clock())) continue;
            static const int lazy = env_int("RX_D3D12_LAZY_POOLS", 0);
            if (lazy >= 3) {
                next.push_back(p);
                continue;
            }
            if (lazy > 0 && p.hi - p.lo >= (16ull << 20)) {
                if (lazy >= 2) {
                    next.push_back(p);
                    continue;
                }
                const uint64_t comm = committed_bytes_in(p.lo, p.hi);
                if (comm < (p.hi - p.lo) / 4) continue;
            }
            if (!open_pool(p.lo, p.hi)) {
                refused++;
                continue;
            }
            made++, bytes += p.hi - p.lo;
        }
        next.push_back(p);
    }
    settled.swap(next);
    if ((made || refused) && told++ < 16)
        logf("d3d12: page table: %d pools opened in place for it (%.1f MB), %d refused; %lld views of them in all", made,
             (double)bytes / 1048576.0, refused, (long long)page_views_used());
}

void pool_spans(std::vector<VaSpan>& out) {
    std::shared_lock lk(opened_mu);
    char b[96];
    for (const auto& o : opened_all) {
        if (o->split) {
            for (const auto& sr : o->subs)
                if (sr->buf) {
                    snprintf(b, sizeof b, "pool %#llx-%#llx subrun opened in place", (unsigned long long)sr->lo, (unsigned long long)sr->hi);
                    out.push_back({sr->buf->GetGPUVirtualAddress(), sr->buf->GetGPUVirtualAddress() + (sr->hi - sr->lo), b});
                }
        } else if (o->buf) {
            snprintf(b, sizeof b, "pool %#llx-%#llx opened in place", (unsigned long long)o->lo, (unsigned long long)o->hi);
            out.push_back({o->buf->GetGPUVirtualAddress(), o->buf->GetGPUVirtualAddress() + (o->hi - o->lo), b});
        }
    }
}

buffer_copy::Held inplace_held(uint64_t lo, uint64_t hi) {
    using buffer_copy::Held;
    static const bool off = env_on("RX_D3D12_NO_INPLACE");
    if (off || hi <= lo || hi > kVirtualBase || dev.lost) return Held::None;
    pools_refresh();
    uint64_t start = 0, end = 0;
    {
        std::shared_lock lk(pools_mu);
        const Pool* p = pool_of(lo);
        if (!p) return Held::None;
        start = p->lo, end = p->hi;
    }
    if (hi > end) return Held::Part;   // (from one pool into the next)
    std::shared_lock lk(opened_mu);
    const auto it = opened.find(start);
    if (it == opened.end()) return Held::None;
    const Opened& o = *it->second;
    if (!opened_to(o, end)) return Held::Part;   // (the pool grew: it opens again at its next use)
    if (!o.split) return Held::All;
    bool any = false;
    for (const auto& r : o.subs) {
        if (r->lo <= lo && hi <= r->hi) return Held::All;
        any |= r->lo < hi && lo < r->hi;
    }
    return any ? Held::Part : Held::None;
}

bool inplace_covers(uint64_t lo, uint64_t hi) {
    memory_freed.fetch_add(1, std::memory_order_release);   // (the host asks before it frees)
    if (hi <= lo) return false;   // (empty: covers nothing, as vk_memory.cpp's memory_guest_imported; the host asks none)
    std::shared_lock lk(opened_mu);
    if (lo < opening_hi && opening_lo < hi) {   // (a pool being opened: its pages stay committed from before open_pool commits them)
        static std::atomic<int> told{0};
        if (told++ < 20)
            logf("d3d12: the game frees %#llx-%#llx as pool %#llx-%#llx is opened%s",
                 (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)opening_lo, (unsigned long long)opening_hi,
                 copy_pools() ? "" : " in place: zeroed, not decommitted");
        return true;
    }
    const bool covered = cover.any(lo, hi);
    if (covered) {
        // (the pages the game frees under an opened heap: the host zeroes them and keeps them committed while the heap holds
        // them. Record them per pool so pools_present can retire a heap the game has emptied; the page table, the views and
        // the heap go by the same retire/close path a pool the game dropped from its table takes)
        for (const auto& [start, o] : opened) {
            if (hi <= o->lo || lo >= o->hi) continue;
            if (!o->freed_bits) continue;
            const uint64_t a = std::max(lo, o->lo), b = std::min(hi, o->hi);
            if (b <= a) continue;
            const uint64_t p0 = (a - o->lo) >> 12, p1 = ((b - o->lo) + 0xFFF) >> 12;
            for (uint64_t p = p0; p < p1; ++p) {
                const uint64_t w = p >> 6, bit = 1ull << (p & 63);
                if (!(o->freed_bits[w].fetch_or(bit, std::memory_order_relaxed) & bit))
                    o->freed_pages.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return covered;
}

namespace {

/// (pools_present, replay_mu) The retired pools due closing: once the wait is over (keep_mode) and the GPU passed the list open
/// when they were retired, their entries go (pages_unmap) and what d3d_draw.cpp keeps of them (pool_closing: not while a live
/// copy holds one, or its VRAM mirror is not given up yet); once the GPU passed the list open then, their buffer and heap go and
/// their page views are given back. Under pressure (the system memory DXGI counts past 85 % of its budget, asked every 16th
/// present) the wait is 2 s, until what brings it under 75 % is closing
void pools_close(retired_give_back::Mode mode) {
    const uint64_t done = dev.fence->GetCompletedValue();
    const int64_t now = work_clock() / 1000000;
    uint64_t want = 0;
    if (mode == retired_give_back::Mode::GRACE) {
        static uint64_t calls = 0;
        uint64_t used = 0, budget = 0;
        if (++calls % 16 == 0 && system_memory_use(&used, &budget))
            want = retired_give_back::want(retired_give_back::settled(used, closing_bytes), budget, 85, 75);
    }
    static std::vector<std::unique_ptr<Opened>> gone;
    size_t kept = 0;
    for (Opened* o : retired) {
        if (o->closed_at && o->closed_at <= done) {
            if (o->split) {
                for (const auto& sr : o->subs) {
                    if (sr->buf) pool_closed(sr->buf.get());
                    if (sr->copy_cpu) copies().drop(sr->copy_cpu, sr->hi - sr->lo);
                    for (const int64_t v : sr->views)
                        if (v >= 0) page_view_free(v);
                }
            } else {
                pool_closed(o->buf.get());
                if (o->copy_cpu) copies().drop(o->copy_cpu, o->hi - o->lo);
                for (const int64_t v : o->views)
                    if (v >= 0) page_view_free(v);
            }
            closing_bytes -= o->hi - o->lo;
            closed_n++, closed_bytes += o->hi - o->lo;
            std::unique_lock lk(opened_mu);
            const auto it = std::find_if(opened_all.begin(), opened_all.end(),
                                         [o](const std::unique_ptr<Opened>& p) { return p.get() == o; });
            gone.push_back(std::move(*it));
            opened_all.erase(it);
            continue;
        }
        if (!o->closed_at && o->retired_at <= done &&
            retired_give_back::due(mode, (uint64_t)std::max<int64_t>(0, now - o->retired_ms), 30000, 2000, want > 0)) {
            bool can_close = true;
            if (o->split) {
                for (const auto& sr : o->subs)
                    if (sr->buf && !pool_closing(sr->buf.get())) can_close = false;
            } else {
                can_close = pool_closing(o->buf.get());
            }
            if (can_close) {
                pages_unmap(*o);
                o->closed_at = dev.signaled + 1;
                closing_bytes += o->hi - o->lo;
                want -= std::min(want, o->hi - o->lo);
            }
        }
        retired[kept++] = o;
    }
    retired.resize(kept);
    // (released out of opened_mu: each buffer, then its heap; and only then are their pages left out of the counts inplace_covers
    // reads. A heap opened in place holds its pages: the host's MEM_DECOMMIT of those the game frees is refused under it, and they
    // kept the game's bytes where it reads zeros when it takes them again. Still counted, they are zeroed instead)
    for (const std::unique_ptr<Opened>& g : gone) {
        for (auto& sr : g->subs) sr->buf.reset(), sr->heap.reset();
        g->buf.reset(), g->heap.reset();
    }
    if (!gone.empty()) {
        std::unique_lock lk(opened_mu);
        for (const std::unique_ptr<Opened>& g : gone) {
            if (g->split)
                for (const auto& sr : g->subs) cover.add(sr->lo, sr->hi, -1);
            else
                cover.add(g->lo, g->hi, -1);
        }
    }
    gone.clear();
}

/// (RX_D3D12_RECLAIM_ZERO=1) Reclaim 64 KB blocks of committed pure-zero guest RAM from large (>=16 MB) non-opened NVN pools
/// whose committed contents are >=95% pure zeros across two consecutive sweeps (cold >= ~2 s) -- e.g. the game's 288 MB and
/// 32 MB flags=0xa1 (CPU_NO_ACCESS) GPU-only pools. Completely general (no hardcoded addresses) and never touches pools opened
/// in place by D3D12 (!cover.any) or partially-populated CPU pools. On Windows, mkw_glue.c commit_on_touch transparently
/// re-commits any MEM_RESERVE page as demand-zero on first access.
void reclaim_zero_sweep(int64_t number, int mode) {
    uint8_t* const base = host->guest_base();
    if (!base) return;
    static std::unordered_set<uint64_t> seen_pools;
    static std::unordered_set<uint64_t> next_pools;
    static uint64_t total_decommitted = 0;
    next_pools.clear();
    uint64_t swept_bytes = 0, decomm_bytes = 0, decomm_blocks = 0;
    (void)mode;
    pools_refresh();
    std::vector<Pool> snap;
    {
        std::shared_lock lk(pools_mu);
        snap = pools;
    }
    static const uint64_t min_pool_bytes = (env_int("RX_D3D12_HARD_LIMIT_MB", 0) > 0 ? 8ull : 16ull) << 20;
    for (const Pool& p : snap) {
        const uint64_t psz = p.hi - p.lo;
        if (psz < min_pool_bytes || p.lo < 0x1000000000ull || p.lo >= kVirtualBase) continue;
        const uint64_t a0 = (p.lo + 0xFFFFull) & ~0xFFFFull;
        const uint64_t a1 = p.hi & ~0xFFFFull;
        if (a1 <= a0) continue;
        // Skip any pool that overlaps an open D3D12 in-place heap.
        {
            std::shared_lock lk(opened_mu);
            if ((a0 < opening_hi && opening_lo < a1) || cover.any(a0, a1)) continue;
        }
        static std::vector<uint64_t> blocks, zero_blocks;   // (one thread sweeps: the one that presents)
        blocks.clear();
        for (uint64_t a = a0; a < a1;) {
            MEMORY_BASIC_INFORMATION mi{};
            if (VirtualQuery(base + a, &mi, sizeof mi) != sizeof mi) break;
            const uint64_t r_end = std::min(a1, (uint64_t)((static_cast<uint8_t*>(mi.BaseAddress) + mi.RegionSize) - base));
            if (mi.State == MEM_COMMIT && mi.Protect == PAGE_READWRITE)
                for (uint64_t b = (a + 0xFFFFull) & ~0xFFFFull; b + kZeroBlock <= r_end; b += kZeroBlock) blocks.push_back(b);
            a = r_end > a ? r_end : a + kZeroBlock;
        }
        const uint64_t comm_bytes = blocks.size() * kZeroBlock;
        if (comm_bytes < (16ull << 20)) continue;
        size_t looked = 0;
        const bool cold = mostly_zero(base, blocks, &zero_blocks, &looked);
        swept_bytes += looked * kZeroBlock;
        if (!cold) continue;
        const uint64_t zero_bytes = zero_blocks.size() * kZeroBlock;
        // 100% zero pools >=16 MB can be reclaimed immediately; partially-zero (95..99%) pools require 2 consecutive sweeps.
        const bool all_zero_pool = (zero_bytes == comm_bytes);
        if (!all_zero_pool && !seen_pools.count(p.lo)) {
            next_pools.insert(p.lo);
            continue;
        }
        uint64_t pool_decomm = 0;
        memory_freed.fetch_add(1, std::memory_order_release);
        for (const uint64_t b : zero_blocks) {
            std::shared_lock lk(opened_mu);
            if ((b < opening_hi && opening_lo < b + 0x10000ull) || cover.any(b, b + 0x10000ull)) continue;
            if (VirtualFree(base + b, 0x10000ull, MEM_DECOMMIT)) {
                pool_decomm += 0x10000ull;
                decomm_blocks++;
            }
        }
        decomm_bytes += pool_decomm;
        if (pool_decomm > 0)
            logf("d3d12: reclaim_zero: pool %#llx-%#llx (%llu MB, %.0f%% zero) decommitted %.1f MB",
                 (unsigned long long)p.lo, (unsigned long long)p.hi, (unsigned long long)(psz >> 20),
                 100.0 * zero_bytes / comm_bytes, pool_decomm / 1048576.0);
    }
    seen_pools.swap(next_pools);
    total_decommitted += decomm_bytes;
    if (decomm_bytes > 0 || number == 300 || number == 600)
        logf("d3d12: reclaim_zero (present %lld): decommitted %.1f MB (%llu blocks; total %.1f MB), %zu cold pools, swept %.1f MB",
             (long long)number, decomm_bytes / 1048576.0, (unsigned long long)decomm_blocks,
             total_decommitted / 1048576.0, seen_pools.size(), swept_bytes / 1048576.0);
}

/// (pools_present, replay_mu) The pools there was no room to copy whole, copied on where there is room again, a piece a present:
/// what shaders read through pointers is not asked for, and reads 0 where a pool is not open
void pools_fill() {
    if (!copy_pools() || dev.lost || memory_level()) return;
    Opened* o = nullptr;
    {
        std::shared_lock lk(opened_mu);
        for (const auto& [lo, p] : opened)
            if (p->parts && p->fill_at < p->hi) {
                o = p;
                break;
            }
    }
    if (!o) return;
    constexpr uint64_t kPiece = 4ull << 20;
    uint64_t from = o->fill_at, to = 0;
    for (const auto& r : o->subs)   // (by address)
        if (r->lo <= from && r->hi > from) from = r->hi;
    to = std::min(from + kPiece, o->hi);
    for (const auto& r : o->subs)
        if (r->lo > from) to = std::min(to, r->lo);
    if (from < o->hi && !pool_grow(*o, from, to - from, false)) return;   // (no room yet)
    o->fill_at = to;
    if (to < o->hi) return;
    static int told = 0;
    if (told++ < 16)
        logf("d3d12: pool %#llx (%.1f MB): there was room for the rest of it, all of it is copied now, in %zu parts",
             (unsigned long long)o->lo, (double)(o->hi - o->lo) / 1048576.0, o->subs.size());
}

/// The copied-pools summary: counts now, the peak copied bytes, and one line for each pool's size and lazy reason
void copied_pools_summary(bool at_exit) {
    struct Row {
        uint64_t lo = 0, size = 0;
        bool split = false;
        LazyReason lazy = LazyReason::none;
        int level = 0;
    };
    std::vector<Row> rows;
    size_t copied_pools = 0, in_parts = 0;
    uint64_t copied_bytes = 0, zero_skipped_bytes = 0, not_yet_bytes = 0;
    const bool copies = copy_pools();
    {
        std::shared_lock lk(opened_mu);
        if (copies)
            for (const auto& [lo, o] : opened) {
                ++copied_pools;
                zero_skipped_bytes += o->zero_skipped_bytes;
                const uint64_t copied = pool_copy_bytes(*o);
                copied_bytes += copied;
                if (o->split && o->parts) {
                    ++in_parts;
                    if (o->copy_target_bytes > copied) not_yet_bytes += o->copy_target_bytes - copied;
                }
                Row row;
                row.lo = lo;
                row.size = o->pool_hi > o->pool_lo ? o->pool_hi - o->pool_lo : o->hi - o->lo;
                row.split = o->split;
                row.lazy = o->lazy_reason;
                row.level = o->lazy_level;
                rows.push_back(row);
            }
    }
    copied_note_peak(copied_bytes);
    const double peak_mb = (double)peak_copied_bytes.load(std::memory_order_relaxed) / 1048576.0;
    logf("d3d12: copied pools%s: %zu pools, %.1f MB copied, peak %.1f MB copied, %.1f MB zero blocks skipped, %zu in parts, "
         "%.1f MB not yet copied",
         at_exit ? " (final)" : "", copied_pools, (double)copied_bytes / 1048576.0, peak_mb,
         (double)zero_skipped_bytes / 1048576.0, in_parts, (double)not_yet_bytes / 1048576.0);
    for (const Row& row : rows) {
        const double size_mb = (double)row.size / 1048576.0;
        if (row.lazy == LazyReason::memory_level)
            logf("d3d12: copied pool %#llx (%.1f MB): lazy reason memory level %d", (unsigned long long)row.lo, size_mb, row.level);
        else if (row.lazy != LazyReason::none)
            logf("d3d12: copied pool %#llx (%.1f MB): lazy reason %s", (unsigned long long)row.lo, size_mb,
                 lazy_reason_name(row.lazy));
        else
            logf("d3d12: copied pool %#llx (%.1f MB): %s", (unsigned long long)row.lo, size_mb,
                 row.split ? "not lazy, split copy" : "not lazy, whole copy");
    }
}

}  // namespace

bool pools_read_short() { return read_short_at && work_clock() - read_short_at < 5'000'000'000; }

void pools_present(int64_t number) {
    pools_fill();
    const retired_give_back::Mode mode = keep_mode();
    if (mode != retired_give_back::Mode::KEEP && (dev13 || copy_pools()) && !dev.lost) {
        // (the pools the game freed since retired: those of opened whose start is not in the game's table now, the two walked
        // together by start, when the host's maps changed)
        static uint32_t walked = 0;
        static bool once = false;
        if (const uint32_t g = host->maps_generation(); !once || !g || g != walked) {
            once = true, walked = g;
            pools_refresh();
            static std::vector<uint64_t> starts;
            starts.clear();
            {
                std::shared_lock lk(pools_mu);
                for (const Pool& p : pools) starts.push_back(p.lo);
            }
            std::unique_lock lk(opened_mu);
            bool any = false;
            auto s = starts.cbegin();
            for (auto it = opened.begin(); it != opened.end();) {
                while (s != starts.cend() && *s < it->first) ++s;
                if (s != starts.cend() && *s == it->first) {
                    ++it;
                    continue;
                }
                retire(it->second, true);
                it = opened.erase(it);
                any = true;
            }
            if (any) opened_gen.fetch_add(1, std::memory_order_release);
        }
        // (an opened heap the game has emptied: the pages it freed under the heap are zeroed in place and stay committed
        // while the heap holds them; retired here by the same path as a pool the game dropped from its table, they go back
        // to the system once the GPU has passed)
        if (!opened.empty()) {
            std::unique_lock lk(opened_mu);
            for (auto it = opened.begin(); it != opened.end();) {
                Opened* const o = it->second;
                if (o->freed_total && o->freed_pages.load(std::memory_order_relaxed) * 100 >= o->freed_total * 95) {
                    retire(o, true);
                    it = opened.erase(it);
                    opened_gen.fetch_add(1, std::memory_order_release);
                } else {
                    ++it;
                }
            }
        }
        if (!retired.empty()) pools_close(mode);
    }
    static const int reclaim_mode = env_int("RX_D3D12_RECLAIM_ZERO", 0);
    static uint32_t reclaim_maps_gen = 0;
    if (reclaim_mode > 0 && number > 0) {
        const uint32_t mg = host->maps_generation();
        if (mg != reclaim_maps_gen || number % 120 == 0 || (number <= 480 && number % 60 == 0)) {
            reclaim_maps_gen = mg;
            reclaim_zero_sweep(number, reclaim_mode);
        }
    }
    if (number % 600 == 0) {
        size_t n = 0;
        uint64_t bytes = 0, retired_bytes = 0;
        {
            std::shared_lock lk(opened_mu);
            for (const auto& entry : opened) n++, bytes += entry.second->hi - entry.second->lo;
        }
        for (const Opened* o : retired) retired_bytes += o->hi - o->lo;
        logf("d3d12: pools opened in place: %zu in use (%.1f MB), %zu retired (%.1f MB, %.1f MB of them closing as the GPU passes "
             "them); %lld closed (%.1f MB), %lld taken back; page views: %lld made, %lld given back and free%s",
             n, (double)bytes / 1048576.0, retired.size(), (double)retired_bytes / 1048576.0, (double)closing_bytes / 1048576.0,
             (long long)closed_n, (double)closed_bytes / 1048576.0, (long long)taken_back, (long long)page_views_used(),
             (long long)page_views_free(), mode == retired_give_back::Mode::KEEP ? " (RX_D3D12_KEEP_RETIRED=1: kept)" : "");
        copied_pools_summary(false);
    }
}

/// (mkwvk_close_asked, api_finish) The copied-pools summary at shutdown or exit, once
void copy_pools_summary_final() {
    static std::atomic<bool> said{false};
    if (said.exchange(true, std::memory_order_relaxed)) return;
    copied_pools_summary(true);
}

void ub_update(uint64_t value, uint64_t dst, uint64_t n, const void* data) {
    if (!n || !data) return;
    const uint8_t* b = static_cast<const uint8_t*>(data);
    prune();
    overlays.push_back({value, dst, std::vector<uint8_t>(b, b + n)});
    ub_lo = std::min(ub_lo, dst), ub_hi = std::max(ub_hi, dst + n);
}

bool ub_late(uint64_t lo, uint64_t hi) {
    if (overlays.empty() || lo >= ub_hi || hi <= ub_lo) return false;
    prune();
    return std::any_of(overlays.begin(), overlays.end(), [&](const Overlay& o) { return o.dst < hi && lo < o.dst + o.data.size(); });
}

namespace {
const MkwVkHost* copy_orig_host = nullptr;   // (copy_pools_decide: the host behind this file's own reads and writes)
}  // namespace

void memory_touch(uint64_t lo, uint64_t hi) {
    // (in the pools' copies the GPU's words are in guest memory by now: copy_pools_retired)
    const MkwVkHost* const h = copy_orig_host ? copy_orig_host : host;
    if (!h->mark_written || !h->gpu_ptr) return;
    for (uint64_t p = lo, avail = 0; p < hi; p += avail) {
        const uint8_t* const at = h->gpu_ptr(p, &avail);
        if (!at || !avail) return;
        avail = std::min(avail, hi - p);
        h->mark_written(at, avail);
    }
}

/// (replay_mu, through homes_collected) What the CPU wrote since collection `before`: into the pools' copies, and the split pools
/// opened further where the game came to use more of them
void copy_pools_collected(uint32_t before) {
    static std::vector<Opened*> at;
    static std::vector<std::pair<uint64_t, uint64_t>> runs;
    at.clear();
    {
        std::shared_lock lk(opened_mu);
        for (const auto& [lo, o] : opened)
            if (o->split || o->copy_cpu) at.push_back(o);
    }
    const auto t0 = std::chrono::steady_clock::now();
    static CopyPools::Pass pass;   // (the pools are in order of address, so one answer serves many runs)
    pass.begin(memory_freed.load(std::memory_order_acquire));
    for (Opened* const o : at) {
        runs.clear();
        memory_written_runs(o->lo, o->hi - o->lo, before, &runs);
        copied_runs += (int64_t)runs.size();
        // (what there was no room for before is asked for again: what shaders read through pointers stayed 0 until the CPU wrote it once more)
        const bool again = o->missed_lo < o->missed_hi;
        if (again) runs.push_back({o->missed_lo, o->missed_hi});
        o->missed_lo = o->missed_hi = 0;
        for (size_t i = 0; i < runs.size(); i++) {
            const auto [a, b] = runs[i];
            if (copy_pools() && !(again && i + 1 == runs.size())) copies().collected(a, b, &pass);
            if (!o->split || (o->parts && o->fill_at < o->hi)) continue;   // (in parts: opened as it is used, or by pools_fill)
            // (only a run's end can lie outside every part: what it covers is asked for piece by piece)
            for (uint64_t p = a; p < b;) {
                const SubRun* r = nullptr;
                for (const auto& x : o->subs)
                    if (p >= x->lo && p < x->hi) r = x.get();
                if (r) {
                    p = r->hi;
                    continue;
                }
                const size_t had = o->subs.size();
                const uint64_t had_to = had ? o->subs.back()->hi : 0;
                if (!pool_grow(*o, p, b - p, false)) {
                    o->missed_lo = o->missed_lo < o->missed_hi ? std::min(o->missed_lo, p) : p;
                    o->missed_hi = std::max(o->missed_hi, b);
                    break;
                }
                if (o->subs.size() == had && (had ? o->subs.back()->hi : 0) == had_to) p = (p | (kOpenAlign - 1)) + 1;
            }
        }
    }
    copied_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
}

void copy_pools_mark(uint64_t lo, uint64_t hi) {
    if (copy_pools()) copies().mark(lo, hi, dev.signaled + 1);
}

bool copy_pools_mark_spare(uint64_t lo, uint64_t hi) { return !copy_pools() || copies().mark_spare(lo, hi, dev.signaled + 1); }

void copy_pools_retired(uint64_t value) {
    if (copy_pools()) copies().retired(value);
}

namespace {
std::atomic<int> copy_steps{0};   // (presents since the retirer last looked at the large ranges)
}  // namespace

void copy_pools_present() {
    if (copy_pools()) copy_steps.store(1, std::memory_order_relaxed);
}

void copy_pools_idle() {
    static const uint64_t most = (uint64_t)std::max(0, env_int("RX_D3D12_COPY_STEP_MB", 4)) << 20;
    if (copy_pools() && copy_steps.load(std::memory_order_relaxed) && copy_steps.exchange(0, std::memory_order_relaxed)) copies().step(most);
}

bool copy_pools_on() { return copy_pools(); }

namespace {
int copy_host_read(uint64_t gpu, void* dst, uint64_t n) {
    const int got = copy_orig_host->gpu_read(gpu, dst, n);
    if (got && n && gpu < kVirtualBase && copies().shared(gpu, gpu + n)) copies().overlay(gpu, static_cast<uint8_t*>(dst), n);
    return got;
}

int copy_host_write(uint64_t gpu, const void* src, uint64_t n) {
    if (gpu < kVirtualBase) copies().write(gpu, static_cast<const uint8_t*>(src), n);
    return copy_orig_host->gpu_write(gpu, src, n);
}

/// As far as guest memory holds what the GPU sees: none where a shader's words may not have gone back (read with gpu_read then)
uint8_t* copy_host_ptr(uint64_t gpu, uint64_t* avail) {
    uint64_t n = 0;
    uint8_t* const p = copy_orig_host->gpu_ptr(gpu, &n);
    if (p && gpu < kVirtualBase) n = copies().clear_to(gpu, gpu + n) - gpu;
    if (avail) *avail = n;
    return n ? p : nullptr;
}
}  // namespace

const MkwVkHost* copy_pools_decide(const MkwVkHost* h) {
    const char* const v = getenv("RX_D3D12_COPY_POOLS");
    bool on = v && *v ? env_on("RX_D3D12_COPY_POOLS") : false;
    dev13_tried = true;
    const HRESULT no13 = dev.dev->QueryInterface(IID_PPV_ARGS(dev13.put()));
    HRESULT hr = no13;
    if (!(v && *v) && !env_on("RX_D3D12_NO_INPLACE")) {
        if (SUCCEEDED(no13)) {   // (a block as the guest window's are: reserved, then committed)
            uint8_t* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 1u << 20, MEM_RESERVE, PAGE_READWRITE));
            if (p && VirtualAlloc(p, kOpenAlign, MEM_COMMIT, PAGE_READWRITE)) {
                Ref<ID3D12Heap> heap;
                Ref<ID3D12Resource> buf;
                hr = place_buffer(p, kOpenAlign, heap.put(), buf.put());
                buf.reset(), heap.reset();
            }
            if (p) VirtualFree(p, 0, MEM_RELEASE);
        }
        on = FAILED(hr);
    }
    if (!on) return h;
    logf("d3d12: the GPU cannot use the game's memory in place (%#lx): it gets copies of the pools, kept in step both ways",
         (unsigned long)hr);
    copies_on = true;
    copy_orig_host = h;
    static MkwVkHost wrapped;
    wrapped = *h;
    wrapped.gpu_read = copy_host_read;
    wrapped.gpu_write = copy_host_write;
    wrapped.gpu_ptr = copy_host_ptr;
    return &wrapped;
}

// For the game host (host/nvn_native.c nvn_gpu_read, nvn_gpu_write), by name: what the GPU wrote laid over the n bytes at dst the
// host read from guest memory at gpu, and what the host writes there written into the copy too
extern "C" __declspec(dllexport) void longshot_d3d12_gpu_words(uint64_t gpu, void* dst, uint64_t n) {
    if (!copy_pools() || !n || gpu >= kVirtualBase || !copies().shared(gpu, gpu + n)) return;
    copies().overlay(gpu, static_cast<uint8_t*>(dst), n);
}

extern "C" __declspec(dllexport) void longshot_d3d12_host_words(uint64_t gpu, const void* src, uint64_t n) {
    if (copy_pools() && gpu < kVirtualBase) copies().write(gpu, static_cast<const uint8_t*>(src), n);
}

}  // namespace d3d

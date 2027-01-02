"""A pool the console has no room to copy whole is copied in parts, as far as the draws use it (issue 48): cuts open_pool, pool_grow,
inplace_buffer and pools_fill out of gpu/d3d12/d3d_memory.cpp and runs them on plain memory with a stand-in for Direct3D, whose
buffers fail once they are past the room there is:
- a pool of 32 MB with room for 8: a draw's buffers are bound in a copy, not refused (each draw copied each of them then);
- what is bound holds all that was asked for, what the CPU wrote included, also over the edge between two parts;
- a pool with holes keeps the runs that did open, and a part there is no room for is not asked for at each use;
- a view there is no room for whole is refused rather than bound short, one that is there already is still bound;
- the rest is copied a piece a present once there is room, and is all there then; a pool there is room for is one buffer as before;
- a pool with holes that finds no room later on is one in parts from there: its blocks wait together, not each for itself;
- a pool that has parts keeps them apart: no part is copied again for a neighbour's sake;
- what the CPU wrote where nothing was open, with no room to open it, is opened once there is room, though nothing writes it again
  (shaders that read it through a pointer saw 0 from then on);
- a read through a pointer of unknown size reaches all of its pool, one in parts too (the fog's light probes, up to ~130 MB past
  it, read 0 where their part was another: a white haze), with room for it, and copies nothing again after that;
- a view in a part that was found before takes no lock, and a part that another took the place of is not answered with again.
No GPU, driver or game file:

python -I -B tests/test_d3d12_pool_parts.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
SRC = (ROOT / "gpu/d3d12/d3d_memory.cpp").read_text(encoding="utf-8")

NEED = next(x for x in (ROOT / "gpu/d3d12/d3d_internal.h").read_text(encoding="utf-8").splitlines() if "kBareNeed = " in x)

PROGRAM = r"""
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <immintrin.h>
#define uint64_t unsigned long long   // (as on Windows: the source mixes it with ...ull)
#include "d3d_copy_pools.h"
#include "d3d_pressure.h"
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
using HRESULT = int32_t;
using SIZE_T = size_t;
using DWORD = uint32_t;
using UINT = unsigned;
constexpr HRESULT S_OK = 0, E_OUTOFMEMORY = (HRESULT)0x8007000e;
#define FAILED(hr) ((hr) < 0)
#define SUCCEEDED(hr) ((hr) >= 0)
#define IID_PPV_ARGS(x) x
enum { MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_FREE = 0x10000, PAGE_NOACCESS = 0x01, PAGE_READWRITE = 0x04, PAGE_GUARD = 0x100 };
enum { D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_STATE_COMMON };
enum { D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER = 1, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS = 2 };
struct D3D12_RANGE { size_t a, b; };
struct D3D12_RESOURCE_DESC {
    int Dimension; uint64_t Width; UINT Height, DepthOrArraySize, MipLevels; struct { UINT Count; } SampleDesc; int Layout, Flags;
};
uint64_t in_use = 0, room = 0;
int64_t copied = 0;
struct ID3D12Heap {};
struct ID3D12Resource {
    std::vector<uint8_t> v;
    explicit ID3D12Resource(uint64_t n) : v(n) { in_use += n; }
    ~ID3D12Resource() { in_use -= v.size(); }
    HRESULT Map(int, const D3D12_RANGE*, void**) { return S_OK; }
};
template <class T> struct Ref {
    T* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    ~Ref() { reset(); }
    void reset() { delete p; p = nullptr; }
    T* get() const { return p; }
    T** put() { return &p; }
    explicit operator bool() const { return p; }
    T* operator->() const { return p; }
};
struct ID3D12Device13 { HRESULT OpenExistingHeapFromAddress1(void*, size_t, ID3D12Heap**) { return -1; } };
struct Device {
    HRESULT QueryInterface(ID3D12Device13**) { return -1; }
    HRESULT CreatePlacedResource(ID3D12Heap*, int, const D3D12_RESOURCE_DESC*, int, void*, ID3D12Resource**) { return -1; }
};
struct { Device* dev = new Device; uint64_t signaled = 0; bool lost = false; } dev;
uint64_t limit_mb = 0;
int64_t read_short_at = 0;
uint64_t memory_limit_mb() { return limit_mb; }
uint64_t process_memory_mb() { return in_use >> 20; }
uint64_t committed_bytes_in(uint64_t, uint64_t) { return 0; }
@NEED@
constexpr uint64_t BASE = 1 << 20, WINDOW = 200ull << 20, kVirtualBase = 1ull << 40;
std::vector<uint8_t> window(WINDOW + 4096);
uint8_t* const guest = (uint8_t*)(((uintptr_t)window.data() + 4095) & ~(uintptr_t)4095);
std::vector<char> committed(WINDOW / 4096, 1);
struct Host {
    uint8_t* guest_base() { return guest; }
    uint64_t guest_size() { return WINDOW; }
    uint32_t maps_generation() { return 1; }
} the_host, *host = &the_host;
struct MEMORY_BASIC_INFORMATION { void* BaseAddress; size_t RegionSize; DWORD State; DWORD Protect; };
int asked_system = 0;
size_t VirtualQuery(const void* p, MEMORY_BASIC_INFORMATION* mi, size_t n) {
    asked_system++;
    const uint64_t from = ((const uint8_t*)p - guest) / 4096;
    uint64_t to = from;
    while (to < committed.size() && committed[to] == committed[from]) to++;
    mi->BaseAddress = guest + from * 4096, mi->RegionSize = (to - from) * 4096,
    mi->State = committed[from] ? MEM_COMMIT : MEM_RESERVE, mi->Protect = committed[from] ? PAGE_READWRITE : 0;
    return n;
}
uint64_t guest_held(const uint8_t* p, uint64_t n, bool* held) {
    MEMORY_BASIC_INFORMATION mi;
    VirtualQuery(p, &mi, sizeof mi);
    *held = mi.State == MEM_COMMIT;
    return std::min(n, (uint64_t)((uint8_t*)mi.BaseAddress + mi.RegionSize - p));
}
CopyPools& copies() { static CopyPools c(64 << 20, guest_held); return c; }
bool copy_pools() { return true; }
int tried = 0;
HRESULT copy_buffer(uint64_t n, ID3D12Resource** buf, uint8_t** cpu) {
    tried++;
    if (in_use + n > room) return E_OUTOFMEMORY;
    *buf = new ID3D12Resource(n), *cpu = (*buf)->v.data(), copied += (int64_t)n;
    return S_OK;
}
HRESULT place_buffer(uint8_t*, uint64_t, ID3D12Heap**, ID3D12Resource**) { return -1; }
bool commit_reserved(uint8_t*, uint64_t, uint64_t* = nullptr) { return false; }
uint64_t not_committed(uint8_t*, uint64_t, uint8_t**, DWORD*) { return 0; }
template <class... T> void name_object(T&&...) {}
void logf(const char*, ...) {}
bool env_on(const char*) { return false; }
int env_int(const char*, int d) { return d; }
bool diag_maps_pools() { return false; }
bool locked = false;   // (RX_D3D12_LOCKED_LOOKUPS: every view looked up anew. The whole of it holds both ways)
bool lookups_locked() { return locked; }
int64_t clock_ns = 1'000'000'000;
int64_t work_clock() { return clock_ns; }
enum { kWorkPoolOpen };
void work_add(int, int64_t, int64_t) {}
uint32_t generation = 1;
uint32_t memory_generation() { return generation; }
int level = 0;
int memory_level() { return level; }
struct Pool { uint64_t lo, hi; };
std::vector<Pool> pools;
std::shared_mutex pools_mu;
void pools_refresh() {}
int looked_up = 0;
const Pool* pool_of(uint64_t at) {
    looked_up++;
    for (const Pool& p : pools) if (at >= p.lo && at < p.hi) return &p;
    return nullptr;
}
struct { void add(uint64_t, uint64_t, int) {} } cover;
@STATE@
bool opened_to(const Opened& o, uint64_t hi) { return hi <= o.hi; }
void pages_map(Opened&, uint64_t, uint64_t) {}
void pages_map_span(ID3D12Resource*, uint64_t, uint64_t, std::vector<int64_t>&, uint64_t, uint64_t) {}
void retire(Opened* o, bool) { retired.push_back(o); }
void opened_set(uint64_t lo, Opened* o) { opened[lo] = o, opened_gen++; }
std::vector<std::pair<uint64_t, uint64_t>> written_runs;
void memory_written_runs(uint64_t lo, uint64_t n, uint32_t, std::vector<std::pair<uint64_t, uint64_t>>* out) {
    for (const auto& [a, b] : written_runs) if (a >= lo && a < lo + n) out->push_back({a, std::min(b, lo + n)});
}
int64_t copied_runs = 0, copied_ns = 0;
@CODE@
/// The GPU passed everything: what other parts took the place of closes
void close() {
    copies().retired(++dev.signaled + 1);
    for (Opened* o : retired) {
        for (auto& r : o->subs) copies().drop(r->copy_cpu, r->hi - r->lo);
        opened_all.erase(std::find_if(opened_all.begin(), opened_all.end(), [&](auto& p) { return p.get() == o; }));
    }
    retired.clear();
}
/// Whether [gpu, gpu + n) is bound, and holds what guest memory does
bool bound(uint64_t gpu, uint64_t n, uint64_t need = 0, bool written = false) {
    uint64_t at = 0, avail = 0;
    ID3D12Resource* const r = inplace_buffer(gpu, &at, &avail, need ? need : n, written);
    if (!r) return false;
    CHECK(avail >= n && at + avail <= r->v.size());
    CHECK(!memcmp(r->v.data() + at, guest + gpu, n));
    return true;
}
int main(int argc, char**) {
    locked = argc > 1;
    constexpr uint64_t M = 1 << 20;
    for (uint64_t i = 0; i < WINDOW; i += 4) { const uint32_t x = (uint32_t)(i * 2654435761u); memcpy(guest + i, &x, 4); }
    room = 8 * M;
    pools = {{BASE, BASE + 32 * M}, {40 * M, 44 * M}, {48 * M, 80 * M}};
    // room for a quarter of the pool: what the draws use is bound all the same
    CHECK(bound(BASE + 5 * M + 100, 5000) && bound(BASE + 20 * M, 300 << 10));
    CHECK(opened[BASE]->parts && in_use < 4 * M);
    const int64_t before = copied;
    looked_up = 0;
    for (int i = 0; i < 1000; i++) CHECK(bound(BASE + 5 * M + 100, 5000) && bound(BASE + 20 * M + 4096, 200 << 10));
    CHECK(copied == before);
    CHECK(locked ? looked_up == 2000 : looked_up <= 2);
    // one that asks for more than its part holds is not answered from what is kept, and takes no other's place in it
    CHECK(opened[BASE]->subs.size() == 2);
    looked_up = 0;
    for (int i = 0; i < 20; i++) {
        uint64_t off = 0, n = 0;
        inplace_buffer(BASE + 20 * M, &off, &n, kBareNeed | (12 * M), false);
        CHECK(bound(BASE + 5 * M + 100, 5000) && bound(BASE + 20 * M + 4096, 200 << 10));
    }
    CHECK(locked || looked_up <= 22);
    // over the edge of a part: one buffer holds it, and the part it replaces is let go
    const uint64_t edge = opened[BASE]->subs[0]->hi;
    CHECK(bound(edge - 4096, 100 << 10) && retired.size() == 1);
    close();
    // a part right behind another: neither is copied again
    const uint64_t behind = opened[BASE]->subs[0]->hi;
    const int64_t had = copied;
    CHECK(bound(behind, 4096) && retired.empty() && copied - had <= (int64_t)(M + 65536));
    // a bare pointer's size is not known: as much as a snapshot holds
    room = 16 * M;
    CHECK(bound(BASE + 14 * M + 65536 - 64, M, 1) && bound(opened[BASE]->subs[1]->hi - 64, M, 1));
    close();
    // no room: refused, and asked for again only after a while, whichever part of the pool it is
    room = in_use;
    tried = 0;
    CHECK(!bound(BASE + 26 * M, 100));
    for (uint64_t i = 0; i < 40; i++) {
        generation++;
        CHECK(!bound(BASE + 26 * M + i * 65536, 100));
    }
    CHECK(tried == 1 && bound(BASE + 5 * M + 100, 5000));
    // (it starts in a part, whose end is not all of it: a snapshot holds more)
    const uint64_t last = opened[BASE]->subs.back()->hi;
    CHECK(!bound(last - 256, 8192) && bound(last - 256, 256));
    clock_ns += NoRoom::kWaitNs;
    CHECK(!bound(BASE + 26 * M, 100) && tried == 2);
    // what is written goes into its part and back
    uint64_t at = 0, avail = 0;
    ID3D12Resource* const w = inplace_buffer(BASE + 5 * M, &at, &avail, 64, true);
    CHECK(w);
    copies().mark(BASE + 5 * M, BASE + 5 * M + 64, dev.signaled + 1);
    w->v[at + 8] ^= 0x5a;
    const uint8_t gpu_wrote = w->v[at + 8];
    copies().retired(++dev.signaled);
    CHECK(guest[BASE + 5 * M + 8] == gpu_wrote);
    // room again: the rest a piece a present, not while memory is short
    room = 64 * M, clock_ns += NoRoom::kWaitNs;
    level = 1, pools_fill();
    CHECK(opened[BASE]->fill_at == BASE);
    level = 0;
    int presents = 0;
    uint64_t was = in_use;
    for (; opened[BASE]->fill_at < opened[BASE]->hi && presents < 100; presents++) {
        pools_fill();
        CHECK(in_use - was <= 6 * M);
        was = in_use;
    }
    CHECK(presents < 40 && retired.empty() && in_use == 32 * M);
    uint64_t next = BASE;
    for (const auto& r : opened[BASE]->subs) {
        CHECK(r->lo == next && !memcmp(r->copy_cpu, guest + r->lo, r->hi - r->lo));
        next = r->hi;
    }
    CHECK(next == BASE + 32 * M);
    // a pool there is room for: one buffer
    CHECK(bound(41 * M, 5000) && !opened[40 * M]->split && opened[40 * M]->buf.get()->v.size() == 4 * M);
    // a pool with holes: the runs that opened stay, and the rest is opened as it is used
    std::fill(committed.begin() + 52 * 256, committed.begin() + 56 * 256, 0);
    std::fill(committed.begin() + 72 * 256, committed.begin() + 80 * 256, 0);
    memset(guest + 52 * M, 0, 4 * M);
    room = in_use + 10 * M, tried = 0;
    CHECK(bound(49 * M, 5000) && tried == 2);   // (4 MB, then 16 for which there is no room)
    CHECK(opened[48 * M]->parts && opened[48 * M]->subs.size() == 1);
    CHECK(bound(60 * M, 5000) && opened[48 * M]->subs.size() == 2 && bound(49 * M, 5000));
    // nothing there to open: the system is asked once a collection
    asked_system = 0;
    for (int i = 0; i < 100; i++) CHECK(!bound(74 * M, 100));
    CHECK(asked_system <= 2);
    // more of a block than what was asked about before is looked at
    CHECK(!bound(55 * M + 983040, 100) && bound(55 * M + 983040, 131072));
    // a pool with holes, all of it open, and then no room for more: hundreds of blocks of it wait together, the system not asked for
    // each; there is room again: what is used is opened, and the rest is not copied on
    pools.push_back({81 * M, 95 * M});
    std::fill(committed.begin() + 83 * 256, committed.begin() + 95 * 256, 0);
    room = in_use + 3 * M;
    CHECK(bound(81 * M, 5000) && opened[81 * M]->split && !opened[81 * M]->parts);
    std::fill(committed.begin() + 85 * 256, committed.begin() + 95 * 256, 1);
    generation++, room = in_use, tried = asked_system = 0;
    for (uint64_t i = 0; i < 150; i++) CHECK(!bound(85 * M + i * 65536, 100));
    CHECK(tried == 1 && asked_system <= 4 && bound(81 * M, 5000));
    clock_ns += NoRoom::kWaitNs, room = in_use + 40 * M;
    CHECK(bound(90 * M, 5000) && opened[81 * M]->parts);
    was = in_use;
    for (int i = 0; i < 10; i++) {
        for (auto& [lo, o] : opened) if (lo != 81 * M) o->fill_at = o->hi;
        pools_fill();
    }
    CHECK(in_use == was);
    // a large all-committed pool with 12 MB of zeros: skipped at open, not backfilled by pools_fill, not grown by reads, opened on write
    const uint64_t zbase = 96 * M, zsz = 24 * M;
    pools.push_back({zbase, zbase + zsz});
    memset(guest + zbase + 6 * M, 0, 12 * M);
    uint64_t before_z = in_use;
    room = in_use + 40 * M, clock_ns += NoRoom::kWaitNs, generation++;
    CHECK(bound(zbase + 1024, 4096));
    Opened* zo = opened[zbase];
    CHECK(zo && zo->split && zo->zero_skipped && zo->parts && zo->fill_at == zo->hi);
    CHECK(in_use - before_z <= 13 * M);
    uint64_t z_use = in_use;
    for (int i = 0; i < 10; i++) pools_fill();
    CHECK(in_use == z_use);
    // reading inside the zero hole does not open it
    CHECK(!bound(zbase + 10 * M, 4096));
    CHECK(in_use == z_use);
    // reading across the tail of a non-zero run into the zero hole does not grow into zeros
    CHECK(bound(zbase + 6 * M - 4096, 4096, 65536, false));
    CHECK(in_use == z_use);
    // writing non-zero bytes into a zero block opens only that neighborhood without re-copying the existing runs
    guest[zbase + 10 * M + 16] = 0x42;
    generation++;
    const int64_t z_copied = copied;
    CHECK(bound(zbase + 10 * M, 4096));
    CHECK(copied - z_copied <= (int64_t)(2 * M) && in_use - z_use <= 2 * M && retired.empty());
    // a large pool with > 64 non-zero 64 KB islands separated by > 256 KB zero gaps coalesces to <= 64 runs and saves memory
    const uint64_t ibase = 120 * M, isz = 32 * M;
    pools.push_back({ibase, ibase + isz});
    memset(guest + ibase, 0, isz);
    for (uint64_t i = 0; i < 70; i++) guest[ibase + i * (6 * 65536)] = (uint8_t)(i + 1);
    uint64_t before_i = in_use;
    room = in_use + 40 * M, generation++;
    CHECK(bound(ibase, 64));
    Opened* io = opened[ibase];
    CHECK(io && io->split && io->zero_skipped && io->parts && io->fill_at == io->hi);
    CHECK(io->subs.size() == 64 && in_use - before_i < 12 * M);
    // the CPU writes into one of its zero holes with no room left, and not again: opened at a later collection, once there is room
    for (auto& [lo, o] : opened) if (lo != ibase) o->fill_at = o->hi;
    const uint64_t wrote = ibase + 29 * M;
    const auto open_at = [&](uint64_t g) {
        for (const auto& r : io->subs) if (g >= r->lo && g < r->hi) return r->copy_cpu[g - r->lo] == guest[g];
        return false;
    };
    guest[wrote + 5] = 0x77, room = in_use, tried = 0, generation++, clock_ns += NoRoom::kWaitNs;
    written_runs = {{wrote, wrote + 4096}};
    copy_pools_collected(0);
    CHECK(!open_at(wrote + 5) && tried == 1);
    written_runs.clear(), generation++;
    copy_pools_collected(0);
    CHECK(!open_at(wrote + 5) && tried == 1);   // (not at each collection either)
    room = in_use + 8 * M, clock_ns += NoRoom::kWaitNs, generation++;
    copy_pools_collected(0);
    CHECK(open_at(wrote + 5) && io->missed_lo >= io->missed_hi);
    was = in_use;
    generation++, copy_pools_collected(0);
    CHECK(in_use == was);
    // the game's fog: light probes far past the pointer its shader has, in other parts of a pool with blocks of zeros between them
    const uint64_t fbase = 156 * M, fsz = 32 * M;
    pools.push_back({fbase, fbase + fsz});
    memset(guest + fbase + 2 * M, 0, 10 * M), memset(guest + fbase + 14 * M, 0, 10 * M);
    memset(guest + fbase + 26 * M, 0, 6 * M);
    const auto reads = [&](uint64_t probe) {   // (what the shader finds there: 0 past its view)
        uint64_t off = 0, n = 0;
        ID3D12Resource* const r = inplace_buffer(fbase + 4096, &off, &n, kBareNeed | (fsz - 4096), false);
        CHECK(r && off + n <= r->v.size());
        uint32_t x = 0;
        if (probe - (fbase + 4096) < n) memcpy(&x, r->v.data() + off + (probe - fbase - 4096), 4);
        return x;
    };
    const auto there = [&](uint64_t probe) { uint32_t x; memcpy(&x, guest + probe, 4); return x; };
    const uint64_t near_probe = fbase + 12 * M + 64, far_probe = fbase + 25 * M + 64;
    generation++, clock_ns += NoRoom::kWaitNs, room = in_use + 200 * M;
    // near the limit it waits, and the limit is not asked about at each draw
    limit_mb = (in_use >> 20) + 40;
    CHECK(reads(fbase + 8192) == there(fbase + 8192));
    CHECK(opened[fbase]->split && opened[fbase]->subs.size() == 3 && !reads(far_probe));
    CHECK(read_short_at);   // (the look at a white picture is told)
    read_short_at = 0;
    limit_mb = 0;
    CHECK(!reads(far_probe));
    clock_ns += 3'000'000'000;
    CHECK(reads(near_probe) == there(near_probe) && reads(far_probe) == there(far_probe) && there(far_probe));
    CHECK(opened[fbase]->subs.size() == 1 && retired.size() == 1 && !read_short_at);
    close();
    // once: no draw after it copies anything, and what comes to be past the parts there were is in the room past them
    const int64_t f_copied = copied;
    for (int i = 0; i < 100; i++) {
        clock_ns += 100'000'000, generation++;
        CHECK(reads(far_probe) == there(far_probe));
    }
    CHECK(copied == f_copied && opened[fbase]->subs[0]->hi > fbase + 28 * M);
    // another pool's reads, whose size is known, stay in their own parts
    CHECK(bound(zbase + 1024, 4096) && opened[zbase]->subs.size() >= 3);
    puts("ok");
    fflush(stdout);
    _Exit(0);
}
"""
state = between(SRC, "struct SubRun {", "std::atomic<bool> copies_on{false};")
pool_grow_src = block(SRC, "bool part_open(Opened& o")
lock_at = pool_grow_src.index("std::unique_lock lk(opened_mu);", pool_grow_src.index("pages_map_span("))
erase_at = pool_grow_src.index("o.subs.erase(it)")
if erase_at < lock_at:
    raise SystemExit("part_open erases from o.subs before taking opened_mu")
code = "\n".join([
    block(SRC, "void copy_add(uint64_t lo"), block(SRC, "std::unique_ptr<SubRun> run_open("), block(SRC, "uint64_t committed_end(uint64_t lo"),
    pool_grow_src, block(SRC, "bool pool_grow(Opened& o"), block(SRC, "void pool_widen(Opened& o"),
    block(SRC, "Opened* open_pool(uint64_t lo, uint64_t hi) {"),
    block(SRC, "ID3D12Resource* inplace_buffer(uint64_t gpu"), block(SRC, "void pools_fill() {"),
    block(SRC, "void copy_pools_collected(uint32_t before) {")])
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM.replace("@STATE@", state).replace("@NEED@", NEED).replace("@CODE@", code), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O2", "-Wall", "-pthread", "-mavx2", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o",
                    str(t / "t")], check=True)
    for locked in ([], ["locked"]):
        r = subprocess.run([str(t / "t"), *locked], capture_output=True, text=True, timeout=120)
        if r.returncode or r.stdout.strip() != "ok":
            raise SystemExit(f"a pool copied in parts {locked}: " + (r.stdout + r.stderr).strip() + f" (exit {r.returncode})")
print("a pool there is no room to copy whole is copied as far as the draws use it, and the rest once there is room")

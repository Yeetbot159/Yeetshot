"""Lazy copied pools and the copied-pools summary: cuts open_pool and pools_present out of gpu/d3d12/d3d_memory.cpp and runs them on
plain memory with a stand-in for Direct3D, whose buffers fail once they are past the room there is:
- with memory level 1 and a pool of 32 MB, open_pool copies it in parts as used, without trying a whole copy first;
- at memory level 1, a pool below RX_D3D12_COPY_PARTS_MIN_MB (default 32) still takes the whole-copy path;
- with RX_D3D12_COPY_PARTS_LAZY=1 and RX_D3D12_COPY_PARTS_MIN_MB=0, even a small pool takes the lazy path;
- the copied-pools summary counts bytes copied, peak copied bytes, small skipped-zero runs, pools in parts, and bytes not yet copied;
- each copied pool line gives its size and lazy reason;
- a split pool with missing parts reports the missing bytes as not yet copied, including when fill_at was set to its end;
- the final summary at shutdown/exit logs the peak and reports once only.
No GPU, driver or game file:

python -I -B tests/test_d3d12_copy_pools_summary.py [--cxx g++]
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
#include <cstdarg>
#include <cstdio>
#define uint64_t unsigned long long   // (as on Windows: the source mixes it with ...ull)
#include "d3d_copy_pools.h"
#include "d3d_pressure.h"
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
constexpr uint64_t WINDOW = 160ull << 20;
std::vector<uint8_t> window(WINDOW + 4096);
uint8_t* const guest = (uint8_t*)(((uintptr_t)window.data() + 4095) & ~(uintptr_t)4095);
std::vector<char> committed(WINDOW / 4096, 1);
struct Host {
    uint8_t* guest_base() { return guest; }
    uint64_t guest_size() { return WINDOW; }
    uint32_t maps_generation() { return 1; }
} the_host, *host = &the_host;
struct MEMORY_BASIC_INFORMATION { void* BaseAddress; size_t RegionSize; DWORD State; DWORD Protect; };
size_t VirtualQuery(const void* p, MEMORY_BASIC_INFORMATION* mi, size_t n) {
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
std::vector<std::string> log_lines;
void logf(const char* fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    log_lines.push_back(b);
}
bool logged_contains(const std::string& s) {
    for (const auto& l : log_lines) if (l.find(s) != std::string::npos) return true;
    return false;
}
std::string logged_starting(const std::string& prefix) {
    std::string out;
    for (const auto& l : log_lines) if (!l.compare(0, prefix.size(), prefix)) out = l;
    return out;
}
bool env_on(const char*) { return false; }
int env_lazy = 0, env_min = 32;
int env_int(const char* name, int d) {
    if (!strcmp(name, "RX_D3D12_COPY_PARTS_LAZY")) return env_lazy;
    if (!strcmp(name, "RX_D3D12_COPY_PARTS_MIN_MB")) return env_min;
    return d;
}
bool diag_maps_pools() { return false; }
bool lookups_locked() { return true; }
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
struct { void add(uint64_t, uint64_t, int) {} } cover;
@STATE@
bool opened_to(const Opened& o, uint64_t hi) { return hi <= o.hi; }
void pages_map(Opened&, uint64_t, uint64_t) {}
void pages_map_span(ID3D12Resource*, uint64_t, uint64_t, std::vector<int64_t>&, uint64_t, uint64_t) {}
void retire(Opened* o, bool) { retired.push_back(o); }
void opened_set(uint64_t lo, Opened* o) { opened[lo] = o; }
void pools_fill() {}
namespace retired_give_back { enum class Mode { KEEP, AT_ONCE, GRACE }; }
retired_give_back::Mode keep_mode() { return retired_give_back::Mode::AT_ONCE; }
void pools_close(retired_give_back::Mode) {}
void reclaim_zero_sweep(int64_t, int) {}
long long page_views_used() { return 0; }
long long page_views_free() { return 0; }
@CODE@
int main(int argc, char** argv) {
    CHECK(argc == 2);
    const std::string mode = argv[1];
    constexpr uint64_t M = 1ull << 20;
    memset(guest, 0x5a, WINDOW);
    if (mode == "level1") {
        env_lazy = 0, env_min = 32, level = 1, room = 1ull << 40;
        const uint64_t A = 1 * M, B = 40 * M, C = 64 * M;
        Opened* a = open_pool(A, A + 32 * M);
        CHECK(a && a->split && a->parts && !a->buf && a->copy_target_bytes == 32 * M && a->fill_at == A);
        CHECK(copied == 0 && tried == 0);
        CHECK(logged_contains("copied for the GPU as far as there is room, the rest a part at a time as it is used"));
        Opened* b = open_pool(B, B + 16 * M);
        CHECK(b && !b->split && b->buf && !b->parts && copied == 16 * M && tried == 1);
        CHECK(logged_contains("16.0 MB) copied for the GPU in "));
        level = 0;
        Opened* c = open_pool(C, C + 32 * M);
        CHECK(c && !c->split && c->buf && !c->parts && copied == 48 * M && tried == 2);
        CHECK(logged_contains("32.0 MB) copied for the GPU in "));
    } else if (mode == "lazy1") {
        env_lazy = 1, env_min = 0, level = 0, room = 1ull << 40;
        Opened* a = open_pool(1 * M, 1 * M + 256 * 1024);
        CHECK(a && a->split && a->parts && !a->buf && a->copy_target_bytes == 256 * 1024);
        CHECK(copied == 0 && tried == 0);
        CHECK(logged_contains("copied for the GPU as far as there is room, the rest a part at a time as it is used"));
    } else if (mode == "summary") {
        env_lazy = 0, env_min = 32, room = 1ull << 40;
        const uint64_t A = 1 * M, D = 40 * M, C = 64 * M, B = 96 * M;
        level = 1;
        Opened* a = open_pool(A, A + 32 * M);
        CHECK(a && a->split && a->parts && !a->buf && a->copy_target_bytes == 32 * M);
        auto sub_a = std::make_unique<SubRun>();
        sub_a->lo = A, sub_a->hi = A + 8 * M;
        a->subs.push_back(std::move(sub_a));
        level = 0;
        Opened* d = open_pool(D, D + 8 * M);
        CHECK(d && !d->split && d->buf && copied == 8 * M);
        // (64 MB pool: a 1 MB hole and a 512 KB skipped-zero run; room for the first 8 MB run only)
        std::fill(committed.begin() + (C + 8 * M) / 4096, committed.begin() + (C + 9 * M) / 4096, 0);
        memset(guest + C + 16 * M, 0, 512 * 1024);
        room = in_use + 10 * M;
        Opened* c = open_pool(C, C + 32 * M);
        CHECK(c && c->split && c->parts && !c->zero_skipped && c->zero_skipped_bytes == 512 * 1024);
        CHECK(c->copy_target_bytes == 32 * M - M - 512 * 1024);
        CHECK(c->subs.size() == 1 && c->subs[0]->lo == C && c->subs[0]->hi == C + 8 * M);
        CHECK(copied == 16 * M);
        // (a split pool with missing parts whose fill_at was moved to its end)
        auto b = std::make_unique<Opened>();
        b->lo = B, b->hi = B + 16 * M, b->pool_lo = B, b->pool_hi = B + 16 * M;
        b->split = true, b->parts = true, b->lazy_reason = LazyReason::no_room, b->fill_at = b->hi, b->copy_target_bytes = 16 * M;
        auto sub_b = std::make_unique<SubRun>();
        sub_b->lo = B, sub_b->hi = B + 4 * M;
        b->subs.push_back(std::move(sub_b));
        Opened* raw_b = b.get();
        opened_all.push_back(std::move(b));
        opened_set(B, raw_b);
        pools = {{A, A + 32 * M}, {D, D + 8 * M}, {C, C + 32 * M}, {B, B + 16 * M}};
        pools_present(600);
        const std::string line = logged_starting("d3d12: copied pools:");
        char want[256];
        snprintf(want, sizeof want,
                 "d3d12: copied pools: 4 pools, 28.0 MB copied, peak 28.0 MB copied, 0.5 MB zero blocks skipped, 3 in parts, "
                 "58.5 MB not yet copied");
        CHECK(line == want);
        CHECK(raw_b->fill_at == raw_b->hi && raw_b->copy_target_bytes > 4 * M);
        CHECK(logged_contains("d3d12: copied pool 0x100000 (32.0 MB): lazy reason memory level 1"));
        CHECK(logged_contains("d3d12: copied pool 0x2800000 (8.0 MB): not lazy, whole copy"));
        CHECK(logged_contains("d3d12: copied pool 0x4000000 (32.0 MB): lazy reason no room for a whole copy"));
        CHECK(logged_contains("d3d12: copied pool 0x6000000 (16.0 MB): lazy reason no room for a whole copy"));
        // (remove the whole 8 MB pool: the final summary keeps the 28 MB peak)
        {
            std::unique_lock lk(opened_mu);
            opened.erase(D);
        }
        copy_pools_summary_final();
        copy_pools_summary_final();
        const std::string final_line = logged_starting("d3d12: copied pools (final):");
        snprintf(want, sizeof want,
                 "d3d12: copied pools (final): 3 pools, 20.0 MB copied, peak 28.0 MB copied, 0.5 MB zero blocks skipped, "
                 "3 in parts, 58.5 MB not yet copied");
        CHECK(final_line == want);
        int finals = 0;
        for (const auto& l : log_lines)
            if (!l.compare(0, strlen("d3d12: copied pools (final):"), "d3d12: copied pools (final):")) finals++;
        CHECK(finals == 1);
    } else {
        CHECK(false);
    }
    puts("ok");
    return 0;
}
"""

state = between(SRC, "struct SubRun {", "std::atomic<bool> copies_on{false};")
code = "\n".join([
    block(SRC, "void copy_add(uint64_t lo"), block(SRC, "std::unique_ptr<SubRun> run_open("),
    block(SRC, "uint64_t committed_end(uint64_t lo"), block(SRC, "Opened* open_pool(uint64_t lo, uint64_t hi) {"),
    block(SRC, "void copied_pools_summary(bool at_exit) {"), block(SRC, "void pools_present(int64_t number) {"),
    block(SRC, "void copy_pools_summary_final() {")])
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM.replace("@STATE@", state).replace("@CODE@", code), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-pthread", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o",
                    str(t / "t")], check=True)
    for mode in ("level1", "lazy1", "summary"):
        r = subprocess.run([str(t / "t"), mode], capture_output=True, text=True, timeout=120)
        if r.returncode or r.stdout.strip() != "ok":
            raise SystemExit("copied pools summary (%s): %s" % (mode, (r.stdout + r.stderr).strip()))
api_src = (ROOT / "gpu/d3d12/d3d_api.cpp").read_text(encoding="utf-8")
if "copy_pools_summary_final();" not in block(api_src, "void api_finish() {"):
    raise SystemExit("api_finish does not write the final copied-pools summary")
if "d3d::copy_pools_summary_final();" not in api_src:
    raise SystemExit("mkwvk_close_asked does not write the final copied-pools summary")
print("lazy copied pools open as used, and the copied-pools summary counts copied, peak, skipped and missing bytes")

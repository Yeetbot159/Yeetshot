"""Direct3D 12: guest memory's page table and its twin over the VRAM mirrors hold the entries of the game's pools, 32 MB, and nothing writes past them
(gpu/d3d12/d3d_pages.h).

The table has no entries for NVN's virtual pools (from 1 TB), where no pool opens in place: 8 MB less of a console's 5 GB. GPU work writes virtual pools
all the time, and each such write asks for its pages' entries in the twin (d3d_draw.cpp mirror_pages_range): past the table's end, so it must be left out.
This runs d3d_draw.cpp's and d3d_memory.cpp's own writers over tables that end at a page that can't be written. No GPU, driver or game file:

python -I -B tests/test_d3d12_page_table.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_SKIP = {"windows": "the page after the table is closed with mprotect: checked on Linux"}
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
D3D = ROOT / "gpu/d3d12"
draw = (D3D / "d3d_draw.cpp").read_text(encoding="utf-8")
memory = (D3D / "d3d_memory.cpp").read_text(encoding="utf-8")
# (a pool from 1 TB on is never opened, so the last window's entries would be 0 for good)
if "gpu >= kVirtualBase" not in block(memory, "ID3D12Resource* inplace_buffer(uint64_t gpu, uint64_t* offset, uint64_t* avail, uint64_t need, bool written) {"):
    sys.exit("FAIL: d3d_memory.cpp may open pools from 1 TB on: the page table has no entries for them (d3d_pages.h)")
if draw.count("pd.Width = kPagesHeld * 8;") != 1:
    sys.exit("FAIL: d3d_draw.cpp: the page table is not as large as kPagesHeld says")

PROGRAM = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <span>
#include <string>
#include <sys/mman.h>
#include <utility>
#include <vector>
#define uint64_t unsigned long long   // (as on Windows: the source mixes it with ...ull)
#include "d3d_pages.h"
using namespace d3d;
#define NEED(c) do { if (!(c)) printf("FAIL line %d: %s\n", __LINE__, #c), std::exit(1); } while (0)
struct ID3D12Resource {} pool;
template <class... A> void logf(const char*, A...) {}
constexpr uint64_t kPoolViews = 100;
struct PoolView { ID3D12Resource* buf = nullptr; uint64_t offset = 0, bytes = 0, mirror = 0, mirror_at = 0; };
std::vector<PoolView> pool_views;
std::map<uint64_t, uint64_t> gpu_pages, store_pages, back_pages;
uint64_t *pages_cpu, *pages_shadow, *mirror_pages_cpu;
uint64_t* table() {   // (one that ends at a page no one may touch)
    const size_t n = kPagesHeld * 8;
    char* m = (char*)mmap(nullptr, n + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    NEED(m != MAP_FAILED && !mprotect(m + n, 4096, PROT_NONE));
    return (uint64_t*)m;
}
uint64_t* page_table() { return pages_cpu; }
uint64_t* page_table_shadow() { return pages_shadow; }
void page_table_shadow_commit(uint64_t, uint64_t) {}
bool page_table_shadow_committed(uint64_t i, uint64_t* end) { return *end = kPagesHeld, i < kPagesHeld; }
int64_t page_view(ID3D12Resource* b, uint64_t o, uint64_t n) { return pool_views.push_back({b, o, n, 7, 0}), kPoolViews + pool_views.size() - 1; }
@CUTS@
int main() {
    setbuf(stdout, nullptr);
    pages_cpu = table(), pages_shadow = table(), mirror_pages_cpu = table();
    NEED(kPagesHeld * 8 == 32ull << 20 && kPagesEnd == 1ull << 40);
    for (const auto& w : kPagesWindows) NEED(w.base + w.bytes <= kPagesEnd && w.first + (w.bytes >> 12) <= kPagesHeld);
    // the first and the last pages the table has: written, over the mirror, back to the pool, gone again
    for (const uint64_t lo : {0x1000000000ull, 0x7ffffff000ull}) {
        std::vector<int64_t> views;
        pages_map_span(&pool, lo, lo + 4096, views, lo, lo + 4096);
        const int64_t i = mkwvk::page_table_index(lo);
        NEED(i >= 0 && (uint64_t)i < kPagesHeld && pages_cpu[i] == (uint64_t)views[0] << 32 && mirror_pages_cpu[i] == 7ull << 32);
        gpu_pages = {{lo, lo + 4096}};
        mirror_pages_range(lo, lo + 1);
        NEED(mirror_pages_cpu[i] == pages_cpu[i]);
        pages_unmap_span(lo, lo + 4096, views);
        NEED(!pages_cpu[i] && !pages_shadow[i] && !mirror_pages_cpu[i]);
    }
    // what the GPU writes in a virtual pool, its first page, all of them, and a range over the edge: nothing is written past the end
    puts("(a crash from here on is a write past the table's end)");
    mirror_pages_range(1ull << 40, (1ull << 40) + 4096);
    mirror_pages_range(1ull << 40, (1ull << 40) + (4ull << 30));
    mirror_pages_range(0x7ffffff000ull, (1ull << 40) + 65536);
    puts("ok: the page table ends where the game's pools do, and a write to a virtual pool leaves it alone");
}
"""
cuts = "\n".join(block(t, s) for t, s in (
    (draw, "bool marked_in(const std::map<uint64_t, uint64_t>& set, uint64_t lo, uint64_t hi) {"),
    (draw, "void mirror_pages_range(uint64_t lo, uint64_t hi) {"),
    (memory, "void pages_map_span(ID3D12Resource* buf, uint64_t olo, uint64_t ohi, std::vector<int64_t>& views, uint64_t lo, uint64_t hi) {"),
    (memory, "void pages_unmap_span(uint64_t olo, uint64_t ohi, const std::vector<int64_t>& views) {")))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(PROGRAM.replace("@CUTS@", cuts), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-I", str(D3D), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print((r.stdout + r.stderr).strip() + (f"\nFAIL: it ended with {r.returncode}" if r.returncode else ""))
    raise SystemExit(1 if r.returncode else 0)

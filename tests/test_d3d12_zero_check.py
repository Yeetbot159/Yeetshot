"""The look whether a big texture's storage is all zero reads no memory that the game never used (gpu/d3d12/d3d_texture.cpp
storage_all_zero; no game, GPU or driver).

A page of guest memory is only reserved until something touches it, and a read touches it: Windows then has to back it. The game's
12288 x 12288 shadow map, 288 MB nothing had written, and a 32 MB one were read whole as Kokiri Forest loaded on a Series S: 320 MB
more in use until the next picture, when the console's app has 5,120 MB, and 64 MB more in the last seconds before one was closed at
its limit (issue 41). Cuts the function out of the source as it is, over plain memory with a stand-in for VirtualQuery. What is only
reserved holds ones there, so a look at it is seen:
- storage never used, whole or with used zeros in it, is all zero, and only the used part was read;
- a byte that is not zero is found in the first and the last used page, and in the storage's last byte;
- storage of a size the check's threads don't divide evenly is read to its end;
- where VirtualQuery fails, everything is read, as before;
- storage under 32 MB, or not in one piece, is not looked at.

python -I -B tests/test_d3d12_zero_check.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef unsigned long DWORD;
struct MEMORY_BASIC_INFORMATION { void* BaseAddress; size_t RegionSize; DWORD State; };
enum : DWORD { MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000 };
constexpr uint64_t kPage = 65536;
std::vector<uint8_t> m;
std::vector<char> used;   // (by 64 KB, as the game's memory is taken)
bool query_works = true;
size_t VirtualQuery(const void* at, MEMORY_BASIC_INFORMATION* mi, size_t n) {
    if (!query_works) return 0;
    const size_t i = (size_t)(static_cast<const uint8_t*>(at) - m.data()) / kPage;
    size_t j = i;
    while (j < used.size() && used[j] == used[i]) j++;
    *mi = {m.data() + i * kPage, (j - i) * kPage, used[i] ? MEM_COMMIT : MEM_RESERVE};
    return n;
}
struct Host {
    uint64_t avail = ~0ull;
    const uint8_t* gpu_ptr(uint64_t gpu, uint64_t* left) { return *left = std::min<uint64_t>(avail, m.size() - gpu), m.data() + gpu; }
} the_host, *host = &the_host;
int64_t work_clock() { return 0; }
template <class... A> void logf(const char*, A...) {}
FUNCTION
void take(size_t from, size_t to) {
    for (size_t i = from; i < to; i++) used[i] = 1, memset(m.data() + i * kPage, 0, kPage);
}
int main() {
    constexpr uint64_t kSize = 40ull << 20;
    const size_t pages = kSize / kPage;
    m.assign(kSize + kPage, 1), used.assign(pages + 1, 0);
    CHECK(storage_all_zero(0, kSize));                 // (never used)
    take(3, 5), take(200, 207), take(pages - 1, pages);
    CHECK(storage_all_zero(0, kSize));                 // (zeros where it is used)
    for (const uint64_t at : {3 * kPage, 5 * kPage - 1, 203 * kPage + 77, kSize - 1}) {
        m[at] = 1;
        CHECK(!storage_all_zero(0, kSize));
        m[at] = 0;
    }
    CHECK(storage_all_zero(kPage / 2, kSize - kPage)); // (from the middle of a page: no look past the used part's end)
    take(0, pages);
    const uint64_t odd = kSize - 5;
    CHECK(storage_all_zero(0, odd));
    m[odd - 1] = 1;
    CHECK(!storage_all_zero(0, odd));
    CHECK(storage_all_zero(0, odd - 1));
    m[odd - 1] = 0;
    query_works = false;
    CHECK(storage_all_zero(0, kSize));
    m[7 * kPage] = 1;
    CHECK(!storage_all_zero(0, kSize));
    m[7 * kPage] = 0;
    query_works = true;
    CHECK(!storage_all_zero(0, 1 << 20));
    the_host.avail = kSize / 2;
    CHECK(!storage_all_zero(0, kSize));
    puts("ok");
}
"""
source = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
cut = block(source, "bool storage_all_zero(uint64_t gpu, uint64_t size) {")
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM.replace("FUNCTION", cut), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-pthread", str(t / "t.cpp"), "-o", str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("storage_all_zero: " + (r.stdout + r.stderr).strip())
print("a big texture's storage is looked at only where the game has used it")

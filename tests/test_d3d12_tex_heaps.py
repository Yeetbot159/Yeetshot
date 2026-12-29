"""Direct3D 12: the sampled textures' heaps (gpu/d3d12/d3d_texture.cpp, RX_D3D12_TEX_HEAPS). Compiles the heaps' own code against a
stand-in device that grants alignments as Direct3D does, and checks for the PC's mode (1) and the Xbox package's (2): no two
textures share a byte, every range is aligned, a range comes back only once the GPU is past it, all come back, empty heaps go; and
that mode 2 places the small textures alone and takes far less than a committed resource each. No GPU, driver or game file:

python -I -B tests/test_d3d12_tex_heaps.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

source = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
heaps = source[source.index("int tex_heaps_mode() {"):source.index("\nstruct Tex {")]
package = (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8")
if not re.search(r'\{"RX_D3D12_TEX_HEAPS", "2"\}', package):
    raise SystemExit("xbox/app/modules.h: the package does not place its small textures (RX_D3D12_TEX_HEAPS=2)")
compact = source[source.index("void tex_compact("):source.index("Key key_of(")]
if "tex_heaps_small() ? kCompactSmallFrom" not in compact:
    raise SystemExit("d3d_texture.cpp: the small textures' heaps are compacted no sooner than the PC's")

STAND_INS = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <utility>
#include <vector>
using HRESULT = long;
using UINT = unsigned;
#define SUCCEEDED(h) ((h) >= 0)
#define IID_PPV_ARGS(x) x
constexpr uint64_t D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT = 4096, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT = 65536;
constexpr int D3D12_HEAP_TYPE_DEFAULT = 1, D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES = 0x84, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED = 0x1000;
enum D3D12_RESOURCE_STATES { D3D12_RESOURCE_STATE_COPY_DEST };
struct D3D12_HEAP_DESC { uint64_t SizeInBytes; struct { int Type; } Properties; uint64_t Alignment; int Flags; };
struct D3D12_RESOURCE_DESC { uint64_t Alignment = 0, texels = 0; };   // (texels: the bytes of the texture)
struct D3D12_RESOURCE_ALLOCATION_INFO { uint64_t SizeInBytes, Alignment; };
struct ID3D12Heap { uint64_t bytes; };
struct ID3D12Resource { ID3D12Heap* heap; uint64_t at; };
template <class T> struct Ref {
    std::unique_ptr<T> p;
    T** put() { p.reset(), raw = nullptr; return &raw; }
    T* get() { if (raw) p.reset(raw), raw = nullptr; return p.get(); }
    void reset() { get(), p.reset(); }
    explicit operator bool() const { return p || raw; }
    T* raw = nullptr;
    Ref() = default;
    Ref(Ref&& o) : p(std::move(o.p)), raw(std::exchange(o.raw, nullptr)) {}
    Ref& operator=(Ref&& o) { get(), p = std::move(o.p), raw = std::exchange(o.raw, nullptr); return *this; }
    ~Ref() { get(); }
};
struct Fence { uint64_t done = 0; uint64_t GetCompletedValue() const { return done; } };
struct Device {
    bool refuse_not_zeroed = false, refuse_heaps = false, refuse_placed = false;
    HRESULT CreateHeap(const D3D12_HEAP_DESC* d, ID3D12Heap** out) {
        if (refuse_heaps || (refuse_not_zeroed && d->Flags & D3D12_HEAP_FLAG_CREATE_NOT_ZEROED)) return -1;
        *out = new ID3D12Heap{d->SizeInBytes};
        return 0;
    }
    HRESULT CreatePlacedResource(ID3D12Heap* h, uint64_t at, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, void*, ID3D12Resource** out) {
        if (refuse_placed) return -1;
        *out = new ID3D12Resource{h, at};
        return 0;
    }
    // (as Direct3D: 4 KB is granted to a texture of 64 KB at most, any other is a multiple of 64 KB; a refused one is ~0)
    void GetResourceAllocationInfo(D3D12_RESOURCE_ALLOCATION_INFO* ai, UINT, UINT, const D3D12_RESOURCE_DESC* d) { *ai = info(d); }
    D3D12_RESOURCE_ALLOCATION_INFO GetResourceAllocationInfo(UINT, UINT, const D3D12_RESOURCE_DESC* d) { return info(d); }
    static D3D12_RESOURCE_ALLOCATION_INFO info(const D3D12_RESOURCE_DESC* d) {
        if (d->Alignment == 4096 && d->texels > 65536) return {~0ull, 65536};
        const uint64_t a = d->Alignment == 4096 ? 4096 : 65536;
        return {(d->texels + a - 1) & ~(a - 1), a};
    }
};
struct { Device* dev; Fence* fence; uint64_t signaled = 0; } dev{new Device, new Fence};
struct Host { int (*ab_value)(const char*, int); }* host = nullptr;
int mode_now = 1;
int env_int(const char*, int) { return mode_now; }
bool device_ok(HRESULT hr, const char*) { return hr >= 0; }
inline bool memory_room(uint64_t, const char*) { return true; }
template <class... A> void logf(const char*, A...) {}
template <class... A> void name_object(A...) {}
"""

TEST = r"""
#define NEED(c) do { if (!(c)) return printf("FAIL line %d (mode %d): %s\n", __LINE__, mode_now, #c), 1; } while (0)
struct Held { uint32_t heap; uint64_t at, bytes, align; Ref<ID3D12Resource> res; };
int main(int, char** argv) {
    mode_now = atoi(argv[1]);
    const bool small = mode_now == 2;
    std::mt19937 rng(7);
    std::vector<Held> held;
    auto place = [&](uint64_t texels) {
        D3D12_RESOURCE_DESC rd;
        rd.texels = texels;
        Held h{};
        if (!tex_place_res(rd, h.res, &h.heap, &h.at, &h.bytes, &h.align)) return false;
        held.push_back(std::move(h));
        return true;
    };
    auto apart = [&] {   // (no byte is two textures', or a texture's and free, and each lies in its heap)
        std::vector<std::map<uint64_t, uint64_t>> in(tex_heaps.size());
        for (const Held& h : held)
            if (h.at % h.align || h.at + h.bytes > tex_heap_bytes() || !tex_heaps[h.heap].heap || !in[h.heap].emplace(h.at, h.bytes).second) return false;
        for (const TexDying& d : tex_dying) if (!in[d.heap].emplace(d.at, d.bytes).second) return false;
        for (size_t i = 0; i < in.size(); i++) {
            if (!tex_heaps[i].heap) continue;
            uint64_t used = 0, end = 0;
            for (const auto& [at, n] : in[i]) used += n;
            if (used != tex_heaps[i].used) return false;
            for (const auto& [at, n] : tex_heaps[i].free) if (!in[i].emplace(at, n).second) return false;
            for (const auto& [at, n] : in[i]) { if (at != end) return false; end = at + n; }
            if (end != tex_heap_bytes()) return false;
        }
        return true;
    };
    NEED(tex_heaps_on() == (mode_now != 0));
    // which textures are placed
    NEED(place(5000) && held.back().bytes == 8192 && held.back().align == 4096);
    NEED(place(100000) == !small && place(8 << 20) == !small && !place((8 << 20) + 1));
    NEED(tex_heaps[0].heap.get()->bytes == (small ? 4u << 20 : 16u << 20));
    // a busy run: textures come and go, the GPU 2 lists behind
    for (int step = 0; step < 6000; step++) {
        if (rng() % 100 < (step < 3000 ? 62 : 45) || held.empty()) {
            place(rng() % (rng() % 4 ? 20000 : 65536) + 1);
        } else {
            const size_t i = rng() % held.size();
            tex_let_go(held[i].heap, held[i].at, held[i].bytes);
            std::swap(held[i], held.back());
            held.pop_back();
        }
        if (step % 20 == 0) {
            dev.signaled++;
            if (dev.signaled > 2) dev.fence->done = dev.signaled - 2;
            tex_heaps_trim();
            for (const TexDying& d : tex_dying) NEED(d.value > dev.fence->done);
            NEED(apart());
        }
    }
    // against a committed resource each
    while (held.size() < 2000) NEED(place(rng() % 20000 + 1));
    uint64_t live = 0, heaps = 0;
    for (const TexHeap& h : tex_heaps) if (h.heap) heaps += tex_heap_bytes();
    for (const Held& h : held) live += h.bytes < 65536 ? 65536 : h.bytes;
    printf("mode %d: %zu textures: %llu KB of heaps, %llu KB with a committed resource each\n", mode_now, held.size(),
           (unsigned long long)heaps >> 10, (unsigned long long)live >> 10);
    if (small) NEED(heaps * 2 < live);
    // all let go: not back before the GPU is past them, then every heap but one goes
    for (Held& h : held) tex_let_go(h.heap, h.at, h.bytes);
    held.clear();
    tex_heaps_trim();
    NEED(!tex_dying.empty());
    dev.fence->done = ++dev.signaled;
    tex_heaps_trim();
    int left = 0;
    for (const TexHeap& h : tex_heaps) if (h.heap) left++, tex_dying.empty() || (left = 99);
    NEED(left == 1 && apart() && tex_heaps_free() == tex_heap_bytes());
    // a device that refuses: a committed resource then, and no range lost
    dev.dev->refuse_placed = true;
    NEED(!place(5000) && apart());
    dev.dev->refuse_placed = false, dev.dev->refuse_heaps = true;
    for (int n = 0; place(65536);) NEED(++n <= 256);
    NEED(apart());
    dev.dev->refuse_heaps = false, dev.dev->refuse_not_zeroed = true;
    NEED(place(65536) && apart());
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix="longshot-d3d12-heaps-") as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(STAND_INS + heaps + TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O2", str(src), "-o", str(exe)], check=True)
    for mode in "12":
        r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit(r.stdout + r.stderr or "failed: %d" % r.returncode)
print("PASS: the sampled textures' heaps keep their books, and the console's hold its small textures")

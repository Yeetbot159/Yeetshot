"""Direct3D 12: the GPU's ASTC decoder takes the memory its textures need, not 32 MB for good (gpu/d3d12/d3d_astc_room.h, d3d_draw.cpp astc_room).

A console counts it against the app's 5 GB from the first texture on. The decoder's buffer begins at 4 MB there and grows for a texture whose one layer is
larger; on a PC it is 32 MB as before. The smaller buffer is let go once the GPU passed the list that read it, not before; a buffer there is no memory for
leaves the one before it in use, and is asked for again. Every layer of a texture is decoded once, whatever the room. No GPU, driver or game file:

python -I -B tests/test_d3d12_astc_room.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
D3D = ROOT / "gpu/d3d12"
draw = (D3D / "d3d_draw.cpp").read_text(encoding="utf-8")

texture = (D3D / "d3d_texture.cpp").read_text(encoding="utf-8")
# (no room for the decoder's buffer: the CPU decodes the texture, rather than no one)
if texture.count("if (x->astc_gpu && astc_has_room(*x)) {") != 1:
    sys.exit("FAIL: a texture the GPU's decoder has no memory for is not decoded on the CPU (d3d_texture.cpp tex_refresh)")

PROGRAM = r"""
#include "d3d_astc_room.h"
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>
using namespace d3d;
#define NEED(c) do { if (!(c)) printf("FAIL line %d: %s\n", __LINE__, #c), std::exit(1); } while (0)
using HRESULT = long;
enum { D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_DIMENSION_BUFFER, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_HEAP_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON };
struct D3D12_HEAP_PROPERTIES { int Type; };
struct D3D12_RESOURCE_DESC { int Dimension; uint64_t Width; int Height, DepthOrArraySize, MipLevels; struct { int Count; } SampleDesc; int Layout, Flags; };
int alive = 0;
uint64_t held = 0;
struct ID3D12Resource { uint64_t n; void Release() { alive--, held -= n, delete this; } };
template <class T> struct Ref {
    T* p = nullptr;
    ~Ref() { if (p) p->Release(); }
    T** put() { return &p; }
    T* get() const { return p; }
};
#define IID_PPV_ARGS(x) x
struct Dev {
    bool refuse = false;
    HRESULT CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, int, const D3D12_RESOURCE_DESC* d, int, void*, ID3D12Resource** out) {
        if (refuse) return -1;
        return alive++, held += d->Width, *out = new ID3D12Resource{d->Width}, 0;
    }
} made_by;
struct Fence { uint64_t at = 0; uint64_t GetCompletedValue() const { return at; } } fence;
template <class T> struct P { T* p; T* operator->() const { return p; } };
struct { P<Dev> dev{&made_by}; P<Fence> fence{&::fence}; uint64_t signaled = 0; } dev;
uint64_t limit = 5024;
bool room = true;
uint64_t memory_limit_mb() { return limit; }
bool memory_room(uint64_t, const char*) { return room; }
bool device_ok(HRESULT r, const char*) { return r >= 0; }
void name_object(ID3D12Resource*, const char*) {}
struct AstcDecoder {
    Ref<ID3D12Resource> in;
    uint64_t bytes = 0;
    std::vector<std::pair<uint64_t, ID3D12Resource*>> before;
};
AstcDecoder astc;
@CUT@
constexpr uint64_t MB = 1 << 20;
// one texture, as tex_refresh asks for it: two levels of a layer of `chain` bytes
struct LevelGeo { uint64_t offset, swizzled; };
struct nvn_texdesc { int format; uint64_t chain; };
struct nvn_texlayout { uint64_t layer_size; };
struct Tex { nvn_texdesc d; nvn_texlayout L; uint32_t levels, layers, skip = 0; };
struct Host { int fmt_bpb(int, int*, int*) { return 16; } } host_, *host = &host_;
LevelGeo level_geo(const nvn_texdesc& d, int, int, int, uint32_t level) { return level ? LevelGeo{d.chain - 16, 16} : LevelGeo{0, d.chain - 16}; }
@TEX@
int main() {
    for (const bool limited : {false, true})
        for (const uint64_t chain : {uint64_t(16), MB, 3 * MB + 48, 4 * MB, 17 * MB, 32 * MB})
            for (const uint64_t pad : {uint64_t(0), uint64_t(512)})
                for (const uint32_t layers : {1u, 2u, 6u, 31u, 2048u}) {
                    const uint32_t n = astc_layers_a_run(chain, chain + pad, layers, limited);
                    const uint64_t run = (n - 1) * (chain + pad) + chain;
                    NEED(n >= 1 && n <= layers && run <= kAstcRunBytes && run <= std::max(astc_room_first(limited), chain));
                    NEED(n == layers || run + chain + pad > std::max(astc_room_first(limited), chain));   // (no more runs than there have to be)
                    NEED(astc_room_for(0, run) >= run && astc_room_for(0, run) <= kAstcRunBytes);
                }
    NEED(astc_room_first(false) == 32 * MB);
    // a console: 4 MB until a layer is larger, the old one kept as long as the GPU may read it
    room = false;
    NEED(!astc_room(MB) && !alive && !astc.bytes);   // (no memory: nothing is made, and it is asked for again)
    room = true;
    NEED(astc_room(MB) && held == 4 * MB && astc.in.get());
    NEED(astc_room(4 * MB) && held == 4 * MB && alive == 1);
    dev.signaled = 7;
    made_by.refuse = true;
    NEED(!astc_room(9 * MB + 1) && astc.bytes == 4 * MB && astc.in.get()->n == 4 * MB && alive == 1);
    made_by.refuse = false;
    NEED(astc_room(9 * MB + 1) && astc.bytes == 10 * MB && astc.in.get()->n == 10 * MB && alive == 2);
    fence.at = 7;
    NEED(astc_room(MB) && alive == 2);   // (the open list, sent as 8, may read it)
    fence.at = 8;
    NEED(astc_room(MB) && alive == 1 && held == 10 * MB);
    NEED(astc_room(kAstcRunBytes) && astc.bytes == kAstcRunBytes);
    fence.at = 9, dev.signaled = 9, astc_room(1);
    NEED(alive == 1);
    // a texture's own: a small one and an array of them keep the first buffer, a large layer makes it larger or goes to the CPU
    astc.in.get()->Release(), astc.in.p = nullptr, astc.bytes = 0;
    NEED(astc_has_room({{0, MB}, {MB}, 2, 1}) && astc.bytes == 4 * MB);
    NEED(astc_has_room({{0, MB}, {MB}, 2, 64}) && astc.bytes == 4 * MB);
    room = false;
    NEED(!astc_has_room({{0, 6 * MB}, {6 * MB}, 2, 1}) && astc.bytes == 4 * MB && astc_has_room({{0, MB}, {MB}, 2, 1}));
    room = true;
    NEED(astc_has_room({{0, 6 * MB}, {6 * MB}, 2, 6}) && astc.bytes == 6 * MB);
    // a PC: all of it at once, as before
    astc.in.get()->Release(), astc.in.p = nullptr, astc.bytes = 0, limit = 0, fence.at = 10;
    NEED(astc_room(16) && held == 32 * MB);
    puts("ok: the decoder's buffer is as large as its textures need");
}
""".replace("@TEX@", block(texture, "uint64_t astc_stride(const nvn_texlayout& L, uint32_t layers, uint64_t chain) {") + block(texture, "bool astc_has_room(const Tex& x) {")).replace("@CUT@", block(draw, "bool astc_room(uint64_t bytes) {"))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(D3D), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)

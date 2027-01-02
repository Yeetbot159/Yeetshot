"""A texture there is no room for is held without its largest levels until there is, not left out (gpu/d3d12/d3d_stand_in.h, d3d_texture.cpp).
In a Series X's log arrays of 35 and 64 MB were refused for 85 minutes, 829,325 refusals in all, with the memory at 5,000 to 5,025 MB and
textures allowed to 4,992: the ground had none (issue 90).
- it takes a sixty-fourth, or 256 KB; one as small as that is held whole; one without the levels is left out as before;
- a view's levels are those it has; each level it has is read from where the game keeps it, by the CPU and by the GPU's ASTC decoder;
- a copy names its texels: made at its own size first; so is one the game samples once it fits, one a present, and until then others go;
- all together take 32 MB at most, 16 MB past the limit; RX_D3D12_STAND_INS=0 leaves textures out.
No GPU, driver or game file:

python -I -B tests/test_d3d12_stand_in.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")

CPP = r"""
#include "d3d_stand_in.h"
#include "d3d_pressure.h"
#include <cstdio>
#include <cstdlib>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct Tex { uint64_t stood = 0; };
static MemoryCount memory;
static uint64_t limit_now = 5024, tex_stood = 0;
static uint64_t hard_limit_mb() { return limit_now; }
static int jobs_running() { return 0; }
static bool room_refused = false;
ROOM
int main() {
    const uint64_t MB = 1 << 20;
    CHECK(stand_in_skip(35 * MB, 1024, 1024, 11, 4, 4) == 3 && stand_in_skip(64 * MB, 2048, 2048, 12, 1, 1) == 3);
    CHECK(stand_in_skip(3 * MB / 2, 1024, 1024, 11, 4, 4) == 2);
    CHECK(stand_in_skip(200 << 10, 512, 512, 1, 4, 4) == 0);
    CHECK(stand_in_skip(64 * MB, 4096, 4096, 1, 1, 1) == -1 && stand_in_skip(35 * MB, 1024, 1024, 3, 1, 1) == -1);   // (not the levels)
    CHECK(stand_in_skip(9 * MB, 1030, 1024, 11, 2, 2) == -1 && stand_in_skip(9 * MB, 1030, 1024, 11, 1, 1) > 0);
    const auto levels = [](uint32_t skip, uint32_t base, uint32_t n) { return stand_in_levels(skip, base, n), base * 100 + n; };
    CHECK(levels(3, 0, 11) == 8 && levels(3, 5, 2) == 202 && levels(3, 0, 1) == 1 && levels(3, 2, 3) == 2 && levels(0, 4, 3) == 403);
    memory.count(MemoryCount::kConsole, [&] { return 5025 * MB; });
    memory.count(MemoryCount::kOwn, [&] { return 5025 * MB; });
    CHECK(!texture_fits(35 * MB) && room_refused);
    CHECK(stand_in_room(MB) && memory.now() == 5026 * MB && !stand_in_room(20 * MB));
    tex_stood = kStandInsMost;
    CHECK(!stand_in_room(MB));
    memory.count(MemoryCount::kConsole, [&] { return 4900 * MB; });
    memory.count(MemoryCount::kOwn, [&] { return 4900 * MB; });
    room_refused = false;
    CHECK(texture_fits(35 * MB) && !room_refused);
    limit_now = 0;
    CHECK(!stand_in_room(MB));   // (no limit: nothing is refused for want of it)
    std::puts("ok");
}
""".replace("ROOM", block(texture, "bool stand_in_room(uint64_t bytes) {") + "\n" + block(texture, "bool texture_fits(uint64_t bytes) {"))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    if r.stdout.strip() != "ok":
        sys.exit(r.stdout or "failed")

# the renderer's own stand_in, stand_in_grow and stand_in_view, with a driver that says what a size takes
RUN = r"""
#include "d3d_stand_in.h"
#include <cstdio>
#include <cstdlib>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
typedef uint16_t UINT16;
enum { D3D12_RESOURCE_DIMENSION_TEXTURE2D = 3, D3D12_RESOURCE_DIMENSION_TEXTURE3D = 4 };
struct D3D12_RESOURCE_DESC { int Dimension; uint64_t Width; uint32_t Height; uint16_t DepthOrArraySize, MipLevels; };
struct nvn_view { int set_levels; uint8_t base_level, nlevels; };
struct Tex {
    struct { uint32_t width, height, levels; int format, target; } d;
    struct { bool astc; } f;
    bool zeros;
    uint32_t skip;
    uint64_t whole_bytes, grow_at, stood;
};
static int unaligned_blocks = 0, env = 1, asked = 0, grown = 0;
static bool there = true, fits = false;
static uint64_t tex_stood = 0, tex_now = 100;
static int env_int(const char*, int) { return env; }
static void logf(const char*, ...) {}
struct Takes { uint64_t SizeInBytes; };
static Takes allocation_of(const D3D12_RESOURCE_DESC& d) {   // (a byte a texel)
    uint64_t n = 0;
    for (int m = 0; m < d.MipLevels; m++) n += (std::max<uint64_t>)(1, d.Width >> m) * (std::max<uint64_t>)(1, d.Height >> m);
    return {(n * d.DepthOrArraySize + 65535) & ~65535ull};
}
static bool stand_in_room(uint64_t) { return there; }
static bool texture_fits(uint64_t) { return asked++, fits; }
static bool tex_whole(Tex* x) { return grown++, x->skip = 0, true; }
CUT
int main(int argc, char**) {
    env = argc == 1;
    const D3D12_RESOURCE_DESC ground{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 1024, 1024, 26, 11};
    const uint64_t takes = allocation_of(ground).SizeInBytes;   // (34.7 MB)
    const Tex fresh{{1024, 1024, 11, 0x45, 3}, {false}, false, 0, 0, 0, 0};
    Tex x = fresh;
    D3D12_RESOURCE_DESC rd = ground;
    if (!env) {
        CHECK(!stand_in(&x, rd, takes, false, 4, 4) && rd.Width == 1024);
        return std::puts("off"), 0;
    }
    CHECK(!stand_in(&x, rd, takes, true, 4, 4) && rd.Width == 1024 && !tex_stood);   // (a copy's side: whole or not at all)
    there = false;
    CHECK(!stand_in(&x, rd, takes, false, 4, 4) && rd.Width == 1024 && !x.skip && !tex_stood);
    there = true;
    CHECK(stand_in(&x, rd, takes, false, 4, 4) && x.skip == 3 && rd.Width == 128 && rd.Height == 128 && rd.MipLevels == 8 && rd.DepthOrArraySize == 26);
    CHECK(x.whole_bytes == takes && x.stood == tex_stood && x.stood < takes / 50);
    Tex v3 = fresh, flat = fresh, small = fresh;
    D3D12_RESOURCE_DESC volume{D3D12_RESOURCE_DIMENSION_TEXTURE3D, 512, 512, 64, 5}, one{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 4096, 4096, 1, 1},
        icon{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 256, 256, 1, 9};
    CHECK(!stand_in(&v3, volume, allocation_of(volume).SizeInBytes, false, 1, 1) && volume.Width == 512);
    flat.d.levels = 1;
    CHECK(!stand_in(&flat, one, allocation_of(one).SizeInBytes, false, 1, 1));
    CHECK(stand_in(&small, icon, allocation_of(icon).SizeInBytes, true, 4, 4) && !small.skip && icon.Width == 256 && icon.MipLevels == 9);
    // its views: the levels it has
    nvn_view less, all{1, 0, 11}, last{1, 9, 1}, plain{0, 0, 0}, first{1, 0, 1};
    const nvn_view* v = stand_in_view(x, &all, &less);
    CHECK(v == &less && v->base_level == 0 && v->nlevels == 8);
    v = stand_in_view(x, &last, &less);
    CHECK(v->base_level == 6 && v->nlevels == 1);
    v = stand_in_view(x, &first, &less);
    CHECK(v->base_level == 0 && v->nlevels == 1);
    CHECK(stand_in_view(x, &plain, &less) == &plain && !stand_in_view(x, nullptr, &less) && stand_in_view(small, &all, &less) == &all);
    // it grows once there is room: not asked at each draw, and one a picture
    for (int i = 0; i < 1000; i++) stand_in_grow(&x);
    CHECK(asked == 1 && !grown && x.skip == 3);
    Tex y = x;
    y.grow_at = 0, tex_now += 20, fits = true;
    stand_in_grow(&x), stand_in_grow(&y);
    CHECK(grown == 1 && !x.skip && y.skip == 3);
    tex_now++, stand_in_grow(&y);
    CHECK(grown == 2 && !y.skip);
    std::puts("ok");
}
""".replace("CUT", "\n".join(block(texture, b) for b in ("bool stand_in(Tex* x,", "void stand_in_grow(Tex* x) {", "const nvn_view* stand_in_view(")))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(RUN, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)], check=True)
    for args, said in (([], "ok"), (["off"], "off")):
        r = subprocess.run([str(exe), *args], capture_output=True, text=True)
        if r.stdout.strip() != said:
            sys.exit(r.stdout or "failed")


def order(text, what, *parts):
    at = -1
    for part in parts:
        at = text.find(part, at + 1)
        if at < 0:
            sys.exit(f"{what}: no {part!r} after the one before it")


order(block(texture, "Tex* tex_make("), "tex_make", '!memory_room(takes, "a sampled texture") && !stand_in(x, rd, takes, whole', "CreateCommittedResource(",
      "x->levels = rd.MipLevels")
order(block(texture, "bool stand_in(Tex* x,"), "stand_in", 'env_int("RX_D3D12_STAND_INS", 1)', "if (skip && whole) return false;", "stand_in_room(")
order(block(texture, "bool tex_whole(Tex* x) {"), "tex_whole", "tex_make(&t, x->f, made, true)", "x->skip = 0")
order(block(texture, "bool upload_texels("), "upload_texels", "level_geo(d, bw, bh, bpb, level + skip)")
order(block(texture, "bool upload_astc(Tex* x) {"), "upload_astc", "level_geo(x->d, bw, bh, bpb, level + x->skip)", "level_geo(x->d, bw, bh, bpb, (uint32_t)i + x->skip)")
order(block(texture, "bool tex_refresh(Tex* x) {"), "tex_refresh", "x->levels, x->layers, x->skip)")
srv = block(texture, "bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,")
order(srv, "texture_srv", "if (x->skip) stand_in_grow(x);", "tex_refresh(x)", "!x->skip && flat_wanted(", "stand_in_view(*x, v, &less)")
for where in ("Tex* blocks_take(", "bool held_for("):
    order(block(texture, where), where, "(x->zeros || x->skip) && !tex_whole(x)")
print("a texture there is no room for is held smaller until there is")

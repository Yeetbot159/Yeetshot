"""The blocks of a compressed texture the game draws into as raw integers are drawn, and copied into it (gpu/d3d12/d3d_block_target.h,
d3d_texture.cpp attachment_for, blocks_take, texture_srv). They were left out, "no render target for NVN format 0x49": two noise
volumes stayed empty on every console:
- which views draw blocks: an integer format of a block's bytes, and no other;
- the part of each level both hold, for sizes that are no power of two and levels smaller than a block;
- the passes, and the pipelines made ahead of them, take the same rule; RX_D3D12_BLOCK_TARGETS=0 has the old one;
- the texture sampled takes the blocks before it is given up, once a write, and they are not let go before.
No GPU, driver or game file (tests/test_d3d12_warp.py copies the blocks on Windows' own):

python -I -B tests/test_d3d12_block_target.py [--cxx g++]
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
replay = (ROOT / "gpu/d3d12/d3d_replay.cpp").read_text(encoding="utf-8")


def order(text, what, *parts):
    at = -1
    for part in parts:
        at = text.find(part, at + 1)
        if at < 0:
            sys.exit(f"{what}: no {part!r} after the one before it")


order(block(texture, "bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,"),
      "texture_srv", "newest->writes != newest->blocks_taken && !blocks_take(newest, t, tf, sampled[key])", "const bool copied_since",
      'refused("render targets of another shape or format there"')
order(block(texture, "Tex* blocks_take(Target* y, const nvn_tex* t, const SampleFormat& f, std::unique_ptr<Tex>& slot) {"), "blocks_take",
      "(x->zeros || x->skip) && !tex_whole(x)", "tex_refresh(x)", "D3D12_RESOURCE_STATE_COPY_SOURCE", "D3D12_RESOURCE_STATE_COPY_DEST", "copy_blocks(",
      "x->gpu_wrote = ++use_count", "x->upload_gen = x->checked_gen = memory_generation()", "y->blocks_taken = y->writes")
order(replay, "NOP_SET_RT", "case NOP_SET_RT:", "attachment_for(s->color[i]", "case NOP_CLEAR_COLOR:")
order(texture, "targets_pressure", "const bool unfin_stale =", "x->writes == x->blocks_taken", "idle.push_back(x.get())")

CPP = r"""
#include "d3d_block_target.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static int block_targets = 1;
static int env_int(const char* name, int) { return std::strcmp(name, "RX_D3D12_BLOCK_TARGETS") ? 0 : block_targets; }
namespace d3d {
struct SampleFormat { DXGI_FORMAT res; };
enum { BC4 = 0x49, BC7 = 0x50, RGBA16UI = 0x30, RGBA8 = 0x25, RGBA8_SRGB = 0x26, D16 = 0x33 };
SampleFormat sample_format(int f) {
    return {f == BC4 ? DXGI_FORMAT_BC4_TYPELESS : f == BC7 ? DXGI_FORMAT_BC7_TYPELESS : f == RGBA16UI ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS};
}
DXGI_FORMAT dxgi_format(int f, bool* depth, bool* stencil) {
    *depth = f == D16, *stencil = false;
    return f == RGBA16UI ? DXGI_FORMAT_R16G16B16A16_UINT : f == RGBA8 ? DXGI_FORMAT_R8G8B8A8_UNORM : f == RGBA8_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
           : f == D16 ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_UNKNOWN;
}
DXGI_FORMAT family(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_TYPELESS
           : f == DXGI_FORMAT_R16G16B16A16_UINT ? DXGI_FORMAT_R16G16B16A16_TYPELESS : f;
}
@CUT@
}
using namespace d3d;
int main(int n, char**) {
    if (n > 1) {
        block_targets = 0;
        CHECK(!draws_blocks(BC4, RGBA16UI) && drawn_format(BC4, RGBA16UI, false) == DXGI_FORMAT_UNKNOWN);
        std::puts("ok");
        return 0;
    }
    CHECK(raw_blocks(DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_R16G16B16A16_UINT) && raw_blocks(DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_R32G32_UINT));
    CHECK(raw_blocks(DXGI_FORMAT_BC7_TYPELESS, DXGI_FORMAT_R32G32B32A32_UINT) && !raw_blocks(DXGI_FORMAT_BC7_TYPELESS, DXGI_FORMAT_R16G16B16A16_UINT));
    CHECK(!raw_blocks(DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_R32G32B32A32_UINT) && !raw_blocks(DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT));
    CHECK(!raw_blocks(DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_UINT) && !raw_blocks(DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN));
    CHECK(blocks_along(64) == 16 && blocks_along(65) == 17 && blocks_along(1) == 1 && blocks_along(0) == 1);
    uint32_t w = 0, h = 0;
    CHECK(blocks_level(64, 64, 0, &w, &h) && w == 16 && h == 16);
    CHECK(blocks_level(64, 32, 3, &w, &h) && w == 2 && h == 1);
    CHECK(!blocks_level(64, 32, 4, &w, &h) && !blocks_level(64, 64, 40, &w, &h));
    CHECK(blocks_level(20, 20, 0, &w, &h) && w == 5);
    CHECK(blocks_level(20, 20, 1, &w, &h) && w == 2 && h == 2);   // (10 texels: two whole blocks; the target's level, 5 >> 1)
    CHECK(draws_blocks(BC4, RGBA16UI) && !draws_blocks(BC4, 0) && !draws_blocks(BC4, BC4) && !draws_blocks(BC7, RGBA16UI) && !draws_blocks(RGBA8, RGBA16UI));
    CHECK(drawn_format(BC4, RGBA16UI, false) == DXGI_FORMAT_R16G16B16A16_UINT);   // (the pipelines made ahead)
    CHECK(drawn_format(BC4, 0, false) == DXGI_FORMAT_UNKNOWN && drawn_format(BC4, RGBA16UI, true) == DXGI_FORMAT_UNKNOWN);
    CHECK(drawn_format(RGBA8, RGBA8_SRGB, false) == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && drawn_format(D16, 0, true) == DXGI_FORMAT_D16_UNORM);
    std::puts("ok");
}
"""
FORMATS = """#pragma once
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT,
    DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
    DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_BC5_TYPELESS,
    DXGI_FORMAT_BC6H_TYPELESS, DXGI_FORMAT_BC7_TYPELESS };
"""
cut = [block(texture, "bool draws_blocks(int nvn, int view) {"), block(texture, "DXGI_FORMAT drawn_format(int nvn, int view, bool want_depth) {")]
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    (Path(d) / "dxgiformat.h").write_text(FORMATS, encoding="utf-8")
    src.write_text(CPP.replace("@CUT@", "\n".join(cut)), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", d, "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)], check=True)
    for args in ([], ["off"]):
        r = subprocess.run([str(exe), *args], capture_output=True, text=True)
        if r.stdout.strip() != "ok":
            sys.exit(r.stdout or "failed")
print("a compressed texture's blocks are drawn into and copied over")

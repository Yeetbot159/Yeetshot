"""Direct3D 12: what a texture-to-buffer copy writes into the game's memory once the GPU passed it (gpu/d3d12/d3d_texels_back.h).

Direct3D puts the rows into its buffer 256 bytes apart or a multiple of it, and each image at a multiple of 512. The game's rows follow
each other, or lie its stride apart; what is between them is not the copy's and stays as it is. A 3-component format is held with 4 and
loses the fourth. Every byte of the game's buffer is looked at, one before and one past it too. A copy with no
memory for its buffer is left out; and with RX_D3D12_GPU_COPIES no copy of the GPU's overtakes what the CPU writes late. No GPU, driver or
game file. That the
GPU copies the right texels is xbox/app/test/test_renderer.cpp's.

python -I -B tests/test_d3d12_texels_back.py [--cxx g++]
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

texture, replay = ((ROOT / "gpu/d3d12" / f).read_text(encoding="utf-8") for f in ("d3d_texture.cpp", "d3d_replay.cpp"))
copy = texture[texture.index("a texture-to-buffer copy's stride is shorter than its rows"):]
if not 0 < copy.find("!memory_room(bd.Width") < copy.find("CreateCommittedResource("):
    raise SystemExit("FAILED: a texture-to-buffer copy makes its buffer without asking for the memory")
ops = block(replay, "void op(Queue& q, Pending& p, const nvn_op_hdr* h) {")
for what, begin, late in (("a texture's rows", "case NOP_COPY_T2B:", "late.add(p.value, dst, size)"), ("a report's count", "case NOP_REPORT_COUNTER:", "late.add(p.value, c->addr, 8)")):
    part = ops[ops.index(begin):]
    if late not in part[:part.index("break;")]:
        raise SystemExit(f"FAILED: {what}, written late by the CPU, can be overtaken by a copy of the GPU's (RX_D3D12_GPU_COPIES)")

PROGRAM = r"""
#include "d3d_texels_back.h"
#include <cstdio>
using namespace d3d;
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s (%s)\n", __LINE__, #c, what), 1; } while (0)
uint8_t value(uint64_t image, uint64_t y, uint64_t x) { return uint8_t(1 + (image * 89 + y * 31 + x * 7) % 250); }
/// A copy of `texels` a row, `bytes` each (wide: as held, 0 the same), the game's rows `gap` bytes apart; most: its writes at most
int copy(const char* what, uint32_t texels, uint32_t bytes, uint32_t wide, uint32_t rows, uint32_t images, uint64_t gap, size_t most) {
    TexelRows r;
    r.dst = 0x1000, r.packed = uint64_t(texels) * bytes, r.row = r.packed + gap, r.rows = rows, r.images = images;
    if (wide) r.narrow = bytes, r.wide = wide;
    const uint64_t held = uint64_t(texels) * (wide ? wide : bytes);
    r.pitch = (held + 255) / 256 * 256, r.image = (r.pitch * rows + 511) / 512 * 512;
    std::vector<uint8_t> from((size_t)r.held(), 0xEE);
    for (uint64_t k = 0; k < images; k++)
        for (uint64_t y = 0; y < rows; y++)
            for (uint64_t x = 0; x < texels; x++)
                for (uint64_t b = 0; b < bytes; b++) from[size_t(k * r.image + y * r.pitch + x * (wide ? wide : bytes) + b)] = value(k, y, x * bytes + b);
    NEED(r.span() == (uint64_t(rows) * images - 1) * r.row + r.packed);
    std::vector<uint8_t> game((size_t)r.span() + 2, 0);
    size_t writes = 0;
    bool inside = true;
    texels_back(r, from.data(), [&](uint64_t at, const uint8_t* p, uint64_t n) {
        writes++;
        if (at < r.dst || at + n > r.dst + r.span()) inside = false;
        else memcpy(game.data() + 1 + (at - r.dst), p, (size_t)n);
    });
    NEED(inside && writes && writes <= most);
    NEED(!game.front() && !game.back());
    for (uint64_t i = 0; i < r.span(); i++) {
        const uint64_t row = i / r.row, x = i % r.row;
        const uint8_t want = x < r.packed ? value(row / rows, row % rows, x) : 0;
        NEED(game[size_t(i) + 1] == want);
    }
    return 0;
}
int main() {
    const char* what = "nothing to copy";
    size_t writes = 0;
    texels_back(TexelRows{}, nullptr, [&](uint64_t, const uint8_t*, uint64_t) { writes++; });
    NEED(!writes && !TexelRows{}.span());
    return copy("rows one after another", 100, 4, 0, 33, 1, 0, 1) || copy("rows at Direct3D's own pitch", 64, 4, 0, 5, 1, 0, 1) ||
           copy("the game's stride", 100, 4, 0, 33, 1, 112, 33) || copy("layers, an odd number of rows", 10, 8, 0, 3, 4, 0, 1) ||
           copy("layers at a stride", 10, 8, 0, 3, 4, 48, 12) || copy("RGB8, held as RGBA8", 21, 3, 4, 7, 2, 0, 1) ||
           copy("RGB32F, held as RGBA32F", 9, 12, 16, 6, 1, 20, 6) || copy("a large one, in pieces", 1920, 8, 0, 1080, 1, 0, 16) ||
           copy("one texel", 1, 1, 0, 1, 1, 0, 1) || (puts("ok: each row is where the game asked for it, and nothing else is written"), 0);
}
"""
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "d3d12"), str(src), "-o", str(exe)],
                   check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)

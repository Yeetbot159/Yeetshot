"""A draw that samples the colour target it writes samples a copy of it on the console (gpu/d3d12/d3d_feed_copy.h, d3d_texture.cpp
texture_srv). Direct3D 12 leaves what such a read gives undefined; a Series S's log had four of them a picture, most into the scene, and its
player saw very bright spots (issue 41):
- each draw has a copy of what the ones before it left, made anew only when the target was written since, and the same when a draw's
  tables are taken twice;
- after `most` copies a present the last one serves, and the next present has a new one;
- only a view from the level the draw writes is such a read: not another target, another level, or a target the draw does not write;
- texture_srv asks for the copy before it moves the target out of the state the draw writes it in, and the console's package turns it on.
No GPU, driver or game file:

python -I -B tests/test_d3d12_feedback_copy.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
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
branch = block(block(texture, "bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,"),
               "    if (rt) {\n        if (!known)")
if not 0 < branch.find("feeds_back(draw_colour, rt, level0)") < branch.find("target_level_state(rt, level0, nlevels"):
    sys.exit("d3d_texture.cpp: texture_srv samples a target the draw writes with no copy of it")
if not re.search(r'\{"RX_D3D12_FEEDBACK_COPY", "[1-9]\d*"\}', (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8")):
    sys.exit("modules.h: the console's package makes no such copies")

CPP = r"""
#include "d3d_feed_copy.h"
#include <cstdio>
#include <cstdlib>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct Target {};
struct Colour {
    uint32_t n = 0;
    Target* t[8]{};
    uint32_t level[8]{};
    uint8_t written = 0;
};
int main() {
    // (what flat_srv does with the answer: a copy when it is not the one it has)
    struct { uint64_t at = 0; bool there = false; int copies = 0; } flat;
    FeedCopies feed;
    const auto draw = [&](uint64_t writes, uint64_t present) {
        for (int take = 0; take < 2; take++) {   // (the tables taken twice: the first ended the list)
            const uint64_t v = feed.of(writes, present, 3);
            if (!flat.there || flat.at != v) flat.there = true, flat.at = v, flat.copies++;
        }
        return flat.at;
    };
    CHECK(draw(0, 0) == 0 && flat.copies == 1);
    CHECK(draw(0, 0) == 0 && flat.copies == 1);   // (nothing drawn since)
    CHECK(draw(1, 0) == 1 && draw(2, 0) == 2 && flat.copies == 3);
    CHECK(draw(3, 0) == 2 && draw(9, 0) == 2 && flat.copies == 3);   // (as many as a present has)
    CHECK(draw(10, 1) == 10 && draw(11, 1) == 11 && flat.copies == 5);
    CHECK(draw(11, 2) == 11 && flat.copies == 5);   // (another present, and nothing drawn: the copy it has)
    Target scene, other;
    Colour c;
    CHECK(!feeds_back(c, &scene, 0));   // (a dispatch: no draw's tables)
    c.n = 2, c.t[0] = &scene, c.t[1] = &other, c.level[1] = 1, c.written = 1;
    CHECK(feeds_back(c, &scene, 0) && !feeds_back(c, &scene, 1) && !feeds_back(c, &other, 1));
    c.written = 2;
    CHECK(!feeds_back(c, &scene, 0) && feeds_back(c, &other, 1) && !feeds_back(c, &other, 0));
    std::puts("ok");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp, "t.cpp"), Path(tmp, "t.exe")
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    sys.stdout.write(r.stdout)
    if r.returncode:
        sys.exit("a draw that samples the target it writes has the wrong copy")

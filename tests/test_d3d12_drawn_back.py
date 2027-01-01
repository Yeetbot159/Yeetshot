"""Direct3D 12: the texels of a small texture the GPU drew go into the game's memory, as on Vulkan (gpu/vk/drawn_writeback.h has the rule).

The game draws each chunk of terrain's tile on the GPU and later moves it with a CPU copy of its memory. Direct3D 12 never wrote the tile
there, so the copy was all zero. gpu/d3d12/d3d_drawn_back.h is run here: when a target's drawing begins and ends, as the next tile at its
address is drawn into the same one; what the CPU wrote since stays; and memory takes all of the texels or, where a thread of the game
writes meanwhile, none. What the game moves into that memory later is the texture from then on. Then that what draws, stores or copies into a target tells it. No GPU, driver or game file;
xbox/app/test/test_renderer.cpp looks at the memory.

python -I -B tests/test_d3d12_drawn_back.py [--cxx g++]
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

texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
assert "target_drew(t);" in block(texture, "void target_rendered(Target* t) {"), "a draw does not note its target"
stores = [line for line in texture.splitlines() if "->drawn = true" in line and "e5_bits" in line]
assert len(stores) == 2 and all("target_drew(x)" in line for line in stores), "a shader's store does not note its target"
assert "target_drew(target);" in block(texture, "    void written() {"), "a copy does not note its target"
assert "moved_in(rt->span" in block(texture, "void target_refresh(Target* rt, const nvn_tex* t, const SampleFormat& tf) {"), "no look at what was moved there"
assert "drawn_back_frame();" in block(texture, "void textures_frame(int64_t present) {"), "no present looks at what was drawn"

PROGRAM = r"""
#include "d3d_drawn_back.h"
#include <cstdio>
#include <cstdlib>
using namespace d3d;
using drawn_writeback::When;
#define NEED(c) do { if (!(c)) printf("FAIL line %d: %s\n", __LINE__, #c), std::exit(1); } while (0)
When due(const DrawnSpan& s, uint64_t now) { return drawn_writeback::due(now, s.first, s.last, s.back_for, true, false, 0); }

int main() {
    DrawnSpan s;   // a tile, drawn in one present, several draws
    s.drew(10), s.drew(10);
    NEED(due(s, 11) == When::Wait && due(s, 12) == When::Now);
    s.back_for = s.last;
    NEED(due(s, 13) == When::Never);
    s.drew(40);    // the next tile at its address, into the same target
    NEED(s.first == 40 && due(s, 41) == When::Wait && due(s, 42) == When::Now);
    for (uint64_t k = 41; k < 50; k++) s.drew(k);   // one in use every frame
    NEED(s.first == 40 && due(s, 60) == When::Never);
    DrawnSpan other;   // every other frame: in use too
    for (uint64_t k = 1; k < 50; k += 2) other.drew(k);
    NEED(other.first == 1 && due(other, 60) == When::Never);

    {   // another tile moved into its memory: taken, once
        DrawnSpan t;
        std::vector<uint8_t> mem(64, 5);
        int reads = 0, takes = 0;
        bool touched = false, room = true;
        uint32_t asked = 0;
        const auto look = [&](uint32_t gen) {
            return moved_in(t, gen, mem.size(), [&](uint32_t since) { return asked = since, touched; }, [&](std::vector<uint8_t>& to) { return reads++, to = mem, true; },
                            [&] { return takes += room, room; });
        };
        touched = true;
        NEED(!look(3) && !reads);   // (never written back: its memory says nothing about it)
        t.drew(1), t.mem_hash = drawn_writeback::hash(mem.data(), mem.size()), t.mem_gen = 3;
        NEED(!look(3) && !reads);   // (nothing collected since)
        NEED(!look(4) && reads == 1 && !takes && asked == 3);   // (its own write-back, seen as a write)
        NEED(!look(4) && reads == 1);
        touched = false;
        NEED(!look(5) && reads == 1 && asked == 4);
        touched = true, mem[40] = 6, room = false;
        NEED(!look(6) && t.mem_gen == 5);   // (no room: the next time)
        room = true;
        NEED(look(6) && takes == 1 && !look(6) && !look(7) && takes == 1);
        mem.assign(64, 0);
        NEED(!look(8) && takes == 1);   // (the game's clear before the next tile)
        mem.assign(64, 7);
        NEED(look(9) && takes == 2);
        t.drew(20), mem.assign(64, 8);
        NEED(!look(10) && takes == 2);   // (drawn again: memory is older than it)
    }

    // the levels over the storage, all but what the CPU wrote since
    const uint8_t texels[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    std::vector<uint8_t> to(12, 9);
    put_level(to, 2, texels, 8, {});
    NEED((to == std::vector<uint8_t>{9, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 9}));
    to.assign(12, 9), put_level(to, 2, texels, 8, {{0, 3}, {5, 7}, {9, 20}});
    NEED((to == std::vector<uint8_t>{9, 9, 9, 2, 3, 9, 9, 6, 7, 9, 9, 9}));
    to.assign(12, 9), put_level(to, 8, texels, 8, {{0, 2}});   // (past the storage's end: left off)
    NEED((to == std::vector<uint8_t>{9, 9, 9, 9, 9, 9, 9, 9, 1, 2, 3, 4}));
    put_level(to, 12, texels, 8, {});
    to.assign(20, 9), to.resize(12), put_level(to, 8, texels, 8, {});   // (nor past its end: the room behind it is as it was)
    NEED(to.data()[11] == 4 && to.data()[12] == 9 && to.data()[15] == 9);

    // into memory, in two pieces
    std::vector<uint8_t> was(64, 0), now(64);
    for (int i = 0; i < 64; i++) now[i] = (uint8_t)(i + 1);
    alignas(8) uint8_t first[40]{}, second[24]{};
    uint64_t marked = 0;
    const auto span = [&](uint64_t gpu, uint64_t* there) {
        const uint64_t at = gpu - 0x1000;
        *there = at < 40 ? 40 - at : 64 - at;
        return at < 40 ? first + at : second + (at - 40);
    };
    const auto wrote = [&](const uint8_t*, uint64_t n) { marked += n; };
    NEED(publish(0x1000, was, now, span, wrote) && marked == 64);
    NEED(!std::memcmp(first, now.data(), 40) && !std::memcmp(second, now.data() + 40, 24));
    // a thread of the game wrote a word since it was read: that stays, and nothing else went in
    std::memset(first, 0, 40), std::memset(second, 0, 24), second[9] = 77;
    NEED(!publish(0x1000, was, now, span, wrote));
    for (int i = 0; i < 40; i++) NEED(first[i] == 0);
    for (int i = 0; i < 24; i++) NEED(second[i] == (i == 9 ? 77 : 0));
    // one of its words is the very texels: the game's own write, which stays as the others come out again
    std::memset(first, 0, 40), std::memset(second, 0, 24), second[9] = 77, std::memcpy(first + 8, now.data() + 8, 8);
    NEED(!publish(0x1000, was, now, span, wrote));
    NEED(!std::memcmp(first + 8, now.data() + 8, 8) && first[0] == 0 && first[16] == 0 && second[9] == 77);
    std::memset(first, 0, 40);
    // not mapped to its end: none of it
    second[9] = 0;
    NEED(!publish(0x1000, was, now, [&](uint64_t gpu, uint64_t* there) { return gpu < 0x1028 ? span(gpu, there) : (uint8_t*)nullptr; }, wrote));
    for (int i = 0; i < 40; i++) NEED(first[i] == 0);
    puts("ok: what the GPU drew goes into memory once, whole, and never over the CPU's");
}
"""
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "gpu" / "d3d12"), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)

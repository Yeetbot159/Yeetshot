"""The game's buffer copies and clears on the GPU (RX_D3D12_GPU_COPIES): gpu/d3d12/d3d_buffer_copy.h says which can go there, and
gpu/d3d12/d3d_copy_pools.h which fit beside the shaders' writes. Compiles both headers and checks:
- a copy goes from buffer to buffer, within one buffer through scratch, from memory the GPU has not opened through the upload
  ring, and stays on the CPU where it overlaps itself, is too large, is held in part, or writes what the GPU has not opened;
- what the CPU still has to do late is known until its submit is done, by the bytes it touches, one beside them not;
- a clear's pieces cover it once, each from a whole word of the value on, and no more than the pattern holds;
- a large range is marked in small ones, which go back to guest memory with the submit, and none is marked (the CPU does the copy)
  where it would take the third copies the shaders' writes need, or where part of it has no copy.
No GPU, driver or game file:

python -I -B tests/test_d3d12_buffer_copy.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include "d3d_buffer_copy.h"
#include "d3d_copy_pools.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
using namespace d3d::buffer_copy;
int main() {
    const uint64_t A = 0x10000, B = 0x20000;
    CHECK(way(Held::All, Held::All, false, A, B, 512) == Way::Direct);
    CHECK(way(Held::All, Held::All, true, A, B, 512) == Way::Scratch);
    CHECK(way(Held::None, Held::All, false, A, B, 512) == Way::Snapshot);
    CHECK(way(Held::All, Held::All, true, A, A + 512, 512) == Way::Scratch);    // (side by side)
    CHECK(way(Held::All, Held::All, true, A, A + 511, 512) == Way::Cpu);        // (over its own source, either way round)
    CHECK(way(Held::All, Held::All, true, A + 511, A, 512) == Way::Cpu);
    CHECK(way(Held::Part, Held::All, false, A, B, 512) == Way::Cpu);
    for (const Held to : {Held::None, Held::Part}) CHECK(way(Held::All, to, false, A, B, 512) == Way::Cpu);
    CHECK(way(Held::All, Held::All, false, A, B, 0) == Way::Cpu);
    CHECK(way(Held::All, Held::All, false, 0, 1ull << 32, kMost) == Way::Direct);
    CHECK(way(Held::All, Held::All, false, 0, 1ull << 32, kMost + 1) == Way::Cpu);
    CHECK(way(Held::None, Held::All, false, 0, 1ull << 32, kMostSnapshot) == Way::Snapshot);
    CHECK(way(Held::None, Held::All, false, 0, 1ull << 32, kMostSnapshot + 1) == Way::Cpu);

    Late late;
    late.add(5, 1000, 24), late.add(6, 2000, 4), late.add(6, 3000, 0);
    CHECK(late.size() == 2);
    CHECK(late.over(1023, 1, 4) && late.over(900, 101, 4) && late.over(900, 500, 4) && late.over(1004, 4, 4));
    CHECK(!late.over(1024, 100, 4) && !late.over(900, 100, 4));
    CHECK(late.over(1000, 4, 4) && !late.over(1000, 4, 5));   // (done with its own value, not before)
    CHECK(late.over(2000, 4, 5) && late.size() == 1);
    CHECK(!late.over(2000, 4, 6) && !late.size());

    for (const uint64_t n : {uint64_t(257), uint64_t(260), kPattern - 1, kPattern, kPattern + 1, 3 * kPattern + 7}) {
        const uint64_t have = pattern_bytes(n);
        CHECK(have % 4 == 0 && have <= kPattern);
        uint64_t at = 0;
        pieces(n, have, [&](uint64_t from, uint64_t bytes) {
            CHECK(from == at && from % 4 == 0 && bytes && bytes <= have);
            at += bytes;
        });
        CHECK(at == n);
    }

    constexpr uint64_t P = CopyPools::kPage, LO = 0x7100000000, N = 512 * P;
    std::vector<uint8_t> g(N), c(N);
    {   // (1 MB, far past a small range: back with its submit, not a few MB a present)
        CopyPools s(64 << 20);
        s.add(LO, LO + N, g.data(), c.data(), 0);
        CHECK(s.mark_spare(LO + 64, LO + 64 + (1 << 20), 1));
        for (uint64_t i = 64; i < 64 + (1 << 20); i++) c[i] = 7;
        s.retired(1);
        for (uint64_t i = 0; i < N; i++) CHECK(g[i] == (i >= 64 && i < 64 + (1 << 20) ? 7 : 0));
    }
    std::fill(g.begin(), g.end(), 0), std::fill(c.begin(), c.end(), 0);
    {
        CopyPools s(64 * P);
        s.add(LO, LO + N, g.data(), c.data(), 0);
        CHECK(!s.mark_spare(LO, LO + 33 * P, 1) && s.base_bytes() == 0);
        CHECK(!s.mark_spare(LO + N - P, LO + N + P, 1) && s.base_bytes() == 0);   // (past the pool's end)
        CHECK(s.mark_spare(LO, LO + 32 * P, 1) && s.base_bytes() == 32 * P);
        CHECK(s.mark_spare(LO, LO + 32 * P, 2));                                 // (those it has already)
        CHECK(!s.mark_spare(LO + 32 * P, LO + 33 * P, 2));
        s.mark(LO + 100 * P, LO + 132 * P, 2);                                   // (a shader's: the other half is its)
        CHECK(s.base_bytes() == 64 * P);
    }
    printf("ok\n");
}
"""

with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
    src.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)],
                   check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout, end="")
    if r.returncode or "ok" not in r.stdout:
        raise SystemExit("FAILED")

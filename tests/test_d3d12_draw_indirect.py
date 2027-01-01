#!/usr/bin/env python3
"""The records the GPU reads the game's indirect draws from on Direct3D 12 (gpu/d3d12/d3d_draw_indirect.h), with no device.

The copies draw_args_take records are made here in plain memory, and each record is looked at as the command signature reads it: the base
vertex and instance, the draw's number, then the game's own words. They write no byte twice, which no barrier would order.

    python3 tests/test_d3d12_draw_indirect.py [--cxx g++]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

SRC = r"""
#include "d3d_draw_indirect.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using namespace d3d::indirect;
#define NEED(x) do { if (!(x)) { printf("RED: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void drawn(int max, int stride, bool indexed, uint32_t draws, uint32_t apart) {
    const Plan p = plan(max, stride, indexed);
    NEED(!p.why && p.draws == draws && p.stride == apart);
    const uint32_t words = indexed ? 5 : 4;
    std::vector<uint32_t> game(p.span() / 4, 0xDEAD);
    NEED(p.span() == (uint64_t)(draws - 1) * apart + words * 4);
    for (uint32_t k = 0; k < draws; k++)
        for (uint32_t w = 0; w < words; w++) game[k * apart / 4 + w] = 100 * (k + 1) + w;
    std::vector<uint32_t> records(draws * kWords), times(draws * kWords);
    numbered(records.data(), draws);
    for (uint32_t k = 0; k < draws; k++) {
        Copy c[2];
        copies(p, k, c);
        for (const Copy& x : c) {
            NEED(x.from + x.bytes <= p.span() && x.to + x.bytes <= (uint64_t)draws * kRecordBytes && !(x.to % 4) && !(x.bytes % 4));
            memcpy(records.data() + x.to / 4, game.data() + x.from / 4, x.bytes);
            for (uint64_t w = 0; w < x.bytes / 4; w++) times[x.to / 4 + w]++;
        }
    }
    for (uint32_t k = 0; k < draws; k++) {
        const uint32_t *r = records.data() + k * kWords, *t = times.data() + k * kWords, first = 100 * (k + 1);
        // (indexed: count, instances, first index, base vertex, base instance; not: count, instances, first vertex, base instance)
        NEED(r[0] == first + words - 2 && r[1] == first + words - 1 && r[2] == k);
        for (uint32_t w = 0; w < words; w++) NEED(r[3 + w] == first + w);
        NEED(!t[2]);   // (the numbers go in once, for every call)
        for (uint32_t w = 0; w < kWords; w++) NEED(t[w] <= 1);
    }
}

int main() {
    drawn(1, 16, false, 1, 16), drawn(1, 20, true, 1, 20);
    drawn(7, 16, false, 7, 16), drawn(7, 20, true, 7, 20), drawn(5, 64, false, 5, 64), drawn(5, 32, true, 5, 32);
    drawn(0, 0, false, 1, 16), drawn(3, 0, true, 3, 20), drawn(3, 16, true, 3, 20);   // (as vkCmdDrawIndirect is given them)
    drawn((int)kMostDraws, 20, true, kMostDraws, 20);
    NEED(plan(-1, 16, false).why && plan(1, -16, false).why && plan((int)kMostDraws + 1, 16, false).why && !plan(-1, 16, false).span());
    puts("ok: each indirect draw's record is the game's words, its bases and its number");
}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        src.write_text(SRC, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'gpu/d3d12'}", str(src), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())

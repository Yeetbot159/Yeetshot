"""The look for pools that hold nothing but zeros (gpu/d3d12/d3d_zero_sweep.h, RX_D3D12_RECLAIM_ZERO on the console) ends as soon
as a pool is known not to be one. It read every pool whole every 120 presents, over 500 MB of them, on the thread that presents.
On plain memory:
- a pool of zeros gives every block back, and one with 5 % of other blocks the zero ones;
- one block more than that and it gives none back, and the look ended at that block, not at the pool's end;
- a block with one byte set, its last too, is not a zero one.
And d3d_memory.cpp's sweep asks it. No GPU, driver or game file:

python -I -B tests/test_d3d12_zero_sweep.py [--cxx g++]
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
#include "d3d_zero_sweep.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
int main() {
    constexpr size_t N = 200;
    std::vector<uint8_t> m(N * kZeroBlock);
    std::vector<uint64_t> all, zero;
    for (size_t i = 0; i < N; i++) all.push_back(i * kZeroBlock);
    size_t looked = 0;
    CHECK(mostly_zero(m.data(), all, &zero, &looked) && zero == all && looked == N);
    for (size_t i = 0; i < 10; i++) m[i * kZeroBlock + (i % 2 ? 0 : kZeroBlock - 1)] = 1;   // (5 %: the first or the last byte)
    CHECK(mostly_zero(m.data(), all, &zero, &looked) && zero.size() == N - 10 && zero[0] == 10 * kZeroBlock);
    m[12 * kZeroBlock + 40000] = 1;
    CHECK(!mostly_zero(m.data(), all, &zero, &looked) && looked == 13);
    CHECK(!mostly_zero(m.data(), {}, &zero, &looked) && zero.empty());
    puts("ok");
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o",
                    str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("d3d_zero_sweep.h: " + (r.stdout + r.stderr).strip())
sweep = block((ROOT / "gpu/d3d12/d3d_memory.cpp").read_text(encoding="utf-8"), "void reclaim_zero_sweep(")
if "mostly_zero(" not in sweep:
    raise SystemExit("d3d_memory.cpp: reclaim_zero_sweep reads the pools whole")
print("the look for pools of zeros ends where a pool is known not to be one")

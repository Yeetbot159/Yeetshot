"""Direct3D 12: gpu/d3d12/d3d_code.h keeps a stage's DXIL once however many stages have it (each kept its own copy for the run, on a
console whose memory the game and the GPU share). Compiles the header and checks that equal bytes are one allocation, that setting
one stage leaves the others, that bytes nothing holds are freed, and that threads may do it at once. No GPU, driver or game file:

python -I -B tests/test_d3d12_code.py [--cxx g++]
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
#include "d3d_code.h"
#include <cstdio>
#include <thread>
static std::vector<uint8_t> dxil(int i, size_t n = 20000) {
    std::vector<uint8_t> v(n, (uint8_t)i);
    v.reserve(n * 2);
    v[7] = (uint8_t)(i >> 8);
    return v;
}
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
int main() {
    using d3d::SharedCode;
    SharedCode a, b, c;
    NEED(a.empty() && !a.size() && !a.data() && static_cast<const std::vector<uint8_t>&>(a).empty());
    a.set(dxil(1)), b.set(dxil(1)), c.set(dxil(2));
    NEED(a.data() == b.data() && a.data() != c.data() && a.size() == 20000 && c.data()[0] == 2);
    NEED(static_cast<const std::vector<uint8_t>&>(a) == dxil(1) && static_cast<const std::vector<uint8_t>&>(a).capacity() == 20000);
    NEED(d3d::code_store().bytes() == std::make_pair(uint64_t(40000), uint64_t(20000)));
    const uint8_t* const kept = a.data();   // (a pipeline's description points at it)
    std::vector<SharedCode> stages{std::move(a), c};
    stages.reserve(100);
    b.set(dxil(3));
    NEED(stages[0].data() == kept && kept[0] == 1 && b.data()[0] == 3);
    b.clear(), c.clear(), stages.clear();
    NEED(b.empty() && d3d::code_store().bytes().first == 0);
    b.set({});
    NEED(b.empty());
    for (int i = 0; i < 5000; i++) a.set(dxil(i, 300));   // (each lets the one before go)
    NEED(d3d::code_store().bytes().first == 300 && a.data()[7] == (4999 >> 8));
    std::vector<SharedCode> many[8];
    std::vector<std::thread> threads;
    for (auto& mine : many)
        threads.emplace_back([&mine] {
            for (int i = 0; i < 3000; i++) {
                SharedCode s;
                s.set(dxil(i % 500, 1000));
                if (i % 2) mine.push_back(s);
            }
        });
    for (auto& t : threads) t.join();
    for (auto& mine : many)
        for (size_t i = 0; i < mine.size(); i++) NEED(mine[i].data() == many[0][i % 250].data() && mine[i].data()[0] == (uint8_t)((2 * i + 1) % 500));
    a.clear();
    NEED(d3d::code_store().bytes().first == 250 * 1000);
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix="longshot-d3d12-code-") as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "d3d12"), str(src), "-o", str(exe),
                    "-pthread"], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    if r.returncode:
        raise SystemExit(r.stdout + r.stderr or "failed: %d" % r.returncode)
print("PASS: a stage's DXIL is kept once, freed with the last stage that has it, and never changed under another")

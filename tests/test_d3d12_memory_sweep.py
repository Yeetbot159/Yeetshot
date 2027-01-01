"""The renderer does not walk the process's whole address space while the console says what is in use (gpu/d3d12/d3d_texture.cpp own_count,
console_count): near the limit it did twice a second, and who allocated meanwhile waited, 90 to 190 ms in a Series S's log. Runs both
functions with a stand-in console and a sweep that counts itself:
- the console answers: no sweep, and its count is what is in use;
- it stops answering, or there is none (a PC): the sweep's count is;
- it answers again: the sweep's old count does not stay in the way.
No GPU, driver or game file:

python -I -B tests/test_d3d12_memory_sweep.py [--cxx g++]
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
SRC = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
level = block(SRC, "int hard_limit_level(uint64_t* out_priv_mb = nullptr) {")
if not 0 < level.find("console_count();") < level.find("own_count();"):
    raise SystemExit("hard_limit_level's thread counts the process's own memory before it asks the console")

PROGRAM = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include "d3d_pressure.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
constexpr uint64_t MB = 1 << 20;
MemoryCount memory;
std::atomic<uint64_t (*)()> console_bytes{nullptr};
int sweeps = 0;
uint64_t private_commit_bytes() { return sweeps++, 4990 * MB; }
uint64_t says = 0;
@CODE@
int main() {
    const auto both = [] { console_count(), own_count(); };
    both();   // (a PC: no console)
    CHECK(sweeps == 1 && memory.now() == 4990 * MB);
    console_bytes = [] { return says; };
    says = 4200 * MB;
    for (int i = 0; i < 100; i++) both();
    CHECK(sweeps == 1 && memory.now() == 4200 * MB);
    memory.add(30 * MB), both();   // (what is made is in the next count, and not added to it for good)
    CHECK(sweeps == 1 && memory.now() == 4200 * MB);
    says = 0, both();
    CHECK(sweeps == 2 && memory.now() == 4990 * MB);
    says = 4300 * MB, both();
    CHECK(sweeps == 2 && memory.now() == 4300 * MB);
    puts("ok");
}
"""
code = block(SRC, "void console_count() {") + "\n" + block(SRC, "void own_count() {")
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM.replace("@CODE@", code), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o", str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True, timeout=60)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("the memory counts: " + (r.stdout + r.stderr).strip())
print("the address space is not walked while the console says what is in use")

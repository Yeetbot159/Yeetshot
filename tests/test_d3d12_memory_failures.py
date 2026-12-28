"""A program whose translation runs out of memory is translated again later, and is not kept in the program cache as one that does
not translate (gpu/d3d12/d3d_retry.h, d3d_shader.cpp). A player's Xbox log had six "not translated: std::bad_alloc": they were kept
as failed, so what they draw was missing in every later run, with memory free too. On plain memory:
- std::bad_alloc is known through std::exception, and another error is not taken for it;
- the next try is a second later, then two, four, at most a minute.
And in d3d_shader.cpp every catch notes it, every save asks it, and every look at a failed program may try again. No GPU, driver or
game file:

python -I -B tests/test_d3d12_memory_failures.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

src = (ROOT / "gpu/d3d12/d3d_shader.cpp").read_text(encoding="utf-8")
catches = re.findall(r"catch \(const std::exception& e\) \{\n(.*)\n", src)
if len(catches) < 4 or any("failed_by(p, e);" not in c for c in catches):
    raise SystemExit(f"d3d_shader.cpp: a translation's failure does not note whether memory ran out: {catches}")
looks = re.findall(r".*program_made\(\*p\) && p->failed.*", src)
if looks:
    raise SystemExit(f"d3d_shader.cpp: a program that ran out of memory is never tried again: {looks}")
saves = re.findall(r"^ .*progcache_save\(.*", src, re.M)
if len(saves) != 4 or any("no_memory" not in s and "keep_program" not in s for s in saves):
    raise SystemExit(f"d3d_shader.cpp: a program that ran out of memory is kept in the cache as one that does not translate: {saves}")

PROGRAM = r"""
#include "d3d_retry.h"
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
int main() {
    bool memory = false, other = true;
    try { throw std::bad_alloc(); } catch (const std::exception& e) { memory = out_of_memory(e); }
    try { throw std::runtime_error("std::bad_alloc"); } catch (const std::exception& e) { other = out_of_memory(e); }
    CHECK(memory && !other);
    const int64_t s = 1'000'000'000;
    CHECK(!translate_again(1, 5 * s, 6 * s - 1) && translate_again(1, 5 * s, 6 * s));
    CHECK(!translate_again(3, 0, 4 * s - 1) && translate_again(3, 0, 4 * s));
    CHECK(!translate_again(500, 0, 60 * s - 1) && translate_again(500, 0, 60 * s));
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
        raise SystemExit("d3d_retry.h: " + (r.stdout + r.stderr).strip())
print("a translation that ran out of memory is tried again, and not kept as failed")

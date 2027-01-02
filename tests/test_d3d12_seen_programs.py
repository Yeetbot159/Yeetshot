"""Direct3D 12: where a console keeps no pipelines on its disk, Precompile makes the compute programs its player has met first.

Every console seen so far makes them again at each start: some 4,000 for 14 minutes, and only then the draws' of earlier play. 1,634 of them were
never asked for in one long run, and let go as the memory ran short. gpu/d3d12/d3d_seen_programs.h, run here with its file:
- what is noted is there in the next run, each once, also after an end in the middle of a write;
- a damaged file starts again, and one that can't be written changes nothing else.
And in the source: the unseen ones are made after the draws' pipelines, within the same memory, and only where the disk keeps none.

python -I -B tests/test_d3d12_seen_programs.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
D3D = Path(__file__).resolve().parents[1] / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def source(name):
    return re.sub(r"//[^\n]*", "", (D3D / name).read_text(encoding="utf-8"))


TEST = r'''
#include "d3d_seen_programs.h"
#include <cstdlib>
using d3d::SeenPrograms;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static long size_of(const std::string& at) { FILE* f = fopen(at.c_str(), "rb"); NEED(f); fseek(f, 0, SEEK_END); const long n = ftell(f); fclose(f); return n; }
int main(int, char** argv) {
    const std::string at = argv[1];
    { SeenPrograms s; s.open(at, false); s.saw(5); NEED(s.has(5) && !fopen(at.c_str(), "rb")); }   // (Precompile only reads)
    { SeenPrograms s; s.open(at, true); s.saw(7), s.saw(8), s.saw(7), s.saw(0); NEED(s.size() == 2 && !s.enough()); }
    NEED(size_of(at) == 24);
    { FILE* f = fopen(at.c_str(), "ab"); NEED(f); fwrite("abc", 1, 3, f); fclose(f); }   // (the app ended in a write)
    { SeenPrograms s; s.open(at, true); NEED(s.has(7) && s.has(8) && s.size() == 2); s.saw(9), s.saw(8); }
    { SeenPrograms s; s.open(at, true); NEED(s.has(9) && s.size() == 3); for (uint64_t i = 100; i < 200; i++) s.saw(i); NEED(s.enough()); }
    NEED(size_of(at) == 8 * 104);
    { FILE* f = fopen(at.c_str(), "wb"); NEED(f); fwrite("not this file at all", 1, 20, f); fclose(f); }
    { SeenPrograms s; s.open(at, true); NEED(!s.size()); s.saw(3); }
    { SeenPrograms s; s.open(at, false); NEED(s.size() == 1 && s.has(3)); }
    { SeenPrograms s; s.open(at + "/no/such", true); s.saw(4); NEED(s.has(4)); }
    return 0;
}
'''
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-misleading-indentation", "-I", str(D3D), str(t / "t.cpp"), "-o", str(t / "t.exe")], check=True)
    r = subprocess.run([str(t / "t.exe"), str(t / "seen.bin")], capture_output=True, text=True)
    need(r.returncode == 0, r.stdout.strip() or f"ended with {r.returncode}")

draw = source("d3d_draw.cpp")
need("dispatch_seen(p.key)" in block(draw, "Pipe* compute_pipeline(const Program& p, bool* fresh)"), "play notes no program it dispatches")
pipes = block(source("d3d_prepare.cpp"), "PrepareEnd prepare_pipelines(const std::vector<PreparedProgram>& programs, PrepareFollow& follow, std::vector<PreparedProgram>* unseen)")
need(re.search(r"!saved && unseen && seen\.enough\(\)", pipes), "a console that keeps pipelines on its disk leaves some for later")
need("follow.from_mb" in pipes, "the unseen ones may take their memory twice")
need("follow.pipelines += n->made" in pipes, "the second pass forgets how many the first made")
api = block(source("d3d_prepare_api.cpp"), "int prepare(const LongshotPrepareAsk& ask, PrepareFollow& follow)")
need(api.index("prepare_pipelines(programs, follow, &unseen)") < api.index("prepare_draws(") < api.index("prepare_pipelines(unseen, follow, nullptr)"),
     "the draws the player has met wait for programs never met")
need("!follow.memory_short" in api, "the unseen ones are made with the memory full")
print("PASS: the compute programs met in play are made first, then the draws, then the rest")

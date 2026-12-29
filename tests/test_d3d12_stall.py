"""What the renderer says when the picture stands still (gpu/d3d12/d3d_stall.h). A run on an Xbox Series S stood still for over a
minute in the first scene after the opening movie, and its log had no word of what the renderer waited for (issue 29):
- a wait is told after 5, 20 and 60 s, once each, with what it is for and its program, and not once it ended;
- a wait that ends in time is never told, and its place is taken again, by many threads at once;
- a table that is full tells what it holds and loses no place;
- the GPU stands still only when work sent to it is not reached, look after look: not while it is idle, goes on, or work is still
  on its way to it;
- the replay waits for no pipeline without end: every wait for one goes through pipe_wait, whose answer is asked.
No GPU, driver or game file:

python -I -B tests/test_d3d12_stall.py [--cxx g++]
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

PROGRAM = r"""
#include "d3d_stall.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); fflush(stdout); _Exit(1); } } while (0)
using namespace d3d;
WaitTable d3d::waits;
std::string told;
void ticks(int n) {
    for (int i = 0; i < n; i++)
        waits.tick([](const char* what, uint64_t key, uint32_t s) {
            told += std::string(what) + ":" + std::to_string(key) + ":" + std::to_string(s) + " ";
        });
}
int main() {
    {
        const Waiting a("pipeline", 7);
        ticks(4);
        CHECK(told.empty());
        const Waiting b("gpu");
        ticks(2);
        CHECK(told == "pipeline:7:5 ");
        ticks(100);
        CHECK(told == "pipeline:7:5 gpu:0:5 pipeline:7:20 gpu:0:20 pipeline:7:60 gpu:0:60 ");
    }
    told.clear();
    ticks(100);
    CHECK(told.empty());
    std::vector<std::thread> t;
    for (int i = 0; i < 8; i++)
        t.emplace_back([] { for (int n = 0; n < 200000; n++) Waiting w("short", 1); });
    for (auto& x : t) x.join();
    int at[WaitTable::kMost + 2];
    for (int& i : at) i = waits.begin("full", 2);
    CHECK(at[WaitTable::kMost - 1] >= 0 && at[WaitTable::kMost] == -1 && at[WaitTable::kMost + 1] == -1);
    for (int i : at) waits.end(i);
    ticks(10);
    CHECK(told.empty());

    GpuStill g;
    CHECK(g.look(10, 10, true) == 0 && g.look(10, 10, true) == 0);   // (idle)
    CHECK(g.look(10, 12, false) == 0 && g.look(10, 12, false) == 0); // (the work is still on its way)
    CHECK(g.look(10, 12, true) == 1 && g.look(10, 13, true) == 2);
    CHECK(g.look(11, 13, true) == 0 && g.look(11, 13, true) == 1);   // (it went on)
    CHECK(g.look(~0ull, 13, true) == 0 && g.look(~0ull, 13, true) == 0);   // (the device is gone)
    puts("ok");
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-pthread", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o",
                    str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True, timeout=60)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("what the renderer says when the picture stands still: " + (r.stdout + r.stderr).strip())

draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
if re.search(r"\bjob_wait\(", draw):
    raise SystemExit("d3d_draw.cpp waits for a pipeline without end (job_wait)")
unasked = [n for n, line in enumerate(draw.splitlines(), 1) if re.match(r"\s*(?:if \([^()]*\) )?pipe_wait\(", line)]
if unasked:
    raise SystemExit(f"d3d_draw.cpp does not ask whether the pipeline it waited for is made: lines {unasked}")
modules = (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8")
for switch in ("RX_D3D12_PIPE_WAIT_S", "RX_D3D12_STALL_S"):
    if not re.search(rf'\{{"{switch}", "[1-9]\d*"\}}', modules):
        raise SystemExit(f"the console's profile does not set {switch}")
print("a picture that stands still says what it waits for, and no pipeline is waited for without end")

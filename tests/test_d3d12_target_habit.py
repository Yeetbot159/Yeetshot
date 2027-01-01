"""Direct3D 12: a draw into a target the renderer makes again for every frame does not hold the picture for its pipeline.

d3d_target_habit.h whole, and target_habit and target_rendered (gpu/d3d12/d3d_texture.cpp), stage_writes_memory, targets_persistent and may_leave_out
(d3d_draw.cpp) cut out and run here:
- a target drawn into anew in 30 frames, one after another or every other one, is one of every frame; one drawn once, now and then, or at
  another place or size is not, and one that stopped for a while starts again;
- a draw into one of every frame may be left out while its pipeline is made: in two logs the picture stood still 539 and 689 times, up to
  8 s each (issues 41 and 42). One over the whole target, one into a target drawn once, and one that writes memory are waited for;
- RX_D3D12_TARGET_HABIT=0 and RX_D3D12_PIPE_SKIP=0 have the waits back;
- in the source: every pipeline a plain draw waits for is asked first whether the draw may be left out, that of a draw that samples its
  own depth too, which never was.
No GPU, driver or game file:

python -I -B tests/test_d3d12_target_habit.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
draw = (D3D / "d3d_draw.cpp").read_text(encoding="utf-8")
texture = (D3D / "d3d_texture.cpp").read_text(encoding="utf-8")
waits = re.findall(r"^.*!pipe_wait\(\*(\w+)\).*$", draw, re.M)
asked = re.findall(r"^.*skippable\(\) \|\| !pipe_wait\(\*(\w+)\).*$", draw, re.M)
if sorted(waits) != sorted(asked) or sorted(asked) != ["pipe", "ro", "sp"]:
    raise SystemExit(f"FAIL: a draw waits for a pipeline without asking whether it may be left out: waits {waits}, asked {asked}")

TEST = r'''
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>
#include "d3d_target_habit.h"
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef unsigned UINT;
namespace d3d {
struct Written { bool is_written = false; };
struct Info { bool stores_global_memory = false; std::vector<Written> storage_buffers_descriptors, image_buffer_descriptors, image_descriptors; };
struct Stage { Info info; };
struct Program { std::vector<Stage> stages, mesh_cs; };
struct nvn_texdesc { int width = 0, height = 0, format = 0, samples = 1; };
struct Target {
    uint64_t gpu = 0;
    nvn_texdesc d;
    uint32_t levels = 1;
    int64_t first_present = -1;
    bool habit = false;
    uint64_t used_present = 0, written_present = 0, writes = 0;
};
struct DrawTargets { UINT nrt = 0; Target* ct[8]{}; Target* ds = nullptr; };
uint64_t targets_now = 0;
int64_t present = 0;
const char* wait_cause = nullptr;
uint32_t target_slices(const nvn_texdesc&) { return 1; }
int env_int(const char* n, int d) { const char* const v = getenv(n); return v ? atoi(v) : d; }
void target_drew(Target*) {}   // (its write-back into the game's memory: test_d3d12_drawn_back.py)
void frame_info(int64_t* p, int64_t*, int*, int*) { if (p) *p = present; }
@CUT@
}  // namespace d3d
using namespace d3d;

/// A target made now, drawn into: whether a draw into it may be left out
bool made_and_left(uint64_t at, int w, bool part, bool writes = false) {
    Target t;
    t.gpu = at, t.d.width = w, t.d.height = 720, t.d.format = 0x25;
    t.habit = target_habit(t);   // (no draw wrote it yet: the first one asks too)
    DrawTargets g;
    g.nrt = 1, g.ct[0] = &t;
    Program p;
    p.stages.resize(2);
    p.stages[1].info.stores_global_memory = writes;
    return may_leave_out(g, p, part);
}

int main(int argc, char**) {
    if (argc > 1) {   // (a switch has the waits back)
        for (present = 0; present < 200; present++) NEED(!made_and_left(0x1000, 1280, true));
        return puts("ok"), 0;
    }
    {
        TargetHabits h;
        for (int i = 0; i < 29; i++) NEED(!h.made(1, i));
        NEED(h.made(1, 29) && h.made(1, 29) && h.made(1, 31) && !h.made(2, 31));
        NEED(!h.made(1, 40) && !h.made(1, 41));   // (it stopped: from the start)
        for (int i = 0; i < 100; i++) NEED(!h.made(3, 1000 + i * 5));   // (now and then)
        for (int i = 0; i < 100; i++) NEED(!h.made(4, 2000));   // (often in one picture)
        for (int i = 0; i < 40; i++) NEED(h.made(5, 3000 + i * 2) == (i >= 29));   // (every other one)
        for (uint64_t k = 0; k < 100000; k++) {
            h.made(100 + k, 5000 + (int64_t)k / 50);
            NEED(h.size() <= TargetHabits::kMost);
        }
        NEED(!h.made(5, 0));   // (the count began again)
    }
    for (present = 0; present < 100; present++) {
        const bool every = present >= 29;
        NEED(made_and_left(0x1000, 1280, true) == every);
        if (!every) NEED(std::string(wait_cause).find("nothing in it") != std::string::npos);
        NEED(!made_and_left(0x1000, 1280, false) && std::string(wait_cause).find("whole target") != std::string::npos);
        NEED(!made_and_left(0x1000, 1280, true, true) && std::string(wait_cause).find("writes memory") != std::string::npos);
    }
    NEED(!made_and_left(0x1000, 640, true) && !made_and_left(0x2000, 1280, true));   // (another size, another place)
    present += 60;
    NEED(!made_and_left(0x1000, 1280, true));   // (another place's own: loaded again)
    Target kept;
    kept.gpu = 0x3000;
    target_rendered(&kept);
    DrawTargets g;
    g.ds = &kept;
    NEED(!may_leave_out(g, {}, true));
    present++;
    NEED(may_leave_out(g, {}, true) && may_leave_out(g, {}, false));   // (it holds an earlier frame's picture)
    NEED(!draws_a_part(3) && !draws_a_part(6) && draws_a_part(7));
    puts("ok");
}
'''
CUT = [block(texture, "bool target_habit(const Target& t) {"), block(texture, "void target_rendered(Target* t) {"), block(draw, "bool stage_writes_memory(const Stage& st) {"),
       block(draw, "bool targets_persistent(const DrawTargets& g, bool part) {"), block(draw, "bool may_leave_out(const DrawTargets& g, const Program& p, bool part) {")]
TEST = TEST.replace("#include <memory>", "#include <memory>\n#include <string>").replace("@CUT@", "\n".join(CUT))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    for args, env in (([], {}), (["0"], {"RX_D3D12_TARGET_HABIT": "0"}), (["0"], {"RX_D3D12_PIPE_SKIP": "0"})):
        r = subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=60, env={**os.environ, **env})
        if r.returncode or "ok" not in r.stdout:
            raise SystemExit(f"FAIL: {env}: " + r.stdout + r.stderr)
print("PASS: a draw into a target of every frame is left out while its pipeline is made, and what is drawn once is waited for")

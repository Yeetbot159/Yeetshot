"""Direct3D 12: the breadcrumbs name what the GPU stopped in, and the program that hung it is left out at the next start.

The Xbox's driver has no DRED breadcrumbs (DXGI_ERROR_UNSUPPORTED), so a lost device said only "hung" (issues 26 to 29).
gpu/d3d12/d3d_crumbs.h decides from the two numbers the GPU writes:
- the oldest operation begun and not finished is the one; those begun after it are told as well, those never reached are not;
- with draws that are not numbered before it, nothing is blamed, only told;
- numbers that make no sense blame nothing; they may go round past 2^32;
- a pipeline is blamed when the driver went with it after a while, and the GPU had nothing left to do;
- a pipeline that is only slow is tried in a second run before it is left out, and forgiven once it is made;
- one pipeline is blamed for a lost device, the first that came back, and none is called endless once the device is gone;
- a run that ended with no word and no lost device is told by what the GPU did last: an operation it stood in for a second is left out,
  one it was only in is not, and the programs it ran for the first time are named with how far it came with them;
- the file holds one build's programs: another build's are passed over, and so is a line that is none.
And the recorder numbers every draw and dispatch, the renderer's own passes are not taken for the program they run in the middle
of, and the console has both switches on. No GPU, driver or game file:

python -I -B tests/test_d3d12_crumbs.py [--cxx g++]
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
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def source(name):
    return re.sub(r"//[^\n]*", "", (D3D / name).read_text(encoding="utf-8"))


rec = source("d3d_recorder.cpp")
for call in ("DrawInstanced", "DrawIndexedInstanced", "Dispatch", "ExecuteIndirect"):
    m = re.search(rf"void STDMETHODCALLTYPE {call}\(.*?\n    \}}", rec, re.S)
    need(m and re.search(rf"crumb_put\(.*crumb_begin\(l, crumb\), l->{call}\(.*\), crumb_end\(l, crumb\)", m[0], re.S),
         f"the recorder does not number {call}")
draw = source("d3d_draw.cpp")
for fn in ("static bool dispatch_one(const State& s, uint64_t indirect = 0)",
           "static bool draw_one(const State& s, const Attachment color[8], const Attachment& depth, const DrawArgs& a)",
           "static bool mesh_one(const State& s, const Attachment color[8], const Attachment& depth, const MeshArgs& m)"):
    body = block(draw, fn)
    need("program_hung(p->key)" in body and "const CrumbFor crumb(" in body, f"{fn}: no name for its operations, or not left out")
    need(body.index("program_hung(p->key)") < body.index("cmd()"), f"{fn}: left out after its work began")
lines = draw.splitlines()
for i, line in enumerate(lines):   # (a pass of the renderer's own, in the middle of a program's: its own name)
    if "->Dispatch(gx, gy, 1)" in line or "->Dispatch(a.groups[0]" in line:
        need("CrumbFor crumb(" in lines[i - 1], f"a pass of the renderer's own has no name of its own: {line.strip()}")
diag = source("d3d_diag.cpp")
need("crumbs_report()" in block(diag, "void dred_report()"), "a lost device does not report the breadcrumbs")
modules = (ROOT / "xbox" / "app" / "modules.h").read_text(encoding="utf-8")
for switch in ("RX_D3D12_CRUMBS", "RX_D3D12_SKIP_HUNG"):
    need(f'{{"{switch}", "1"}}' in modules, f"{switch} is not on on the console")

need('{"RX_D3D12_LEAVE_OUT", "78ccf14779ec3efb,abccf81b45c5eb50"}' in modules, "each new build gives the console's driver the shaders it never makes once more")
need('{"RX_D3D12_COMPUTE_MOST_KB", "216"}' in modules, "the console gives its driver compute shaders of any size")
make = draw[draw.index("std::unique_ptr<Pipe> compute_pipe_make("):]
need(make.index("program_endless(key)") < make.index("job_push("), "a shader known to stop the driver is given to it")
need(make.index("compute_too_large(") < make.index("job_push("), "a compute shader the driver stops in is given to it")

crumbs = source("d3d_crumbs.cpp")
known = block(crumbs, "bool program_endless(uint64_t key)")
need("known.holds(key)" in known and "read_keys(getenv(\"RX_D3D12_LEAVE_OUT\"))" in crumbs, "RX_D3D12_LEAVE_OUT leaves nothing out")
make = block(crumbs, "void crumbs_make(bool lost_last)")
need(re.search(r"if \(before\.key && hung\.add\(before\.key\)\) write_programs\(kHungFile, hung\)", make) and "before.stuck()" in make,
     "a program the GPU stood in as the game ended with no word is not left out")
need(make.index("if (!skip_hung) return;") < make.index("hung.add(before.key)"), "RX_D3D12_SKIP_HUNG=0 still leaves it out")
keep = block(crumbs, "void crumbs_keep()")
need(keep.rindex("lock_guard") < keep.index("fopen(") and "fflush(f)" in keep and re.search(r"\n    \}\n    if \(!f && ", keep),
     "the replay waits for the diary's file, or what is written stays in the process")
need("crumbs_keep()" in source("d3d_stall.cpp") and '"d3d12_gpu_last.txt"' in crumbs and
     '"d3d12_gpu_last.txt"' in (ROOT / "xbox" / "app" / "launcher.cpp").read_text(encoding="utf-8"), "nothing keeps or reads the GPU's diary")
need("pipeline_blamed(killers.size())" in block(crumbs, "void pipeline_lost(uint64_t key, int64_t ns, uint64_t shaders)"),
     "every pipeline being made as the device went is left out, not only the one that took it")
need("if (!device_there()) return;" in block(crumbs, "void endless_add(uint64_t key, const char* how)"),
     "a pipeline a lost device never finishes is left out for good")
need("slow.drop(key)" in block(crumbs, "void endless_drop(uint64_t key)"), "a slow pipeline that was made is held against it")
need("slow" not in block(crumbs, "void pipeline_lost(uint64_t key, int64_t ns, uint64_t shaders)"), "one that takes the device with it gets another try")
lost = block(crumbs, "void pipeline_lost(uint64_t key, int64_t ns, uint64_t shaders)")
need(re.search(r"!pressure_blames\(.*stopped\.add\(shaders\)", lost), "a shader is kept out of every build for a driver that stopped as the memory ran out")
need('"driver:" + dev.driver' in crumbs and "endless().driver)" in lost, "the shaders a driver stopped in are not known by that driver")
need("shaders_stopped(" in block(draw, "static bool stage_makes(const Program& p, const Stage& st) {"), "Precompile's compute stages are made without asking")
for make, asks, gives in (("std::unique_ptr<Pipe> compute_pipe_make(", "shaders_stopped(", "job_push("),
                          ("Pipe* graphics_pipeline_keyed(", "shaders_stopped(", "job_push("),
                          ("JobRef pipeline_ahead(", "stage_makes(", "job_push("),
                          ("MadeAhead stage_ahead(", "stage_makes(", "warm_make("),
                          ("MadeAhead draw_ahead(", "shaders_stopped(", "warm_make(")):
    part = draw[draw.index(make):]
    need(part.index(asks) < part.index(gives), make + ") gives the driver a shader it stopped in, in another build")

TEST = r'''
#include "d3d_crumbs.h"
#include <cstdlib>
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static uint32_t put(CrumbRing& r, uint64_t key) { Crumb c; c.key = key; return r.put(c); }
int main() {
    CrumbRing none;
    NEED(put(none, 1) == 0 && !none.sane(0, 0) && !none.stopped(0, 0).known);
    CrumbRing r(8);
    NEED(!r.stopped(0, 0).known);
    for (uint64_t k = 10; k < 16; k++) NEED(put(r, k) == k - 9);          // 1..6
    auto s = r.stopped(4, 2);                                            // (3 and 4 begun, 2 done; 5 and 6 not reached)
    NEED(s.known && s.in.size() == 2 && s.culprit() && s.culprit()->key == 12 && s.in[1].key == 13);
    s = r.stopped(1, 0);
    NEED(s.known && s.culprit() && s.culprit()->key == 10);              // (the very first)
    s = r.stopped(2, 2);                                                 // (all it began is done: a copy, a clear)
    NEED(s.known && s.in.empty() && !s.loose && !s.culprit());
    NEED(!r.stopped(7, 2).known && !r.stopped(2, 3).known && !r.stopped(~0u, 0).known && !r.stopped(~0u, ~0u).known);
    r.pass(), r.pass();
    NEED(put(r, 77) == 7);
    s = r.stopped(7, 6);                                                 // (two draws with no number before it: told, not blamed)
    NEED(s.known && s.loose == 2 && s.in.size() == 1 && !s.culprit());
    s = r.stopped(6, 6);
    NEED(s.known && s.loose == 2 && s.in.empty());
    s = r.stopped(7, 5);                                                 // (6 stopped; the draws come after it)
    NEED(s.culprit() && s.culprit()->key == 15 && s.in.size() == 2);
    r.pass();
    s = r.stopped(7, 7);
    NEED(s.known && s.loose == 1 && !s.culprit());                       // (the draw after the last)
    for (uint64_t k = 20; k < 30; k++) put(r, k);                        // (8..17: the oldest gone)
    NEED(!r.stopped(9, 8).known && r.stopped(11, 10).culprit() && r.stopped(11, 10).culprit()->key == 23);

    CrumbRing w(8, ~0u - 1);
    NEED(put(w, 1) == ~0u && put(w, 2) == 1 && put(w, 3) == 2);          // (round, 0 passed over)
    s = w.stopped(1, ~0u);
    NEED(s.known && s.in.size() == 1 && s.culprit() && s.culprit()->key == 2);

    {   // (a run is one SlowPrograms: what it leaves in the file, the next one reads)
        using Say = SlowPrograms::Say;
        const std::string b = "build", other = "newer";
        SlowPrograms first;
        NEED(first.add(7) == Say::again && first.add(7) == Say::nothing);   // (two pipelines of one program: one run)
        NEED(first.add(8) == Say::again && first.drop(8) && !first.drop(8));
        SlowPrograms second;
        second.read(first.text(b), b);
        NEED(second.add(8) == Say::again && second.add(7) == Say::leave_out);
        NEED(second.text(b).find("7\n") != std::string::npos && second.drop(7) && second.drop(8) && second.text(b).empty());
        SlowPrograms unseen, third;   // (a run that does not come to it forgets nothing)
        unseen.read(first.text(b), b), third.read(unseen.text(b), b);
        NEED(third.add(7) == Say::leave_out);
        SlowPrograms updated;
        updated.read(first.text(b), other);
        NEED(updated.add(7) == Say::again);
    }
    {   // (what the next start reads of a run that ended with no word)
        GpuDiary d;
        NEED(!d.look(0, 0));
        d.used(0, "a pass", 1), d.used(5, "a dispatch", 0);              // (the renderer's own; one with no number)
        d.used(0x11, "a dispatch", 2), d.used(0x11, "a dispatch", 3), d.used(0x22, "a mesh draw", 4), d.used(0x11, "a dispatch", 5);
        d.used(0x33, "a dispatch", 6);
        NEED(d.look(4, 3) && d.stood() == 0);
        std::string t = d.text("v4", "10:28:47", 0x22, "a mesh draw of program 22", 6);
        NEED(t.rfind("build v4\nat 10:28:47\nstill 0\n", 0) == 0 && t.find("began 4 done 3 recorded 6\nin a mesh draw of program 22\n") != std::string::npos);
        NEED(t.find("first a dispatch of program 0000000000000011: operation 2, finished\n") != std::string::npos);   // (once, its first)
        NEED(t.find("program 0000000000000022: operation 4, begun and not finished\n") != std::string::npos);
        NEED(t.find("program 0000000000000033: operation 6, not begun\n") != std::string::npos);
        NEED(t.find("operation 3") == std::string::npos && t.find("operation 5") == std::string::npos && t.find("a pass") == std::string::npos);
        NEED(!GpuDiary::read(t, "v4").stuck());                          // (it was only in it)
        for (int i = 1; i <= GpuDiary::kStuck; i++) NEED(d.look(4, 3) && d.stood() == i);
        t = d.text("v4", "10:28:48", 0x22, "x", 6) + "\n\n\n";
        NEED(GpuDiary::read(t, "v4").stuck() && GpuDiary::read(t, "v4").key == 0x22);
        NEED(!GpuDiary::read(t, "v5").stuck() && !GpuDiary::read("", "v4").stuck() && !GpuDiary::read("build v4\nat x\n", "v4").stuck());
        NEED(d.look(4, 4) && d.stood() == 0 && !d.look(4, 4));           // (done with it; idle: nothing to write)
        for (int i = 0; i < 700; i++) d.look(5, 4);
        NEED(!d.look(5, 4));                                             // (a minute of it is enough)
        for (uint64_t k = 0; k < 40; k++) d.used(0x1000 + k, "a dispatch", 10 + (uint32_t)k);
        t = d.text(std::string(60, 'b'), "10:28:49", 0x1027, std::string(300, 'i'), 60);
        NEED(t.find("program 0000000000001027") != std::string::npos && t.find("program 000000000000101f") == std::string::npos && t.size() < GpuDiary::kBytes);
    }
    HungPrograms h;
    const std::string b = HungPrograms::build_word("v4.0.46 (source 12)");
    NEED(b.find(' ') == std::string::npos && HungPrograms::build_word(nullptr) == "unknown");
    h.read(HungPrograms::line(b, 0xabcull) + HungPrograms::line("another", 0xdefull) + "\nno line\n" + b + " zzz\n" + b, b);
    NEED(h.size() == 1 && h.holds(0xabc) && !h.holds(0xdef));
    NEED(!h.add(0) && !h.add(0xabc) && h.add(0x685adb41edc19de7ull));
    HungPrograms again;
    again.read(h.text(b), b);
    NEED(again.size() == 2 && again.holds(0xabc) && again.holds(0x685adb41edc19de7ull));
    HungPrograms known;                                                  // (RX_D3D12_LEAVE_OUT)
    known.read_keys(nullptr), known.read_keys(""), known.read_keys(" ,;- 0 ");
    NEED(known.size() == 0 && !known.holds(0));
    known.read_keys("78ccf14779ec3efb, 685ADB41EDC19DE7;78ccf14779ec3efb");
    NEED(known.size() == 2 && known.holds(0x78ccf14779ec3efbull) && known.holds(0x685adb41edc19de7ull));
    // (d3d12_stopped_shaders.txt: the shader's bytes and the driver, whatever the build)
    const char one[] = "a shader", other[] = "a shaper";
    const uint64_t mark = shaders_mark(one, 8);
    NEED(mark && mark == shaders_mark(one, 8) && mark != shaders_mark(other, 8) && mark != shaders_mark(one, 7));
    NEED(shaders_mark(one, 4, one + 4, 4) != mark && shaders_mark(one, 4, one + 4, 4) != shaders_mark(one, 5, one + 5, 3));
    HungPrograms stopped, later, updated;
    const std::string driver = HungPrograms::build_word("driver:10.0.26100.9691");
    NEED(stopped.add(mark));
    later.read(stopped.text(driver), driver), updated.read(stopped.text(driver), HungPrograms::build_word("driver:10.0.26100.9999"));
    NEED(later.holds(mark) && updated.size() == 0);
    for (uint64_t k = 1; k < 100; k++) again.add(k);
    NEED(again.size() == HungPrograms::kMost);

    // (a player's two logs: all the GPU was given was done, and the driver went 38 s into the same pipeline)
    constexpr int64_t S = 1'000'000'000;
    CrumbRing g(8);
    for (uint64_t k = 1; k < 7; k++) put(g, k);
    NEED(stopped_in_pipeline(true, true, 38 * S, g.stopped(4, 4)));
    NEED(!stopped_in_pipeline(false, true, 38 * S, g.stopped(4, 4)));    // (gone before it began)
    NEED(!stopped_in_pipeline(true, false, 38 * S, g.stopped(4, 4)));    // (refused, the device still there)
    NEED(!stopped_in_pipeline(true, true, S, g.stopped(4, 4)));          // (made while the device went)
    NEED(!stopped_in_pipeline(true, true, 38 * S, g.stopped(5, 4)));     // (a dispatch hung)
    NEED(!stopped_in_pipeline(true, true, 38 * S, g.stopped(9, 4)));     // (the numbers make no sense)
    g.pass();
    NEED(!stopped_in_pipeline(true, true, 8 * S, g.stopped(6, 6)) && stopped_in_pipeline(true, true, 38 * S, g.stopped(6, 6)));
    NEED(stopped_in_pipeline(true, true, 19008 * (S / 1000), g.stopped(6, 6)));   // (78ccf147's, in the first run that lost it)
    NEED(pipeline_blamed(0) && !pipeline_blamed(1));                     // (three were being made: the first back, and no other)
    // (the console's limit against the sizes and times of the players' logs)
    for (uint64_t fine : {15816, 19476, 33064, 64276, 89348, 95576, 101664, 215724}) NEED(!compute_too_large(fine, 216));
    for (uint64_t bad : {225560, 282884, 308020}) NEED(compute_too_large(bad, 216) && !compute_too_large(bad, 0));   // (stopped it)
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)
print("PASS: the breadcrumbs name what the GPU stopped in, and only that is left out")

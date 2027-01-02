"""Direct3D 12: an indirect dispatch or mesh draw does not run with group counts a left-out dispatch was to write.

While its pipeline is made, a dispatch is left out. The indirect work after it took its counts from memory nothing had written:
any number at all, which the GPU runs until its driver gives it up as hung (issue 21, a Series S in Kokiri Forest: 127 dispatches
left out, then 12 indirect ones, then 0x887A0006). gpu/d3d12/d3d_unwritten.h keeps what the left-out dispatches were to write:
- arguments there are not used, until a dispatch that ran writes them, or 120 presents passed;
- arguments beside them are, and a part written stops only that part;
- the list stays short, whatever is left out;
- whatever leaves the dispatch out: its pipeline being made, but as well a program that does not translate or ran out of memory, a
  pipeline the driver refused, no room in the rings, or its own counts left unwritten (a chain of them).
And the console waits for a dispatch's pipeline, so that none is left out there. No GPU, driver or game file:

python -I -B tests/test_d3d12_unwritten_args.py [--cxx g++]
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


draw = (D3D / "d3d_draw.cpp").read_text(encoding="utf-8")
code = re.sub(r"//[^\n]*", "", draw)
dispatch = block(code, "static bool dispatch_one(const State& s, uint64_t indirect = 0)")
mesh = block(code, "static bool mesh_one(const State& s, const Attachment color[8], const Attachment& depth, const MeshArgs& m)")
need(re.search(r"unwritten\.holds\(indirect, 12,", dispatch),
     "an indirect dispatch runs with whatever its counts hold after the dispatch that writes them was left out")
need(re.search(r"unwritten\.holds\(m\.indirect, 8,", mesh),
     "an indirect mesh draw runs with whatever its count holds after the dispatch that writes it was left out")
pending = [m.start() for m in re.finditer(r"left_pending\([^;]*kWorkLeftDispatch\)", dispatch)]
need(len(pending) == 3, f"{len(pending)} places leave a dispatch out for now, not the 3 this check knows")
# (every way out says what was to be written, by a guard over the whole function; the ones that leave nothing unwritten say so)
guard = re.search(r"struct LeftOut \{.*?\n\};", code, re.S)
need(guard, "a dispatch left out for any other reason than its pipeline being made does not say what it was to write")
at = dispatch.index("LeftOut gone{s}")
need(at < dispatch.index("program_for("), "the guard starts after the program is asked for")
need("program_for(s, true, no_types, &gone.p)" in dispatch, "a program that does not translate does not say what it was to write")
settled = [r.strip() for r in re.findall(r"[^;{}]*;", dispatch) if "gone.settled" in r or "gone.p = nullptr" in r]
need(len(settled) == 4, f"{len(settled)} ways out leave nothing unwritten, not the 4 (two stand-ins, an empty grid, a dispatch that ran)")
for why in ("the Anti-aliasing row is Off", "the upscale stand-in", "an empty grid"):
    way = [r for r in dispatch.splitlines() if why in r]
    need(way and "gone.settled()" in way[0], f"'{why}' counts as a dispatch left out")
need(dispatch.rindex("gone.settled()") > dispatch.index("ExecuteIndirect("), "a dispatch counts as run before it is recorded")
need(dispatch.index("args_written(s, *p)") > dispatch.index("ExecuteIndirect("), "a dispatch that ran does not say what it wrote")
shader = re.sub(r"//[^\n]*", "", (D3D / "d3d_shader.cpp").read_text(encoding="utf-8"))
asked = block(shader, "const Program* program_for(const State& s, bool compute, const uint8_t color_types[8], const Program** failed)")
need(asked.count("return nullptr;") == 3, "a program_for that finds a failed program returns without naming it")
modules = (ROOT / "xbox" / "app" / "modules.h").read_text(encoding="utf-8")
need('{"RX_D3D12_COMPUTE_WAIT", "1"}' in modules, "the console leaves dispatches out while their pipelines are made")

GUARD = r"""
#include <cstdio>
struct State {};
struct Program { int n; };
int said;
void args_unwritten(const State&, const Program& p) { said += p.n; }
void light_left_out(const State&, const Program&) {}   // (test_d3d12_light_whole.py)
@GUARD@
bool one(const Program* p, int how) {
    State s;
    LeftOut gone{s};
    gone.p = p;
    if (how == 0) return false;                       // (left out)
    if (how == 1) return gone.settled(), true;        // (stood in for)
    return true;
}
int main() {
    const Program p{5};
    one(nullptr, 0);
    if (said) return printf("no program, yet something is unwritten\n"), 1;
    one(&p, 1);
    if (said) return printf("a dispatch that ran is unwritten\n"), 1;
    one(&p, 0);
    return said == 5 ? 0 : (printf("a dispatch left out says nothing\n"), 1);
}
"""
PROGRAM = r"""
#include <cstdio>
#include "d3d_unwritten.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
int main() {
    d3d::Unwritten u;
    NEED(u.empty() && !u.holds(0x1000, 12, 1));
    u.left(0x1000, 0x2000, 1);
    NEED(u.holds(0x1000, 12, 1) && u.holds(0x1ff8, 12, 1) && u.holds(0xff8, 12, 1));   // (partly in it is enough)
    NEED(!u.holds(0xff4, 12, 1) && !u.holds(0x2000, 12, 1));
    u.written(0x1400, 0x1500);   // (a part written: the rest is not)
    NEED(!u.holds(0x1400, 12, 2) && !u.holds(0x14f4, 12, 2) && u.holds(0x13f4, 12, 2) && u.holds(0x1500, 12, 2));
    u.written(0x0, 0x10000);
    NEED(u.empty() && !u.holds(0x1000, 12, 2));
    u.left(0x1000, 0x2000, 10);
    u.left(0x1000, 0x2000, 100);   // (left out again: from then on)
    NEED(u.holds(0x1000, 12, 220));
    NEED(!u.holds(0x1000, 12, 221) && u.empty());   // (120 presents: whatever holds there stopped being this frame's)
    u.left(0x1000, 0x1000, 1);
    NEED(u.empty());     // (nothing)
    for (uint64_t i = 0; i < 100000; i++) u.left(i * 0x100, i * 0x100 + 0x80, 300);
    NEED(u.size() <= 1024 && u.holds(99999 * 0x100, 12, 300));   // (the last ones kept)
    return printf("the header ok\n"), 0;
}
"""
need((D3D / "d3d_unwritten.h").is_file(), "nothing keeps what the left-out dispatches were to write")
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(D3D), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    need(r.returncode == 0, r.stdout + r.stderr)
    src.write_text(GUARD.replace("@GUARD@", guard.group(0)), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    need(r.returncode == 0, r.stdout + r.stderr)
print("d3d12 unwritten arguments: ok")

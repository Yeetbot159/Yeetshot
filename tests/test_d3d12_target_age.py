"""Direct3D 12: near the console's memory limit the render targets nothing needs any more go sooner.

A Series S held up to 174 MB of targets another had replaced at their address (shadow maps whose size changes with the light) and up
to 165 MB of those the game had finalized, until the last 150 MB before its limit; from 400 MB before it pipelines are made one at a time.
gpu/d3d12/d3d_target_age.h, run here, and in gpu/d3d12/d3d_texture.cpp:
- a replaced target goes after 8 presents on the console, 4 near the limit, and after 60 on a PC, as before;
- at the soft level the finalized ones unused for 180 presents go, those not finalized stay, and none is let go twice or while it is
  bound. No GPU, driver or game file:

python -I -B tests/test_d3d12_target_age.py [--cxx g++]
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


TEST = r'''
#include <algorithm>
#include <cstdint>
@KEEP@
#include "d3d_target_age.h"
using namespace d3d;
static_assert(pressure_pool_keep(0, 96 << 20) == 96 << 20 && pressure_pool_keep(1, 96 << 20) == 16 << 20 && pressure_pool_keep(1, 8 << 20) == 8 << 20);
static_assert(replaced_unused(false, 0, 0) == 60 && replaced_unused(true, 0, 0) == 8);
static_assert(replaced_unused(false, 5024, 0) == 8 && replaced_unused(false, 5024, 1) == 4 && replaced_unused(true, 5024, 3) == 4);
static_assert(released_soft(0) == 0 && released_soft(1) == 180 && released_soft(2) == 0 && released_soft(3) == 0);
static_assert(released_console(0, 0) == 0 && released_console(5024, 0) == 600 && released_console(5024, 1) == 0 && released_console(5024, 2) == 0);
int main() {}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / "a.cpp"
    pressure = (D3D / "d3d_pressure.h").read_text(encoding="utf-8")
    keep = "constexpr uint64_t kPoolPressedMb = 32;\n" + block(pressure, "inline uint64_t pressure_pool_keep(int level, uint64_t most) {").replace("inline", "constexpr", 1)
    src.write_text(TEST.replace("@KEEP@", keep), encoding="utf-8")
    head = (D3D / "d3d_target_age.h").read_text(encoding="utf-8").replace("inline uint64_t", "constexpr uint64_t")
    (Path(d) / "d3d_target_age.h").write_text(head, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-Wall", "-fsyntax-only", str(src)], check=True)

tex = re.sub(r"//[^\n]*", "", (D3D / "d3d_texture.cpp").read_text(encoding="utf-8"))
dead = block(tex, "void targets_dead(uint64_t now, uint64_t done, const uint64_t signaled_at[64])")
need(re.search(r"kept_for = replaced_unused\([^;]*memory_limit_mb\(\), memory_level\(\)\)", dead) and "now - y->used_present >= kept_for" in dead,
     "a replaced target is kept as long near the limit as with room")
need("single || x->size >= y->size" in dead, "fully overwritten multi-mip/array targets are not reclaimed")
need("pool_trim(pressure_pool_keep(hlevel, pool_most()), pressure_pool_presents(hlevel, kPoolPresents));" in tex, "idle render-target pool is not trimmed at soft memory pressure")
press = block(tex, "void targets_pressure(int64_t present)")
soft = press[press.index("const uint64_t soft = released_soft(hlevel);"):]
pick = soft.index("if (soft && fin_idle && now >= (uint64_t)x->released_present + soft")
need("!target_bound(x.get())" in soft[pick:pick + 160] and "gone.push_back(x.get());" in soft[pick:pick + 220], "a bound target is let go, or none is")
need(pick < soft.index("continue;", pick) < soft.index("idle.push_back(x.get())"), "a target is let go twice")
need("released_console(memory_limit_mb(), hlevel)" in soft and "if (console_idle && fin_idle && now >= (uint64_t)x->released_present + console_idle && !target_bound(x.get()))" in soft,
     "finalized idle targets on memory-limited consoles are not reclaimed at level 0")
need(soft.index("for (Target* y : gone)") < soft.index("if (over && !idle.empty())"), "those picked are not let go")
print("PASS: near the console's memory limit the render targets nothing needs any more go sooner")

"""Near the console's memory limit a render target finds room where a texture does not (gpu/d3d12/d3d_texture.cpp memory_room,
d3d_pressure.h). A Series S's picture was black for minutes while the game went on: at 4,925 MB of 5,024, with a pipeline being made,
some 160,000 targets of 4 MB were refused (issue 41). The renderer's own memory_room, with a made-up count of the memory:
- a target goes halfway into the 96 MB left for the shader being made, a texture stays under all of them and the targets' 32 MB;
- with nothing being made a target goes up to the limit itself, never past it;
- a texture never takes the targets' 32 MB, however little is asked for (it took them all: they were held back only past them);
- a refusal is noted, so that textures unused for long go, an eighth of them at a time.
No GPU, driver or game file:

python -I -B tests/test_d3d12_target_room.py [--cxx g++]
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

texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
frame = block(texture, "void textures_frame(int64_t present) {")
if not "pressure_textures_go(tex_bytes, room_refused)" in frame or "room_refused = false;" not in frame:
    sys.exit("d3d_texture.cpp: textures_frame lets no texture go where something was refused")

CPP = r"""
#include "d3d_pressure.h"
#include <cstdio>
#include <cstdlib>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static MemoryCount memory;
static struct { bool lost = false; } dev;
static uint64_t in_use = 0, limit_now = 5024;
static int making = 1, given = 0;
static uint64_t hard_limit_mb() { return limit_now; }
static int hard_limit_level() { return pressure_level(in_use, limit_now); }
static int jobs_running() { return making; }
static void pool_trim(uint64_t) {}
static int64_t work_clock() { static int64_t t = 1; return t += 1'000'000'000; }
static void own_count() { memory.count(MemoryCount::kOwn, [] { return in_use << 20; }); }
static void console_count() { memory.count(MemoryCount::kConsole, [] { return in_use << 20; }); }
static bool warm_give() { given++; return false; }
template <class... A> static void logf(const char*, A...) {}
static bool room_refused = false;
MEMORY_ROOM
static bool room(uint64_t used, uint64_t mb, bool target) {
    in_use = used, own_count(), console_count();
    return memory_room(mb << 20, "a thing", target);
}
int main() {
    // (what the log shows: 4 MB at 4,925 to 4,971 MB, one pipeline being made)
    CHECK(room(4925, 4, true) && room(4941, 4, true) && room(4971, 4, true));
    CHECK(!room_refused);
    CHECK(!room(4925, 4, false) && room_refused);
    room_refused = false;
    CHECK(room(4890, 4, false) && !room(4894, 4, false));
    // (the rest stays the compiler's)
    CHECK(!room(4973, 4, true) && given > 0 && room_refused);
    room_refused = false, making = 0;
    CHECK(room(5019, 4, true) && !room(5022, 4, true) && room_refused);
    CHECK(room(4988, 4, false) && !room(4989, 4, false));
    limit_now = 0;
    CHECK(room(9000, 400, true) && room(9000, 400, false));
    CHECK(pressure_textures_go(400, true) == 50 && pressure_textures_go(400, false) == 0 && pressure_textures_go(0, true) == 0);
    CHECK(pressure_room_mb(40, 1, true) == 40 && pressure_room_mb(40, 1, false) == 40);   // (a limit too small to share out)
    std::puts("ok");
}
"""
CPP = CPP.replace("MEMORY_ROOM", block(texture, "bool memory_room(uint64_t bytes, const char* what, bool target) {").replace(
    "bool target)", "bool target = false)", 1))
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp, "t.cpp"), Path(tmp, "t.exe")
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Wno-format-security", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe),
                    "-pthread"], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    sys.stdout.write(r.stdout)
    if r.returncode:
        sys.exit("a render target near the memory limit is not given the room it has")

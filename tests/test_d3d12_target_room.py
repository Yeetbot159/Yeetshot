"""Near the console's memory limit a render target finds room where a texture does not (gpu/d3d12/d3d_texture.cpp memory_room,
d3d_pressure.h). A Series S's picture was black for minutes while the game went on: at 4,925 MB of 5,024, with a pipeline being made,
some 160,000 targets of 4 MB were refused (issue 41). The renderer's own memory_room, with a made-up count of the memory:
- a target goes halfway into the 96 MB left for the shader being made, a texture stays under all of them and the targets' 32 MB;
- with nothing being made a target goes up to the limit itself, never past it;
- a texture never takes the targets' 32 MB, however little is asked for (it took them all: they were held back only past them);
- the process's own memory, 50 ms to count, is not counted on the replay's thread where the console gives its count: 1,000 refusals
  count it no time, and it is asked of the counting thread only when it alone is in the way (issue 59);
- a texture there was no room for is not tried again at each draw, but after 100 ms;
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
tex_make_body = block(texture, "Tex* tex_make(")
if "if (hr == E_OUTOFMEMORY) no_room.refused(t->gpu, storage_end, work_clock()), slot.reset();" not in tex_make_body:
    sys.exit("d3d_texture.cpp: tex_make leaves a dead slot or retries at once after CreateCommittedResource E_OUTOFMEMORY")

CPP = r"""
#include "d3d_pressure.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static MemoryCount memory;
static struct { bool lost = false; } dev;
static uint64_t in_use = 0, limit_now = 5024;
static int making = 1, given = 0;
static uint64_t hard_limit_mb() { return limit_now; }
static int hard_limit_level() { return pressure_level(in_use, limit_now); }
static int jobs_running() { return making; }
static uint64_t pool_most() { return 0; }
static void pool_trim(uint64_t) {}
static int64_t work_clock() { static int64_t t = 1; return t += 1'000'000'000; }
static int own_counts = 0;
static bool console_says = true;
static std::atomic<bool> own_wanted{false};
static void own_count() { own_counts++, memory.count(MemoryCount::kOwn, [] { return in_use << 20; }); }
static void console_count() { memory.count(MemoryCount::kConsole, [] { return console_says ? in_use << 20 : 0; }); }
static bool warm_give() { given++; return false; }
template <class... A> static void logf(const char*, A...) {}
static bool room_refused = false;
MEMORY_ROOM
static bool room(uint64_t used, uint64_t mb, bool target) {
    in_use = used, own_count(), console_count();
    return memory_room(mb << 20, "a thing", target);
}
TEXTURE
int main() {
    // (what the log shows: 4 MB at 4,925 to 4,971 MB, one pipeline being made)
    CHECK(room(4925, 4, true) && room(4941, 4, true) && room(4971, 4, true));
    CHECK(!room_refused);
    CHECK(!room(4925, 4, false) && room_refused);
    room_refused = false;
    CHECK(room(4890, 4, false) && !room(4894, 4, false));
    // (the rest stays the compiler's)
    CHECK(!room(4961, 16, true) && given > 0 && room_refused);
    // (but for one of the picture's size: 4.0 MB at 5,022 and 5,039 MB in another log, with the console's own end at 5,120)
    room_refused = false;
    CHECK(room(5022, 4, true) && room(5039, 4, true) && !room_refused && !room(5053, 4, true) && room_refused);
    room_refused = false, making = 0;
    CHECK(room(5007, 16, true) && !room(5009, 16, true) && room_refused);
    CHECK(room(5051, 4, true) && !room(5053, 4, true));
    CHECK(room(4988, 4, false) && !room(4989, 4, false));
    limit_now = 0;
    CHECK(room(9000, 400, true) && room(9000, 400, false));
    CHECK(pressure_textures_go(400, true) == 50 && pressure_textures_go(400, false) == 0 && pressure_textures_go(0, true) == 0);
    CHECK(pressure_room_mb(40, 1, true) == 40 && pressure_room_mb(40, 1, false) == 40);   // (a limit too small to share out)
    // (own_count: 50 ms each. Not here while the console says, and it is over; not either when what was made since the last own count
    // is all in the way, but then the thread is asked. Where the console says nothing, here)
    limit_now = 5024, own_counts = 0;
    CHECK(!room(5080, 1, false) && own_counts == 1);
    for (int i = 0; i < 1000; i++) CHECK(!memory_room(1 << 20, "a thing"));
    CHECK(own_counts == 1 && !own_wanted);
    in_use = 4900, own_count(), console_count(), memory.add(60ull << 20), console_count(), own_counts = 0;
    CHECK(!memory_room(40ull << 20, "a thing") && own_counts == 0 && own_wanted);
    in_use = 4900, own_count();
    CHECK(memory_room(40ull << 20, "a thing"));
    console_says = false, own_wanted = false;
    CHECK(room(4900, 1, false));
    memory.add(300ull << 20), own_counts = 0;
    CHECK(memory_room(1 << 20, "a thing") && own_counts == 1 && !own_wanted);
    // a texture: one try each 100 ms, whatever number of draws samples it; a larger one at its address waits with it, others do not
    nvn_tex a{0x1000, {4096}}, b{0x9000, {4096}}, larger{0x1000, {8192}}, smaller{0x1000, {64}};
    fits_now = false, tex_ns = 1;
    for (int i = 0; i < 1000; i++) CHECK(!tex(a) && !tex(larger));
    CHECK(sizes_asked == 1);
    CHECK(!tex(b) && !tex(smaller) && sizes_asked == 3);
    tex_ns += NoRoom::kWaitNs, fits_now = true;
    CHECK(tex(a) && tex(b) && tex(larger) && sizes_asked == 6);
    std::puts("ok");
}
"""
CPP = CPP.replace("MEMORY_ROOM", block(texture, "bool memory_room(uint64_t bytes, const char* what, bool target) {").replace(
    "bool target)", "bool target = false)", 1))
# (tex_make's start and its refusal, in a function that has nothing else of it)
make = block(texture, "Tex* tex_make(")
start, refusal = make[:make.index("    x->d = t->d")], block(make, 'if (takes != ~0ull && !memory_room(takes, "a sampled texture") && !stand_in(x, rd, takes, whole, (uint32_t)bw, (uint32_t)bh)) {')
CPP = CPP.replace("TEXTURE", '''
struct nvn_tex { uint64_t gpu; struct { uint64_t size; } L; };
struct SampleFormat {};
struct Tex { int made = 0; };
static bool fits_now = true;
static int sizes_asked = 0;
static int64_t tex_ns = 1;
static bool tex_room(uint64_t) { return sizes_asked++, fits_now; }
''' + start.replace("work_clock()", "tex_ns").replace("bool whole = false", "bool = false").replace("SampleFormat& f,", "SampleFormat&,") + '''    const uint64_t takes = 4096;
    ''' + refusal.replace("work_clock()", "tex_ns").replace('memory_room(takes, "a sampled texture") && !stand_in(x, rd, takes, whole, (uint32_t)bw, (uint32_t)bh)', "tex_room(takes)") + '''
    x->made = 1;
    return x;
}
static bool tex(const nvn_tex& t) {
    std::unique_ptr<Tex> slot;
    Tex* const x = tex_make(&t, {}, slot);
    CHECK(x == slot.get());
    return x && x->made;
}
''')
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp, "t.cpp"), Path(tmp, "t.exe")
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Wno-format-security", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe),
                    "-pthread"], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    sys.stdout.write(r.stdout)
    if r.returncode:
        sys.exit("a render target near the memory limit is not given the room it has")

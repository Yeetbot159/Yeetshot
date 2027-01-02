"""Near the console's memory limit the targets a game makes anew for every picture are still made (gpu/d3d12/d3d_texture.cpp memory_room,
pool_put, pool_take, pool_trim; d3d_pressure.h MemoryCount). A Series S's picture went black for 0.2 to 0.4 s, again and again, with the
map and the hearts still there. With less than 150 MB left the targets of the last picture were let go and made again, and each one
made counted as more memory until the next count, while none let go was taken off: 303,855 targets, most of 0.1 MB, were refused in one
session with 4,948 MB in use all along. The renderer's own functions, with a made-up system under them:
- the targets of 400 pictures in a row are made with nothing counted in between, and the count is never under what is in use;
- the most in use stays under the limit, and what the pool keeps within its 32 MB and 3 pictures;
- what is let go while a count runs stays counted until it ends, and no count falls under what it last said;
- a target of up to 1 MB may take the limit's last MB while a pipeline is made, a larger one may not.
No GPU, driver or game file:

python -I -B tests/test_d3d12_target_churn.py [--cxx g++]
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
# (what a present does with the pool: textures_frame's line, and nothing in targets_pressure that empties it)
frame = next(x for x in block(texture, "void textures_frame(int64_t present) {").splitlines() if "pool_trim(" in x)
if "pool.clear()" in block(texture, "void targets_pressure(int64_t present) {"):
    sys.exit("d3d_texture.cpp: targets_pressure empties the pool at every present")

CPP = r"""
#include "d3d_pressure.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <thread>
#include <vector>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
constexpr uint64_t MB = 1 << 20;
// the system: what is really in use
static uint64_t in_use = 0, most_in_use = 0;
struct Res {
    uint64_t bytes;
    explicit Res(uint64_t n) : bytes(n) { in_use += n, most_in_use = std::max(most_in_use, in_use); }
    ~Res() { in_use -= bytes; }
};
struct Ref {
    Res* p = nullptr;
    Ref() = default;
    Ref(const Ref&) = delete;
    ~Ref() { reset(); }
    void reset() { delete p, p = nullptr; }
    explicit operator bool() const { return p; }
};
struct D3D12_RESOURCE_DESC { uint64_t size = 0; };
using DXGI_FORMAT = int;
struct Target { D3D12_RESOURCE_DESC asked; DXGI_FORMAT format = 1; Ref res; std::vector<int> level_states; uint64_t bytes = 0; bool castable = false, uav = false; };
struct Pooled { D3D12_RESOURCE_DESC asked; DXGI_FORMAT format = 0; Ref res; std::vector<int> level_states; uint64_t bytes = 0, pooled_at = 0; bool castable = false, uav = false; };
struct Ints { uint64_t kept_at = 0; };
static std::vector<std::unique_ptr<Pooled>> pool;
static std::vector<std::unique_ptr<Ints>> ints_pool;
constexpr size_t kIntsKept = 8;
constexpr uint64_t kPoolPresents = 60;
static uint64_t pool_bytes = 0, targets_now = 0;
static int64_t st_pool_taken = 0;
static bool same_ask(const D3D12_RESOURCE_DESC& x, const D3D12_RESOURCE_DESC& y) { return x.size == y.size; }
static uint64_t pool_most() { return 256 * MB; }
static struct { bool lost = false; } dev;
static MemoryCount memory;
static uint64_t hard_limit_mb() { return 5024; }
static int hard_limit_level() { return pressure_level(memory.now() >> 20, hard_limit_mb()); }
[[maybe_unused]] static int memory_level() { return hard_limit_level(); }
static int making = 1;
static int jobs_running() { return making; }
static int64_t work_clock() { return 1; }   // (no time goes by: what is refused stays refused)
static std::atomic<bool> own_wanted{false};
static void own_count() { memory.count(MemoryCount::kOwn, [] { return in_use; }); }
static void console_count() { memory.count(MemoryCount::kConsole, [] { return in_use; }); }
static bool warm_give() { return false; }
template <class... A> static void logf(const char*, A...) {}
static bool room_refused = false;
POOL
ROOM
static void present() {
    targets_now++;
    [[maybe_unused]] const int hlevel = hard_limit_level();
FRAME
}
static std::unique_ptr<Target> make(uint64_t bytes) {
    auto x = std::make_unique<Target>();
    x->asked.size = bytes;
    if (pool_take(x->asked, x->format, *x)) return x;
    if (!memory_room(bytes, "a render target", true)) return nullptr;
    x->res.p = new Res(bytes), x->bytes = bytes;
    return x;
}
int main() {
    // the game's own 4,920 MB, then a picture's nine targets made at each present and those of two before let go; one of another size
    // each time (the scene's resolution moves), so that the pool has none for it
    for (const int busy : {0, 1}) {
        making = busy;
        in_use = 4920 * MB, most_in_use = in_use;
        own_count(), console_count();
        std::deque<std::vector<std::unique_ptr<Target>>> pictures;
        long refused = 0;
        for (int f = 0; f < 400; f++) {
            pictures.emplace_back();
            for (const uint64_t n : {64 * 1024 + (uint64_t)(f % 50) * 65536, 2 * MB, 2 * MB, MB, MB, MB / 2, MB / 4, MB / 8, MB / 16}) {
                auto t = make(n);
                if (!t) refused++;
                else pictures.back().push_back(std::move(t));
                CHECK(memory.now() >= in_use);   // (never less than there is)
            }
            if (pictures.size() > 2) {
                for (auto& t : pictures.front()) pool_put(*t);
                pictures.pop_front();
            }
            present();
            CHECK(pool_bytes <= kPoolPressedMb * MB);
            for (const auto& x : pool) CHECK(x->pooled_at + kPoolPressedPresents > targets_now);
        }
        if (refused) std::printf("%ld of 3600 targets refused (%s)\n", refused, busy ? "a pipeline being made" : "none being made");
        CHECK(!refused);
        CHECK(most_in_use <= 5024 * MB);
        pictures.clear(), pool.clear(), pool_bytes = 0;
        in_use = 0;
    }
    // a count that runs as something is let go: it may have seen it, so it stays until the next one
    MemoryCount m;
    m.count(MemoryCount::kOwn, [] { return 1000 * MB; });
    m.add(50 * MB);
    m.count(MemoryCount::kOwn, [&] { m.gone(50 * MB); return 1050 * MB; });
    CHECK(m.now() == 1050 * MB);
    m.gone(500 * MB);
    CHECK(m.now() == 1050 * MB);   // (made before that count: it is the count's to say)
    m.add(30 * MB), m.gone(10 * MB);
    CHECK(m.now() == 1070 * MB);
    m.count(MemoryCount::kOwn, [&] { m.add(5 * MB), m.gone(5 * MB), m.add(7 * MB); return 1070 * MB; });
    CHECK(m.now() == 1077 * MB);
    std::vector<std::thread> many;
    for (int i = 0; i < 4; i++) many.emplace_back([&] { for (int n = 0; n < 20000; n++) m.add(3), m.gone(3); });
    for (int n = 0; n < 2000; n++) {
        m.count(MemoryCount::kOwn, [] { return 1000 * MB; });
        CHECK(m.now() >= 1000 * MB && m.now() < 1001 * MB);
    }
    for (auto& t : many) t.join();
    m.count(MemoryCount::kOwn, [] { return 1000 * MB; });
    CHECK(m.now() == 1000 * MB);
    // the last MB while a pipeline is made
    making = 1, in_use = 4985 * MB, own_count(), console_count();
    CHECK(memory_room(MB / 8, "a render target", true) && memory_room(MB, "a render target", true) && memory_room(4 * MB, "a render target", true));
    CHECK(!memory_room(16 * MB, "a render target", true));
    CHECK(!memory_room(MB / 8, "a copy", false));
    in_use = 5056 * MB, own_count(), console_count();
    CHECK(!memory_room(MB / 8, "a render target", true));
    std::puts("a picture's targets are made near the limit, and what is let go counts as let go");
}
"""
cut = lambda head: block(texture, head)
trim = cut("void pool_trim(uint64_t most")
CPP = (CPP.replace("POOL", "static void pool_gone(uint64_t bytes) { memory.gone(bytes); }\n" + trim + "\n" + cut("void pool_put(Target& y) {") + "\n"
                   + cut("bool pool_take(const D3D12_RESOURCE_DESC& asked, DXGI_FORMAT format, Target& x) {"))
       .replace("ROOM", cut("bool memory_room(uint64_t bytes, const char* what, bool target) {"))
       .replace("FRAME", frame))
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp, "t.cpp"), Path(tmp, "t.exe")
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-format-security", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe),
                    "-pthread"], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    sys.stdout.write(r.stdout)
    if r.returncode:
        sys.exit("a picture's render targets are refused near the memory limit")

"""Direct3D 12: the compute pipelines that took the driver long are made ahead at the next start, once each.

A Series S took 16 to 23 s for each of a few culling programs, at every start, with the picture standing still (issue 30).
gpu/d3d12/d3d_warm.h, run here with threads:
- one that is made is handed over, one being made is waited for (its thread hurried first), never made a second time beside it;
- one the game asks for before its turn is the game's to make, and the idle lane passes it over;
- one the driver refused is the game's to make; what is not on the list costs nothing;
- only what took one second to a minute and a half is worth it;
- when memory is short, those the game has not asked for go, but for the slow ones, and it makes them itself then;
- at the limit itself the slow ones go too (issue 38: the console's driver gave up in an allocation at 5,067 of 5,120 MB).
- those too large to be made again there stay, all but at the console's own end (issues 83 and 90: 8,281 and 9,739 let go, some 14 KB each, and
  1,700 waited for the 80 to 200 MB one takes to make: 13 million draws left out);
- near the memory limit the game's own are not held up behind the one being made (d3d_jobs.cpp as it is, with its workers).
And where it is used: the console alone has it on, a shader kept is good for one driver and one translator, only the game's root
signature counts, and a lost device clears the list. No GPU, driver or game file:

python -I -B tests/test_d3d12_warm.py [--cxx g++]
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


store = re.sub(r"//[^\n]*", "", (D3D / "d3d_pipestore.cpp").read_text(encoding="utf-8"))
begin = block(store, "size_t warm_open(ID3D12RootSignature* compute, ID3D12RootSignature* graphics)")
need('env_int("RX_D3D12_WARM_COMPUTE", 0)' in begin, "on where nothing asked for it")
need("store_stamp() ^ translator_stamp()" in begin, "a shader of another driver's or translator's run is made ahead")
nxt = block(store, "void warm_next()")
need("memory_level() > 0" in nxt and nxt.index("memory_level() > 0") < nxt.index("warm_make("), "made ahead near the memory limit")
need("remove(slow_path().c_str())" in block(store, "MadeAhead warm_make(size_t i, bool* later)"), "a start that lost the device making them does it again at the next")
for fn in ("bool warm_take(const PipeKey& key, ID3D12RootSignature* root, Ref<ID3D12PipelineState>& out)",
           "void warm_add(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d, int64_t ns)",
           "void warm_add(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, int64_t ns)"):
    need(re.search(r"warm_root(_graphics)?\.load\(std::memory_order_acquire\) != (root|d\.pRootSignature)", block(store, fn)), f"{fn}: any root signature")
need("pipe_key(d) == key" in block(store, "HRESULT record_make(const PipeKey& key, const std::vector<uint8_t>& r, Ref<ID3D12PipelineState>& out)"),
     "a graphics pipeline made from a record is not checked to be the one it is taken for")
texture = (D3D / "d3d_texture.cpp").read_text(encoding="utf-8")
watch = block(texture, "int hard_limit_level(uint64_t* out_priv_mb = nullptr)")
need("warm_drop(false);" in watch, "none are let go when memory is short")
room = block(texture, "bool memory_room(uint64_t bytes, const char* what, bool target)")
need("pressure_large_go(mb, hard_limit_mb())) warm_drop_large();" in watch, "the large ones never go, or go too early")
need(len(re.findall(r"warm\.end\(key, [^;]*warm_slow\(ns\), warm_large\(", store)) == 3, "a large one is not told apart")
need(re.search(r"target && i < 2 && !memory\.fits\(bytes, limit\) && warm_give\(\)", room), "a render target is refused while pipelines nothing draws with stay")
need(">= 3 || jobs_starved()) warm_drop(true);" in watch, "the slow ones are kept at the limit itself, or while a large one that is drawn with waits")
modules = (ROOT / "xbox" / "app" / "modules.h").read_text(encoding="utf-8")
need('{"RX_D3D12_WARM_COMPUTE", "1"}' in modules, "the console does not make them ahead")

TEST = r'''
#include "d3d_warm.h"
#include "d3d_pressure.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <vector>
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using Table = WarmTable<int, std::hash<int>, const int*>;
int main() {
    static int things[64], lane;
    const auto none = [](void*) { NEED(!"hurried"); };
    {
        Table t;
        NEED(!t.take(1, none) && !t.begin(1, &lane));
        for (int k = 1; k <= 4; k++) t.add(k);
        NEED(!t.take(9, none));
        NEED(t.begin(1, &lane) && !t.begin(1, &lane));
        t.end(1, &things[1], true);
        NEED(t.take(1, none) == &things[1] && t.take(1, none) == &things[1]);   // (two programs of the same shader)
        NEED(!t.take(2, none) && !t.begin(2, &lane) && !t.take(2, none));       // (the game's before its turn)
        NEED(t.begin(3, &lane));
        t.end(3, nullptr, false);                                                      // (refused)
        NEED(!t.take(3, none));
        NEED(t.begin(4, &lane));
        std::atomic<int> hurried{0};
        std::atomic<bool> ended{false};
        std::thread w([&] {
            while (!hurried) std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            ended = true;
            t.end(4, &things[4], true);
        });
        const auto got = t.take(4, [&](void* th) { NEED(th == &lane); hurried++; });
        NEED(got == &things[4] && ended && hurried == 1);
        w.join();
    }
    {   // (memory is short: 1 is slow, 2 the game has, 3 was refused, 4 is being made; 5 and 6 go, once)
        Table t;
        for (int k = 1; k <= 6; k++) NEED(t.begin_new(k, &lane) && !t.begin_new(k, &lane));
        t.end(1, &things[1], true), t.end(2, &things[2], false), t.end(3, nullptr, false), t.end(5, &things[5], false), t.end(6, &things[6], false);
        NEED(t.take(2, none) == &things[2]);
        std::vector<const int*> gone;
        const auto let_go = [&](const int* p) { gone.push_back(p); };
        NEED(t.drop(let_go) == 2 && gone.size() == 2 && gone[0] != gone[1] && gone[0] >= &things[5] && gone[1] >= &things[5]);
        NEED(t.drop(let_go) == 0 && gone.size() == 2);
        NEED(t.take(1, none) == &things[1] && t.take(2, none) == &things[2] && !t.take(5, none) && !t.begin_new(6, &lane));
        t.end(4, &things[4], false);
        NEED(t.drop(let_go) == 1 && gone[2] == &things[4]);
    }
    {   // (at the limit itself: 1 is slow and the game has it, 2 slow, 3 quick, 4 slow and refused)
        Table t;
        for (int k = 1; k <= 4; k++) NEED(t.begin_new(k, &lane));
        t.end(1, &things[1], true), t.end(2, &things[2], true), t.end(3, &things[3], false), t.end(4, nullptr, true);
        NEED(t.take(1, none) == &things[1]);
        std::vector<const int*> gone;
        const auto let_go = [&](const int* p) { gone.push_back(p); };
        NEED(t.drop(let_go) == 1 && gone[0] == &things[3]);
        NEED(t.drop(let_go, true) == 1 && gone[1] == &things[2] && !t.drop(let_go, true) && !t.take(2, none));
        NEED(t.take(1, none) == &things[1]);
    }
    {   // (1 is large and quick, 2 large and slow, 3 small, 4 large and the game has it, 5 large and refused)
        Table t;
        for (int k = 1; k <= 5; k++) NEED(t.begin_new(k, &lane));
        t.end(1, &things[1], false, true), t.end(2, &things[2], true, true), t.end(3, &things[3], false, false), t.end(4, &things[4], false, true);
        t.end(5, nullptr, false, true);
        NEED(t.take(4, none) == &things[4]);
        std::vector<const int*> gone;
        const auto let_go = [&](const int* p) { gone.push_back(p); };
        NEED(t.drop(let_go, true) == 1 && gone[0] == &things[3] && t.drop(let_go, true) == 0);
        NEED(t.drop_large(let_go, 1) == 1 && t.drop_large(let_go, 8) == 1 && t.drop_large(let_go, 8) == 0 && gone.size() == 3);
        NEED(!t.take(1, none) && !t.take(2, none) && t.take(4, none) == &things[4]);
        NEED(!warm_large(32 * 1024) && warm_large(33 * 1024));
    }
    NEED(!pressure_large_go(5023, 5024) && !pressure_large_go(5056, 5024) && pressure_large_go(5080, 5024) && !pressure_large_go(9000, 0));
    for (int round = 0; round < 300; round++) {   // (taken or let go, never both: what the game holds is not freed)
        Table t;
        for (int k = 0; k < 24; k++) t.begin_new(k, &lane), t.end(k, &things[k], false);
        std::atomic<int> freed[24]{};
        // (a few of the slow ones at a time, for a render target)
        {
            WarmTable<int, std::hash<int>, const int*> w;
            for (int i = 0; i < 7; i++) w.add(i);
            for (int i = 0; i < 6; i++) {
                NEED(w.begin(i, nullptr));
                w.end(i, &things[i], i > 0);
            }
            size_t went = 0;
            const auto count = [&](const int*) { went++; };
            NEED(w.drop(count) == 1 && w.drop(count, true, 2) == 2 && w.drop(count, true, 2) == 2 && went == 5);
            int left = 0;
            for (int i = 0; i < 6; i++) left += w.take(i, none).has_value();
            NEED(left == 1 && w.drop(count, true, 2) == 0);
        }
        std::thread short_of([&] { t.drop([&](const int* p) { freed[p - things]++; }); });
        std::thread game([&] {
            for (int k = 23; k >= 0; k--) {
                const auto got = t.take(k, [](void*) {});
                if (got) NEED(*got == &things[k] && !freed[k]);
            }
        });
        short_of.join(), game.join();
    }
    for (int round = 0; round < 300; round++) {   // (the lane and two of the game's threads at once: each made once)
        Table t;
        std::atomic<int> made[24]{};
        for (int k = 0; k < 24; k++) t.add(k);
        std::thread idle([&] {
            for (int k = 0; k < 24; k++) if (t.begin(k, &lane)) made[k]++, t.end(k, &things[k], false);
        });
        std::thread game([&] {
            for (int k = 23; k >= 0; k--) {
                const auto got = t.take(k, [](void*) {});
                if (got) NEED(*got == &things[k]);
                else made[k]++;
            }
        });
        idle.join(), game.join();
        for (int k = 0; k < 24; k++) NEED(made[k] == 1);
    }
    constexpr int64_t S = 1'000'000'000;
    for (const bool g : {false, true}) NEED(!worth_warming(S / 4 - 1, g) && worth_warming(S / 4, g) && worth_warming(72 * S, g) && !worth_warming(240 * S, g));
    NEED(!worth_warming(90 * S, false) && worth_warming(113 * S, true));   // (Kokiri Forest's two longest, 64 to 113 s)
    NEED(!warm_slow(S - 1) && warm_slow(S) && !warm_last(29 * S) && warm_last(64 * S));
    NEED(warm_place(0, S / 4) && !warm_place(kWarmMost * 3 / 4, S / 4) && warm_place(kWarmMost * 3 / 4, S) && !warm_place(kWarmMost, S));
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)

# warm_next as it is, on two threads: each pipeline is made once, and those that take longest after all the others are begun, one at a time
LANES = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\\n", __LINE__, #x); exit(1); } } while (0)
enum class MadeAhead { kMade, kHad, kKept, kRefused, kLost };
std::mutex warm_lane_mu;
std::vector<int> warm_keys;
size_t warm_at = 0, warm_made = 0, warm_had = 0;
std::vector<size_t> warm_after;
int warm_lanes = 0, level = 0, ends = 0;
int64_t warm_t0 = 0;
constexpr int N = 40, kLost = 1000;
std::atomic<int> begun{0}, last_now{0}, made[N], lost_at{kLost};
int memory_level() { return level; }
int64_t work_clock() { return 0; }
template <class... T> void logf(const char* f, T...) { ends += f[11] == 'o'; }   // ("d3d12: %zu of ...")
std::mutex mu;
std::deque<void (*)()> queue;
void job_push_idle(void (*f)()) { std::lock_guard<std::mutex> g(mu); queue.push_back(f); }
bool longest(size_t i) { return i % 13 == 0; }
MadeAhead warm_make(size_t i, bool* later) {
    if (later && longest(i)) return *later = true, MadeAhead::kHad;
    if (i % 7 == 3) return i % 2 ? MadeAhead::kHad : MadeAhead::kKept;   // (the game's already, or on the disk)
    if ((int)i == lost_at) return MadeAhead::kLost;
    if (longest(i)) NEED(warm_at == warm_keys.size() && last_now++ == 0);
    std::this_thread::yield();
    made[i]++;
    if (longest(i)) last_now--;
    return MadeAhead::kMade;
}
@NEXT@
void lanes() {
    warm_at = warm_made = warm_had = 0, warm_after.clear(), warm_lanes = 2, ends = 0;
    for (auto& m : made) m = 0;
    const auto lane = [] {
        for (;;) {
            void (*f)() = nullptr;
            {
                std::lock_guard<std::mutex> g(mu);
                if (!queue.empty()) f = queue.front(), queue.pop_front();
            }
            if (f) f();
            std::lock_guard<std::mutex> g(warm_lane_mu);
            if (!warm_lanes) return;
        }
    };
    job_push_idle(warm_next), job_push_idle(warm_next);
    std::thread a(lane), b(lane);
    a.join(), b.join();
    NEED(warm_lanes == 0 && queue.empty());
}
int main() {
    for (int i = 0; i < N; i++) warm_keys.push_back(i);
    for (int round = 0; round < 500; round++) {
        lanes();
        for (int i = 0; i < N; i++) NEED(made[i] == (longest(i) || i % 7 != 3 ? (i % 7 == 3 ? 0 : 1) : 0));
        NEED(ends == 1 && warm_made > 25 && warm_made + warm_had == N);
    }
    lost_at = 9, lanes();
    NEED(warm_made < 25);
    lost_at = kLost, level = 1, lanes();
    NEED(!warm_made);
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "l.cpp", Path(d) / "l.exe"
    src.write_text(LANES.replace("@NEXT@", block(store, "void warm_next()")), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-pthread", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)

# d3d_jobs.cpp as it is, its includes replaced by stand-ins: near the memory limit one job is made at a time, and the idle lane's
# 20 s of a slow pipeline are not that one (the game's own waited behind it)
JOBS = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "d3d_pressure.h"
constexpr int THREAD_PRIORITY_BELOW_NORMAL = -1, THREAD_PRIORITY_LOWEST = -2, THREAD_PRIORITY_NORMAL = 0;
int GetCurrentThread() { return 0; }
template <class T> void SetThreadPriority(T, int) {}
namespace d3d {
struct Job;
using JobRef = std::shared_ptr<Job>;
std::atomic<int> level{0};
int memory_level() { return level; }
uint64_t process_memory_mb() { return level ? 4700 : 2000; }   // (level 1: d3d_pressure.h)
uint64_t memory_limit_mb() { return 5024; }
void thread_named(const wchar_t*) {}
void* thread_handle() { static thread_local int me; return &me; }
int env_int(const char* name, int d) { return std::string(name) == "RX_D3D12_WORKERS" ? 3 : d; }
void logf(const char*, ...) {}
void endless_add(uint64_t, const char*) {}
void endless_drop(uint64_t) {}
bool job_done(const JobRef&);
JobRef job_push(std::function<void()>, bool urgent = false, uint64_t program = 0, bool small = false, size_t bytes = 0);
bool job_wait_for(const JobRef&, int);
}
JOBS_CPP
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); fflush(stdout); std::_Exit(1); } } while (0)
int main() {
    std::atomic<bool> go{false}, slow_on{false}, slow_done{false};
    std::atomic<int> now{0}, most{0};
    const auto until = [](auto&& f) { for (int i = 0; i < 5000 && !f(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return f(); };
    job_push_idle([&] { slow_on = true; until([&] { return go.load(); }); slow_done = true; });
    NEED(until([&] { return slow_on.load(); }));
    level = 1;
    std::vector<JobRef> made;
    for (int i = 0; i < 20; i++)
        made.push_back(job_push([&] {
            int n = ++now, m = most;
            while (n > m && !most.compare_exchange_weak(m, n)) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            now--;
        }));
    for (const JobRef& j : made) NEED(job_wait_for(j, 4000));   // (while the slow one is being made)
    NEED(!slow_done && most == 1);
    std::atomic<bool> second{false};
    job_push_idle([&] { second = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    NEED(!second);                                              // (near the limit the lane's own are one at a time too)
    go = true;
    NEED(until([&] { return second.load(); }));
    // While the game asks for pipelines the lane takes one worker, not two: the others are the game's as its next ones come
    level = 0, go = false;
    std::atomic<int> ahead{0};
    for (int i = 0; i < 2; i++) job_push_idle([&] { ahead++; until([&] { return go.load(); }); });
    NEED(until([&] { return ahead == 1; }));
    for (int i = 0; i < 5; i++) {
        NEED(job_wait_for(job_push([] {}), 4000));
        std::this_thread::sleep_for(std::chrono::milliseconds(120));   // (the queue empty between them, as in a scene's load)
    }
    NEED(ahead == 1);
    for (int i = 0; i < 2 && ahead < 2; i++) until([&] { return ahead == 2; });
    NEED(ahead == 2);                                           // (nothing asked for in a while: both)
    go = true;
    puts("ok");
    fflush(stdout);
    std::_Exit(0);
}
'''
jobs = re.sub(r'#include "[^"]*"\n', "", (D3D / "d3d_jobs.cpp").read_text(encoding="utf-8"))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "j.cpp", Path(d) / "j.exe"
    src.write_text(JOBS.replace("JOBS_CPP", jobs), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-pthread", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, "the workers: " + r.stdout + r.stderr)
print("PASS: slow compute pipelines are made ahead once each, waited for while they are made, and never beside the game's own")

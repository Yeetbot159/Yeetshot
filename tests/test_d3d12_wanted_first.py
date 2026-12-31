"""Direct3D 12: of the pipelines queued, the one the picture misses most is made first.

A Series S near its memory limit made one pipeline at a time for minutes, the oldest first: those of rooms the player had left
before those of the one they stood in, where 1.2 million draws were left out in one run.
gpu/d3d12/d3d_jobs.cpp as it is, run here with one worker:
- the most asked for goes first, a small one's asks counted eight times, then those no draw came to yet, then what was not asked for of late;
- with nothing asked for the order is the queue's (the preparation), and a translation keeps its place;
- one a thread waits for goes ahead of all, and near the memory limit the small one most asked for goes beside a large one.
And in gpu/d3d12/d3d_draw.cpp each draw left out for a pipeline asks for it. No GPU, driver or game file:

python -I -B tests/test_d3d12_wanted_first.py [--cxx g++]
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
std::atomic<uint64_t> used{2000};
std::atomic<int> workers_set{1};
int memory_level() { return pressure_level(used, 5024); }
uint64_t process_memory_mb() { return used; }
uint64_t memory_limit_mb() { return 5024; }
void thread_named(const wchar_t*) {}
void* thread_handle() { static thread_local int me; return &me; }
int env_int(const char* name, int d) { return std::string(name) == "RX_D3D12_WORKERS" ? workers_set.load() : d; }
void logf(const char*, ...) {}
void endless_add(uint64_t, const char*) {}
void endless_drop(uint64_t) {}
bool job_done(const JobRef&);
JobRef job_push(std::function<void()>, bool urgent = false, uint64_t program = 0, bool small = false, size_t bytes = 0);
bool job_wait_most(const JobRef&, int, bool small = false);
}
JOBS_CPP
using namespace d3d;
std::mutex mu;
std::string order;
std::atomic<bool> go{false};
std::atomic<int> held{0};
std::vector<JobRef> all;
JobRef hold(bool small = false) {
    go = false, held = 0;
    order.clear(), all.clear();
    JobRef j = job_push([] { held++; while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }, false, 1, small);
    while (!held) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return j;
}
JobRef push(char c, bool pipeline = true, bool small = false) {
    all.push_back(job_push([c] { std::lock_guard<std::mutex> g(mu); order += c; }, false, pipeline ? (uint64_t)c : 0, small));
    return all.back();
}
void ask(const JobRef& j, int n) { while (n--) job_asked(j); }
bool came(const char* want) {
    go = true;
    for (int i = 0; i < 5000; i++) {
        if (std::all_of(all.begin(), all.end(), [](const JobRef& j) { return job_done(j); }) && jobs_running() == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::lock_guard<std::mutex> g(mu);
    if (order != want) printf("FAIL: made %s, not %s\n", order.c_str(), want), fflush(stdout);
    return order == want;
}
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); fflush(stdout); std::_Exit(1); } } while (0)
int main() {
    hold();   // (nothing asked for: as they came)
    push('a'), push('b'), push('c');
    NEED(came("abc"));

    hold();   // (a room left 2 s ago, the one the player stands in, and one started ahead)
    ask(push('o'), 900), ask(push('p'), 5);
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    push('n');
    ask(push('x'), 1), ask(push('y'), 40), ask(all[1], 1);
    NEED(came("ypxno"));

    hold();   // (a small one before a large one missed as much, not before one missed far more)
    ask(push('l'), 10), ask(push('s', true, true), 2), ask(push('m'), 20);
    NEED(came("msl"));

    hold();   // (what follows a translation stays behind it)
    push('a'), ask(push('b'), 3), push('T', false), ask(push('c'), 50);
    NEED(came("baTc"));

    hold();   // (a thread waits for the last one)
    ask(push('a'), 9), ask(push('b'), 99);
    const JobRef w = push('w');
    std::thread t([&] { NEED(job_wait_most(w, 5, false)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    NEED(came("wba"));
    t.join();

    job_workers_set(3);   // (near the limit: a large one is made, small ones beside it, the most missed first)
    used = 4500;
    hold();
    {
        std::lock_guard<std::mutex> g(jobs_mu);   // (all of them there before a worker looks)
        for (const char c : {'L', 's', 't'}) {
            auto j = std::make_shared<Job>();
            j->run = [c] { std::lock_guard<std::mutex> g(mu); order += c; };
            j->program = (uint64_t)c, j->small = c != 'L';
            j->asked = c == 'L' ? 1000 : c == 't' ? 9 : 1, j->asked_ms = newest_ask_ms.load();
            queue.push_back(j), all.push_back(j);
        }
    }
    queued_cv.notify_all();
    for (int i = 0; i < 3000 && !(job_done(all[1]) && job_done(all[2])); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    NEED(!job_done(all[0]));
    NEED(came("tsL"));
    puts("ok");
    fflush(stdout);
    std::_Exit(0);
}
'''
jobs = re.sub(r'#include "[^"]*"\n', "", (D3D / "d3d_jobs.cpp").read_text(encoding="utf-8"))
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "j.cpp", Path(d) / "j.exe"
    src.write_text(TEST.replace("JOBS_CPP", jobs), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-pthread", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, "the order: " + r.stdout + r.stderr)

draw = re.sub(r"//[^\n]*", "", (D3D / "d3d_draw.cpp").read_text(encoding="utf-8"))
for of in ("pipe", "sp"):
    need(f"!pipe_wait(*{of})) return job_asked({of}->job), left_pending(" in draw, "a draw left out does not ask for its pipeline: " + of)
mesh = block(draw, "bool mesh_pipes_ready(const DrawTargets& g, const Program& p, Pipe& pipe, Pipe* const cpipe[2], const bool fresh[2])")
need("job_asked(cpipe[k]->job);" in mesh and "job_asked(pipe.job);" in mesh, "a mesh draw left out does not ask for its pipelines")
print("PASS: of the pipelines queued, the one the picture misses most is made first")

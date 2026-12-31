"""Direct3D 12: a small pipeline the picture waits for is made beside the large ones that hold every worker.

A Series X's log: three culling programs of 104 to 183 KB held the three workers for 11 to 18 s. The picture stood still for the
pipeline of a 2,536-byte program, queued behind them, and after 8 s what draws with it was left out.
gpu/d3d12/d3d_jobs.cpp as it is, run here with its workers:
- a small one waited for is made though no worker is free, and once; the thread that waits never makes it itself;
- a large one waits for a worker, and so does a small one near the memory limit while several large ones are made;
- the three workers go on after it, no more and no fewer of them.
And in gpu/d3d12/d3d_draw.cpp the wait says which are small, of draws and of dispatches. No GPU, driver or game file:

python -I -B tests/test_d3d12_small_waits.py [--cxx g++]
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
std::atomic<uint64_t> used{3900};
int memory_level() { return pressure_level(used, 5024); }
uint64_t process_memory_mb() { return used; }
uint64_t memory_limit_mb() { return 5024; }
void thread_named(const wchar_t*) {}
void* thread_handle() { static thread_local int me; return &me; }
int env_int(const char* name, int d) { return std::string(name) == "RX_D3D12_WORKERS" ? 3 : d; }
void logf(const char*, ...) {}
void endless_add(uint64_t, const char*) {}
void endless_drop(uint64_t) {}
bool job_done(const JobRef&);
JobRef job_push(std::function<void()>, bool urgent = false, uint64_t program = 0, bool small = false, size_t bytes = 0);
bool job_wait_most(const JobRef&, int, bool small = false);
bool job_wait_for(const JobRef&, int);
}
JOBS_CPP
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); fflush(stdout); std::_Exit(1); } } while (0)
int main() {
    const auto until = [](auto&& f) { for (int i = 0; i < 5000 && !f(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return f(); };
    std::atomic<bool> go{false};
    std::atomic<int> held{0}, made{0}, now{0}, most{0};
    std::vector<JobRef> large;
    for (int i = 0; i < 3; i++) large.push_back(job_push([&] { held++; while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }));
    NEED(until([&] { return held == 3; }));   // (every worker holds a large one)

    std::thread::id by{};
    const JobRef small = job_push([&] { by = std::this_thread::get_id(); made++; });
    NEED(job_wait_most(small, 4, true));
    NEED(made == 1 && by != std::this_thread::get_id());
    const JobRef again = job_push([&] { made++; });   // (and the next one)
    NEED(job_wait_most(again, 4, true) && made == 2);

    const JobRef big = job_push([&] { made++; });
    NEED(!job_wait_most(big, 2, false) && made == 2);
    used = 4600;   // (424 MB left)
    const JobRef full = job_push([&] { made++; });
    NEED(!job_wait_most(full, 2, true) && made == 2);

    used = 2000;
    go = true;
    NEED(until([&] { return job_done(big) && job_done(full); }) && made == 4);
    for (const JobRef& j : large) NEED(until([&] { return job_done(j); }));
    std::vector<JobRef> after;
    for (int i = 0; i < 12; i++) after.push_back(job_push([&] {
        const int n = ++now;
        for (int m = most; n > m && !most.compare_exchange_weak(m, n);) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        now--;
    }));
    for (const JobRef& j : after) NEED(until([&] { return job_done(j); }));
    NEED(most == 3);
    NEED(until([] { return jobs_running() == 0; }));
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
    need(r.returncode == 0 and "ok" in r.stdout, "the workers: " + r.stdout + r.stderr)

draw = re.sub(r"//[^\n]*", "", (D3D / "d3d_draw.cpp").read_text(encoding="utf-8"))
need(re.search(r"job_wait_most\(pe\.job, seconds, pe\.bytes <= kSmallPipe\)", block(draw, "bool pipe_wait(Pipe& pe)")),
     "the wait does not say which pipelines are small")
need("pe->bytes = d.VS.BytecodeLength + d.PS.BytecodeLength;" in draw, "a draw's pipeline has no size: a large one would pass as small")
need("pe->bytes = st.dxil.size();" in draw, "a dispatch's pipeline has no size: a large one would pass as small")
print("PASS: a small pipeline waited for is made beside the large ones that hold every worker")

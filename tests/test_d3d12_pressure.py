"""Near the console's memory limit (RX_D3D12_HARD_LIMIT_MB) the renderer makes one shader at a time (gpu/d3d12/d3d_pressure.h,
d3d_jobs.cpp). A Series S went from 4,324 MB to its limit of 5,024 in the first load of Kokiri Forest, with three threads each
making a large shader, and its graphics driver stopped. The workers' own code, with a made-up memory level:
- with room, three jobs run at once; near the limit never two, and every job is done all the same;
- a level that falls while jobs wait lets the others go on;
- the memory is counted more often near the limit than far from it.
No GPU, driver or game file:

python -I -B tests/test_d3d12_pressure.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

HEADER = r"""
#pragma once
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>
#define THREAD_PRIORITY_BELOW_NORMAL 0
#define THREAD_PRIORITY_LOWEST 0
inline int GetCurrentThread() { return 0; }
inline void SetThreadPriority(int, int) {}
namespace d3d {
struct Job;
using JobRef = std::shared_ptr<Job>;
inline void thread_named(const wchar_t*) {}
inline void logf(const char*, ...) {}
inline int env_int(const char*, int) { return 3; }
int memory_level();
JobRef job_push(std::function<void()> run, bool urgent = false);
void job_push_idle(std::function<void()> run);
void job_wait(const JobRef& j);
bool job_done(const JobRef& j);
}
"""
PROGRAM = r"""
#include "d3d_internal.h"
#include "d3d_pressure.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); fflush(stdout); _Exit(1); } } while (0)
using namespace d3d;
std::atomic<int> level{0}, now_running{0}, most{0}, done{0};
int d3d::memory_level() { return level; }
void work() {
    const int n = ++now_running;
    for (int m = most; n > m && !most.compare_exchange_weak(m, n);) {}
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    now_running--, done++;
}
void all(int n) {
    for (int t = 0; done < n && t < 1000; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(done == n);
}
int main() {
    CHECK(pressure_level(9000, 0) == 0 && pressure_level(4600, 5024) == 0 && pressure_level(4624, 5024) == 1);
    CHECK(pressure_level(4874, 5024) == 2 && pressure_level(5058, 5024) == 3);
    CHECK(pressure_workers(0, 3) == 3 && pressure_workers(1, 3) == 1 && pressure_workers(3, 1) == 1 && pressure_workers(3, 0) == 0);
    CHECK(pressure_count_ms(4324, 5024) < pressure_count_ms(2000, 5024) && pressure_count_ms(4324, 0) == 2000);
    for (int i = 0; i < 12; i++) job_push(work);
    all(12);
    CHECK(most == 3);
    level = 1, most = 0, done = 0;
    for (int i = 0; i < 8; i++) i % 4 == 3 ? job_push_idle(work) : (void)job_push(work);
    all(8);
    CHECK(most == 1);
    most = 0, done = 0;
    for (int i = 0; i < 40; i++) job_push(work);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(most == 1);
    level = 0;
    all(40);
    CHECK(most == 3);
    level = 3;
    const JobRef waited = job_push(work);   // (the thread that waits makes it itself)
    job_wait(waited);
    CHECK(job_done(waited));
    puts("ok");
    fflush(stdout);
    _Exit(0);
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "d3d_internal.h").write_text(HEADER)
    (t / "t.cpp").write_text(PROGRAM)
    (t / "d3d_jobs.cpp").write_text((ROOT / "gpu/d3d12/d3d_jobs.cpp").read_text(encoding="utf-8"), encoding="utf-8")
    (t / "d3d_pressure.h").write_text((ROOT / "gpu/d3d12/d3d_pressure.h").read_text(encoding="utf-8"), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-pthread", "-I", str(t), str(t / "t.cpp"), str(t / "d3d_jobs.cpp"), "-o",
                    str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True, timeout=60)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("the renderer's workers near the memory limit: " + (r.stdout + r.stderr).strip())
print("near the memory limit the renderer makes one shader at a time")

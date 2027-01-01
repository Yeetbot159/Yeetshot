"""Direct3D 12: pipeline wait log entries carry a reason and the oldest wait age.

gpu/d3d12/d3d_jobs.cpp as it is, run here with its workers:
- a pipeline held for memory reports `memory hold`;
- a pipeline whose worker is stuck reports `worker stall`;
- a pipeline being compiled reports `compile`;
- the oldest wait age is kept from the first ask for that program;
- pipeline_waits_take_details returns at most five entries, most waited/asked first.
And d3d_replay.cpp keeps the top-five `pipeline waits:` line format with reason and oldest wait.
No GPU, driver or game file:

python -I -B tests/test_d3d12_pipeline_waits.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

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
int memory_level() { return pressure_level(used, 5024); }
uint64_t process_memory_mb() { return used; }
uint64_t memory_limit_mb() { return 5024; }
void thread_named(const wchar_t*) {}
void* thread_handle() { static thread_local int me; return &me; }
int env_int(const char* name, int d) {
    const std::string n(name);
    if (n == "RX_D3D12_WORKERS") return 3;
    if (n == "RX_D3D12_STUCK_S") return 1;
    return d;
}
void logf(const char*, ...) {}
void endless_add(uint64_t, const char*) {}
void endless_drop(uint64_t) {}
bool job_done(const JobRef&);
JobRef job_push(std::function<void()>, bool urgent = false, uint64_t program = 0, bool small = false, size_t bytes = 0);
bool job_wait_most(const JobRef&, int, bool small = false);
void jobs_tick();
void job_asked(const JobRef&);
void job_waited(const JobRef&, int64_t);
size_t pipeline_waits_take_details(uint64_t*, uint32_t*, int64_t*, size_t*, size_t, uint32_t*, int64_t*);
const char* pipeline_wait_reason_name(uint32_t);
}
JOBS_CPP
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); fflush(stdout); std::_Exit(1); } } while (0)
struct Taken {
    uint64_t program[5]{};
    uint32_t asked[5]{};
    int64_t waited[5]{};
    size_t bytes[5]{};
    uint32_t reasons[5]{};
    int64_t oldest[5]{};
    size_t n = 0;
};
Taken take() {
    Taken t;
    t.n = pipeline_waits_take_details(t.program, t.asked, t.waited, t.bytes, 5, t.reasons, t.oldest);
    return t;
}
int main() {
    std::atomic<bool> release{false};
    std::atomic<int> started{0};
    const auto blocker = [&] {
        started++;
        while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    const auto sleep_ms = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };

    // (a large pipeline held by the memory limit: memory hold, with its oldest ask age)
    used = 5024;
    started = 0, release = false;
    const JobRef held = job_push(blocker, false, 0xA1, false, 140 * 1024);
    job_asked(held);
    sleep_ms(40);
    Taken w = take();
    NEED(w.n == 1 && w.program[0] == 0xA1 && w.asked[0] == 1);
    NEED(w.reasons[0] != 0 && std::string(pipeline_wait_reason_name(w.reasons[0])) == "memory hold");
    NEED(w.oldest[0] >= 25);
    used = 2000, release = true;
    NEED(job_wait_most(held, 5));
    sleep_ms(10);
    NEED(take().n == 0);   // (the done job left wait_jobs)

    // (a pipeline whose worker has been stuck past RX_D3D12_STUCK_S: worker stall)
    started = 0, release = false;
    const JobRef stalled = job_push(blocker, false, 0xB2, false, 140 * 1024);
    while (!started) sleep_ms(1);
    jobs_tick();   // (one second in the fake: this job is stuck)
    job_asked(stalled);
    sleep_ms(40);
    w = take();
    NEED(w.n == 1 && w.program[0] == 0xB2);
    NEED(std::string(pipeline_wait_reason_name(w.reasons[0])) == "worker stall");
    NEED(w.oldest[0] >= 25);
    release = true;
    NEED(job_wait_most(stalled, 5));
    sleep_ms(10);
    NEED(take().n == 0);

    // (a pipeline running in the compiler: compile)
    started = 0, release = false;
    const JobRef compiling = job_push(blocker, false, 0xC3, false, 140 * 1024);
    while (!started) sleep_ms(1);
    job_asked(compiling);
    sleep_ms(40);
    w = take();
    NEED(w.n == 1 && w.program[0] == 0xC3);
    NEED(std::string(pipeline_wait_reason_name(w.reasons[0])) == "compile");
    NEED(w.oldest[0] >= 25);
    release = true;
    NEED(job_wait_most(compiling, 5));
    sleep_ms(10);
    NEED(take().n == 0);

    // (top five: most asked first, and the oldest wait is kept from the first ask)
    used = 5024;
    release = false;
    std::vector<JobRef> many;
    for (int i = 1; i <= 6; i++) many.push_back(job_push(blocker, false, 0x100 + i, false, 140 * 1024));
    for (int i = 1; i <= 6; i++)
        for (int k = 0; k < i; k++) job_asked(many[i - 1]);
    sleep_ms(40);
    w = take();
    NEED(w.n == 5);
    NEED(w.program[0] == 0x106 && w.asked[0] == 6);
    NEED(w.program[1] == 0x105 && w.asked[1] == 5);
    NEED(w.program[4] == 0x102 && w.asked[4] == 2);
    for (int i = 0; i < 5; i++) {
        NEED(std::string(pipeline_wait_reason_name(w.reasons[i])) == "memory hold");
        NEED(w.oldest[i] >= 25);
    }
    used = 2000, release = true;
    for (const JobRef& j : many) NEED(job_wait_most(j, 5));
    sleep_ms(10);
    NEED(take().n == 0);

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
    if r.returncode != 0 or "ok" not in r.stdout:
        raise SystemExit("FAIL: pipeline waits: " + r.stdout + r.stderr)

replay = (D3D / "d3d_replay.cpp").read_text(encoding="utf-8")
for want in ("pipeline_waits_take_details(", "waits_program[5]", "oldest wait %.0f ms, reason %s",
             "pipeline_wait_reason_name("):
    if want not in replay:
        raise SystemExit("FAIL: d3d_replay.cpp: missing " + want)
print("PASS: pipeline waits report reason and oldest wait age in top-five format")

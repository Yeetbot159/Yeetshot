"""Near the console's memory limit (RX_D3D12_HARD_LIMIT_MB) the renderer makes one shader at a time (gpu/d3d12/d3d_pressure.h,
d3d_jobs.cpp). A Series S went from 4,324 MB to its limit of 5,024 in the first load of Kokiri Forest, with three threads each
making a large shader, and its graphics driver stopped. The workers' own code, with a made-up memory level:
- with room, three jobs run at once, fewer as it shrinks; near the limit never two, and every job is done all the same;
- a level that falls while jobs wait lets the others go on;
- the memory is counted more often near the limit than far from it;
- a copy there was no room for is tried again after 100 ms, not at each draw (210,000 tries in one player's log), a smaller one at once;
- what is made between two counts is held against the limit too, by the larger of the process's count and the console's;
- a wait for a job that never ends (a driver's compiler) ends after its seconds, the later ones sooner, and the jobs after it are
  still made; a wait raises the worker that runs its job, which goes back below the game's threads after it;
- a wait with an end never makes its job on the thread that waits, not even the first one (the replay stood in the compiler);
- near the limit a small pipeline the picture waits for is made beside the large one that has the only place, and one at a time go on
  beside one that is stuck: a Series S's picture stood still for a minute, a second for each of those behind it (issue 39);
- jobs that never end take no worker: with all three held, three others make the rest, and once the held ones end
  there are three again. Near the limit none begins beside one that takes long, until that one is known to never end (60 s). A program not done after a minute is told, and told again when it ends after all.
No GPU, driver or game file:

python -I -B tests/test_d3d12_pressure.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_ALONE = True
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
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_BELOW_NORMAL -1
#define THREAD_PRIORITY_LOWEST -2
inline thread_local std::atomic<int> priority{0};
inline void* GetCurrentThread() { return &priority; }
inline void SetThreadPriority(void* t, int p) { *static_cast<std::atomic<int>*>(t) = p; }
namespace d3d {
struct Job;
using JobRef = std::shared_ptr<Job>;
inline void thread_named(const wchar_t*) {}
inline void logf(const char*, ...) {}
inline int env_int(const char*, int) { return 3; }
int memory_level();
uint64_t process_memory_mb();
uint64_t memory_limit_mb();
int jobs_running();
bool jobs_starved();
JobRef job_push(std::function<void()> run, bool urgent = false, uint64_t program = 0, bool small = false, size_t bytes = 0);
void jobs_tick();
void job_push_idle(std::function<void()> run);
void job_wait(const JobRef& j);
bool job_wait_most(const JobRef& j, int seconds, bool small = false);
bool job_wait_for(const JobRef& j, int ms);
inline void* thread_handle() { return GetCurrentThread(); }
bool job_done(const JobRef& j);
bool job_held(const JobRef& j);
}
"""
PROGRAM = r"""
#include "d3d_crumbs.h"
#include "d3d_internal.h"
#include "d3d_pressure.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); fflush(stdout); _Exit(1); } } while (0)
using namespace d3d;
std::atomic<int> level{0}, now_running{0}, most{0}, done{0};
int d3d::memory_level() { return level; }
std::atomic<uint64_t> in_use{0};   // (not 0: this many MB, whatever the level)
uint64_t d3d::process_memory_mb() { return in_use ? in_use.load() : level == 0 ? 2000 : level == 1 ? 4700 : level == 2 ? 4900 : 5024; }
uint64_t d3d::memory_limit_mb() { return 5024; }
std::atomic<uint64_t> endless{0}, ended{0}, blamed{0};
void d3d::endless_add(uint64_t key, const char* how) { (std::string(how).find("memory") != std::string::npos ? blamed : endless) += key; }
void d3d::endless_drop(uint64_t key) { ended += key; }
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
    CHECK(pressure_workers(2000, 5024, 0, 3) == 3 && pressure_workers(4700, 5024, 0, 3) == 1 && pressure_workers(5100, 5024, 0, 3) == 1);
    CHECK(pressure_workers(5100, 5024, 0, 0) == 0 && pressure_workers(5100, 0, 2, 3) == 3 && pressure_workers(5100, 5024, 9, 1) == 1);
    // (a player's console went from 4,198 and 4,504 MB past its limit with three to five at once)
    CHECK(pressure_workers(4198, 5024, 0, 3) == 2 && pressure_workers(4198, 5024, 1, 3) == 1 && pressure_workers(4504, 5024, 0, 3) == 1);
    CHECK(pressure_workers(3000, 5024, 2, 3) == 3 && pressure_workers(3900, 5024, 2, 3) == 2);
    CHECK(pressure_replaces(2000, 5024, 1, 2, 7) && !pressure_replaces(2000, 5024, 3, 0, 8) && pressure_replaces(9000, 0, 1, 2, 0));
    CHECK(!pressure_replaces(4700, 5024, 1, 2, 0) && pressure_replaces(5024, 5024, 3, 0, 0));
    CHECK(pressure_replaces(4100, 5024, 1, 2, 0) && !pressure_replaces(4300, 5024, 1, 2, 0));   // (room for all three's memory yet?)
    CHECK(pressure_making(1, true, 0, 1, 1) == 1 && pressure_making(0, false, 1, 1, 1) == 2 && pressure_making(2, true, 0, 1, 1) == 2);
    // (a Series S at 4,585 MB, 141 waiting: small ones go on, one beside a large one; none in the last 150 MB)
    CHECK(pressure_small(0, 4585, 5024, 0, 2) && pressure_small(0, 4585, 5024, 1, 0) && !pressure_small(0, 4585, 5024, 1, 1));
    CHECK(!pressure_small(1, 4700, 5024, 1, 0) && pressure_small(1, 4700, 5024, 0, 2) && !pressure_small(2, 4874, 5024, 0, 0));
    CHECK(pressure_small(0, 9000, 0, 9, 9));
    // (beside nothing but one that is stuck: one small one, as long as it fits)
    CHECK(pressure_small(1, 4860, 5024, 0, 0, 1) && !pressure_small(1, 4865, 5024, 0, 0, 1) && !pressure_small(2, 4874, 5024, 0, 0, 3));
    CHECK(!pressure_small(1, 4700, 5024, 0, 1, 1) && !pressure_small(1, 4700, 5024, 1, 0, 1) && pressure_small(0, 4200, 5024, 1, 1, 1));
    CHECK(pressure_apart(4936, 5024, 1) && pressure_apart(4960, 5024, 0) && !pressure_apart(4961, 5024, 1) && pressure_apart(9000, 0, 3));
    CHECK(!pressure_apart(4600, 5024, 3) && pressure_apart(4400, 5024, 3));   // (three large ones may each take more yet)
    CHECK(pressure_limit_mb(5024, 0) == 5024 && pressure_limit_mb(5024, 1) == 4928 && pressure_limit_mb(0, 1) == 0);
    // (pipelines the driver does not get done, each waited for as long as it may be: 160 s for 17 of them once, then a second each)
    {
        constexpr int64_t s = PipeWaits::kSecond;
        PipeWaits w;
        int64_t t = 1000 * s;
        const auto frame = [&](int n, bool made = false) {
            const int64_t t0 = t;
            for (int i = 0; i < n; i++) {
                const int most = w.next(20, t);
                if (most > 0) t += most * s, w.waited(t, made);
            }
            return (t - t0) / s;
        };
        CHECK(frame(60) == 30 && w.next(20, t) == -1);
        t += s / 60;
        CHECK(frame(60) <= 1);                            // (the next frame has no 20 s of its own)
        t += 20 * s;
        CHECK(w.next(20, t) == 1);                        // (20 s played, 10 back)
        t += 20 * s;
        CHECK(w.next(20, t) == 10);
        t += 600 * s;
        CHECK(w.next(20, t) == 20 && w.next(0, t) == 0);
        t += 8'500'000'000, w.waited(t, false);
        CHECK(w.next(20, t) == 12);
        t += 600 * s;
        CHECK(frame(1) == 20 && frame(90, true) == 40);   // (they do get made, one a second: worth 60 s in all)
    }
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
    level = 1, most = 0, done = 0;   // (small pipelines there: three at a time, a large one of them all the same)
    std::atomic<int> larges{0}, larges_most{0};
    for (int i = 0; i < 24; i++) {
        if (i % 6) job_push(work, false, 0, true);
        else job_push([&] { const int n = ++larges; if (n > larges_most) larges_most = n; work(); larges--; });
    }
    all(24);
    CHECK(most > 1 && most <= 3 && larges_most == 1);
    level = 2, most = 0, done = 0;   // (and with 150 MB left one, whatever its size)
    for (int i = 0; i < 6; i++) job_push(work, false, 0, true);
    all(6);
    CHECK(most == 1);
    level = 3;
    const JobRef waited = job_push(work);   // (the thread that waits makes it itself)
    job_wait(waited);
    CHECK(job_done(waited));

    MemoryCount m;
    constexpr uint64_t MB = 1 << 20, limit = 5024 * MB;
    CHECK(m.fits(9000 * MB, 0) && m.fits(limit, limit) && !m.fits(limit + 1, limit));
    m.count(MemoryCount::kOwn, [&] { return 4900 * MB; });
    CHECK(m.fits(100 * MB, limit));
    m.add(100 * MB);
    CHECK(m.now() == 5000 * MB && !m.fits(100 * MB, limit));   // (three of 100 between two counts: the second is refused)
    m.count(MemoryCount::kOwn, [&] {
        m.add(10 * MB);   // (made while the count runs: in it or not, it stays held)
        return 4800 * MB;
    });
    CHECK(m.now() == 4810 * MB);
    m.count(MemoryCount::kConsole, [&] { return 5000 * MB; });   // (the console counts the game's code too)
    CHECK(m.now() == 5000 * MB && !m.fits(25 * MB, limit) && m.fits(24 * MB, limit));
    // (it does not say any more: what is made since goes to the process's own count alone, which comes down again. It stood at the
    // limit for good, issue 34)
    m.count(MemoryCount::kConsole, [&] { return 0; });
    CHECK(m.now() == 4810 * MB && m.of(MemoryCount::kConsole) == 0);
    for (int i = 0; i < 100; i++) {
        if (!m.fits(20 * MB, limit)) m.count(MemoryCount::kOwn, [&] { return 4300 * MB; });
        CHECK(m.fits(20 * MB, limit));
        m.add(20 * MB);
        m.count(MemoryCount::kConsole, [&] { return 0; });
    }
    m.count(MemoryCount::kOwn, [&] { return 4810 * MB; });
    m.count(MemoryCount::kConsole, [&] { return 3000 * MB; });
    CHECK(m.now() == 4810 * MB);
    m.add(50 * MB);
    std::vector<std::thread> counters;   // (counted by several threads at once: what was made goes once, never below none)
    for (int i = 0; i < 6; i++)
        counters.emplace_back([&] { for (int n = 0; n < 20000; n++) m.count(MemoryCount::kOwn, [&] { return 100 * MB; }); });
    for (int n = 0; n < 20000; n++) m.add(1);
    for (auto& c : counters) c.join();
    m.count(MemoryCount::kOwn, [&] { return 100 * MB; });
    m.count(MemoryCount::kConsole, [&] { return 90 * MB; });
    CHECK(m.now() == 100 * MB);

    level = 0;
    const std::thread::id here = std::this_thread::get_id();
    for (int i = 0; i < 20; i++) {
        std::thread::id by;
        const JobRef one = job_push([&] { by = std::this_thread::get_id(); });
        CHECK(job_wait_most(one, 20) && by != here);
    }
    std::atomic<bool> in{false}, release{false};
    std::atomic<int> raised{-9}, after{-9};
    const JobRef slow = job_push([&] {   // (raised by the thread that waits for it)
        in = true;
        for (int t = 0; t < 300 && priority != 0; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        raised = priority.load();
    });
    while (!in) std::this_thread::yield();
    CHECK(job_wait_most(slow, 20) && raised == 0);
    std::vector<JobRef> next;
    for (int i = 0; i < 9; i++) next.push_back(job_push([&] { if (priority > after) after = priority.load(); work(); }));
    done = 0;
    for (int t = 0; !job_done(next.back()) && t < 500; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(job_done(next.back()) && after == -1);
    in = false;
    const JobRef stuck = job_push([&] {
        in = true;
        while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    });
    while (!in) std::this_thread::yield();
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!job_wait_most(stuck, 3));
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(!job_wait_most(stuck, 20));   // (known to be able to not end: 8 s then)
    const auto t2 = std::chrono::steady_clock::now();
    CHECK(t1 - t0 > std::chrono::milliseconds(2900) && t2 - t1 < std::chrono::seconds(10));
    release = true;
    CHECK(job_wait_most(stuck, 0));

    release = false, now_running = 0;
    std::vector<JobRef> held;
    std::atomic<int> holding{0};
    for (int i = 0; i < 3; i++)
        held.push_back(job_push([&] {
            holding++;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }, false, 100));
    while (holding < 3) std::this_thread::yield();
    done = 0, most = 0, level = 1;
    for (int i = 0; i < 6; i++) job_push(work);
    jobs_tick(), jobs_tick(), jobs_tick(), jobs_tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(done == 0);   // (near the limit none begins beside the three, whose compilers may each take more memory yet)
    level = 0;          // (there is room again: one took the place of the three, not three, while there was none)
    all(6);
    CHECK(most == 1);
    jobs_tick();   // (there is room again: the other two)
    done = 0;
    for (int i = 0; i < 12; i++) job_push(work);
    all(12);
    CHECK(most == 3);
    release = true;
    for (const JobRef& j : held) job_wait(j);
    held.clear(), release = false, holding = 0, now_running = 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));   // (the replaced ones end)
    for (int i = 0; i < 3; i++)
        held.push_back(job_push([&] {
            holding++;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }, false, 100));
    while (holding < 3) std::this_thread::yield();
    done = 0, most = 0;
    for (int i = 0; i < 12; i++) job_push(work);
    jobs_tick(), jobs_tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(done == 0);   // (two seconds: they may end yet)
    jobs_tick();
    all(12);
    CHECK(most == 3);
    level = 1, done = 0, most = 0;   // (near the limit: none beside the three that take long, until they are known to never end)
    CHECK(jobs_running() == 3);
    for (int i = 0; i < 6; i++) job_push(work);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(done == 0);
    for (int i = 0; i < 100; i++) jobs_tick();
    CHECK(endless == 300 && ended == 0);
    all(6);
    CHECK(most == 1 && jobs_running() == 0);
    level = 0;
    release = true;
    for (const JobRef& j : held) job_wait(j);
    for (int t = 0; ended < 300 && t < 500; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(ended == 300);
    // (the memory runs out before the minute is over, issue 32: the one longest in the compiler is told, once, and no other)
    CHECK(!pressure_blames(4800, 5024) && pressure_blames(4923, 5024) && !pressure_blames(4923, 0) && blamed == 0);
    release = false, holding = 0, ended = 0, held.clear();
    const auto hold = [&](uint64_t key) {
        const int had = holding;
        held.push_back(job_push([&] {
            holding++;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }, false, key));
        while (holding == had) std::this_thread::yield();
    };
    hold(7), jobs_tick(), hold(9), level = 2, jobs_tick();
    CHECK(blamed == 0);   // (neither is slow yet: 3 s here)
    level = 1, jobs_tick(), jobs_tick();
    CHECK(blamed == 0);   // (slow, and there is memory)
    level = 2, jobs_tick(), jobs_tick();
    CHECK(blamed == 7 && endless == 300);
    level = 0, release = true;
    for (const JobRef& j : held) job_wait(j);
    for (int t = 0; ended < 7 && t < 500; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(ended == 7);   // (made after all: taken out again)
    done = 0, most = 0;
    for (int i = 0; i < 30; i++) job_push(work);
    all(30);
    CHECK(most == 3 && endless == 300);
    // (issue 39: a large one holds the one place there is near the limit, and the picture waits a second for each of the small ones)
    release = false, holding = 0, held.clear();
    hold(11);
    level = 2, done = 0, most = 0;
    std::vector<JobRef> small;
    for (int i = 0; i < 6; i++) small.push_back(job_push(work, false, 0, true));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(done == 0);
    for (const JobRef& j : small) CHECK(job_wait_most(j, 1, true));
    CHECK(done == 6 && most == 1);
    const JobRef large = job_push(work);
    CHECK(!job_wait_most(large, 1));   // (a large one is not)
    level = 3;
    small.push_back(job_push(work, false, 0, true));
    CHECK(!job_wait_most(small.back(), 1, true));   // (and at the limit no small one either)
    level = 1, done = 0;
    for (int i = 0; i < 3; i++) jobs_tick();   // (it is stuck: those nobody waits for go on too, one at a time)
    for (int i = 0; i < 6; i++) small.push_back(job_push(work, false, 0, true));
    for (int t = 0; !job_done(small.back()) && t < 500; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(job_done(small.back()) && most == 1 && !job_done(large));
    level = 0, release = true;
    for (const JobRef& j : held) job_wait(j);
    job_wait(large);
    // (issue 46: at 4,935 MB the next large one began the second the one before was a minute old, and the two took all there was)
    CHECK(pressure_holds(4874, 5024, 0) && !pressure_holds(4873, 5024, 0) && !pressure_holds(9000, 0, 5));
    CHECK(pressure_holds(4724, 5024, 1) && !pressure_holds(4723, 5024, 3));
    // (not without end: Hyrule Field's owl had no body for a whole scene, at 4.8 GB all the way)
    CHECK(!pressure_starved(2) && pressure_starved(3) && pressure_holds(4900, 5024, 0, 19) && !pressure_holds(4900, 5024, 0, 20));
    CHECK(pressure_holds(4921, 5024, 0, 600) && pressure_holds(4900, 5024, 1, 600) && !pressure_holds(4873, 5024, 1, 20));
    CHECK(pressure_textures_keep(1, false) == 512ull << 20 && pressure_textures_keep(3, false) == 320ull << 20 &&
          pressure_textures_keep(2, true) == 192ull << 20);
    release = false, holding = 0, held.clear();
    hold(13);
    for (int i = 0; i < 61; i++) jobs_tick();
    level = 2, done = 0;
    const JobRef later = job_push(work, true, 14), translation = job_push(work), little = job_push(work, false, 15, true);
    job_wait(translation), job_wait(little);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK(done == 2 && !job_done(later) && job_held(later) && !job_held(held[0]));
    const auto from = std::chrono::steady_clock::now();
    CHECK(!job_wait_most(later, 8) && std::chrono::steady_clock::now() - from < std::chrono::seconds(1));   // (no wait for it)
    std::atomic<bool> idled{false};
    job_push_idle([&] { idled = true; });
    level = 1;   // (4,700 MB, a minute-old one beside it: 24 MB more than the 300 it leaves)
    CHECK(job_wait_most(later, 8) && !job_held(later));
    level = 2, idled = false;
    job_push_idle([&] { idled = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(!idled);   // (nor one made ahead)
    level = 0, release = true;
    for (const JobRef& j : held) job_wait(j);
    for (int t = 0; !idled && t < 500; t++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(idled);
    level = 2, done = 0;   // (nothing beside it that will ever give memory back: it waits, room is asked for, and then it begins)
    const JobRef owl = job_push(work, true, 16);
    for (int i = 0; i < 2; i++) jobs_tick();
    CHECK(!jobs_starved());
    for (int i = 2; i < 19; i++) jobs_tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK(jobs_starved() && job_held(owl) && !job_done(owl));
    jobs_tick();
    CHECK(job_wait_most(owl, 8));
    // (a Series S had 498 waiting for forty minutes, at 4,933 to 4,949 MB: 200 MB counted for each, whatever its size, and 20 s more for
    // each next one. Now each by its size, and the next two seconds after the one before)
    in_use = 4940;
    std::vector<JobRef> many;
    for (int i = 0; i < 3; i++) many.push_back(job_push(work, false, 20 + i, false, 82 * 1024));
    const JobRef largest = job_push(work, false, 17, false, 140 * 1024);
    CHECK(job_held(many[0]) && job_held(largest));
    const auto made = [&] { return std::count_if(many.begin(), many.end(), [](const JobRef& j) { return job_done(j); }); };
    for (int s = 0; s < 8 && made() < 3; s++) {   // (seconds: a tick each, and time for what may begin to)
        jobs_tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        CHECK(made() <= (s + 1) / 2);
    }
    CHECK(made() == 3 && !job_done(largest) && job_held(largest) && jobs_starved());
    in_use = 4920;   // (as the largest are counted: 200 MB under what the console allows)
    for (int i = 0; i < 3; i++) jobs_tick();
    CHECK(job_wait_most(largest, 4));
    jobs_tick();
    CHECK(!jobs_starved());
    // (room again: what waits next, once it is short, waits all of its time)
    in_use = 4940;
    const JobRef anew = job_push(work, false, 18, false, 82 * 1024);
    for (int i = 0; i < 3; i++) jobs_tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK(job_held(anew));
    in_use = 0, level = 0;
    job_wait(anew);
    CHECK(pressure_takes(0) == 200 && pressure_takes(33 * 1024) == 113 && pressure_takes(82 * 1024) == 162 && pressure_takes(400 * 1024) == 200);
    CHECK(pressure_waited_next(19) == 0 && pressure_waited_next(20) == 18 && pressure_waited_next(500) == 18);
    GiveHelps give;
    const int64_t second = 1'000'000'000;
    CHECK(give.may(second));
    give.gave(4980, 4940, second);   // (40 MB came back: some more may go)
    CHECK(give.may(second));
    give.gave(4970, 4970, 2 * second);
    CHECK(!give.may(3 * second) && !give.may(61 * second) && give.may(62 * second));
    give.gave(4960, 4985, 70 * second);   // (what else runs took more than they gave)
    CHECK(!give.may(100 * second) && give.may(130 * second));
    NoRoom no;
    const int64_t ms = 1'000'000;
    CHECK(!no.waits(100, 200, 0));
    no.refused(100, 200, 5 * ms);
    CHECK(no.waits(100, 200, 6 * ms) && no.waits(100, 300, 104 * ms));
    CHECK(!no.waits(100, 150, 6 * ms) && !no.waits(150, 200, 6 * ms));   // (less than was refused; another range)
    CHECK(!no.waits(100, 200, 105 * ms));
    int tries = 0;
    for (int64_t t = 0; t < 1000; t++)   // (a second of draws, each a millisecond, with no room all along)
        if (!no.waits(100, 200, t * ms)) tries++, no.refused(100, 200, t * ms);
    CHECK(tries == 10);
    for (uint64_t i = 0; i < 5000; i++) no.refused(i * 2, i * 2 + 1, 2000 * ms);
    CHECK(no.waits(9998, 9999, 2001 * ms) && no.waits(0, 1, 2001 * ms));
    // (two stuck large pipelines at level 0, 3857 MB: a 2nd/3rd large one waits while small and translation finish; then it runs)
    CHECK(pressure_another_large(4100, 0, 9));
    CHECK(pressure_another_large(4100, 5024, 0));
    CHECK(pressure_another_large(3800, 5024, 1));
    CHECK(!pressure_another_large(3857, 5024, 1));
    CHECK(!pressure_another_large(3857, 5024, 2));
    CHECK(!pressure_another_large(4500, 5024, 1));
    CHECK(pressure_another_large(3200, 5024, 2));
    {
        in_use = 3857, level = 0;
        std::atomic<bool> go{false};
        std::atomic<int> started{0};
        auto block_large = [&] {
            started++;
            while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        };
        const JobRef l1 = job_push(block_large, false, 101, false, 102400);
        for (int t = 0; started < 1 && t < 500; t++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(started == 1);
        for (int i = 0; i < 3; i++) jobs_tick();   // (becomes stuck, slow_large_jobs() == 1)
        const JobRef l2 = job_push([] {}, false, 102, false, 97 * 1024);
        const JobRef sm = job_push([] {}, false, 104, true, 8 * 1024);
        const JobRef tr = job_push([] {}, false, 0, false, 0);
        CHECK(job_wait_for(sm, 1000));
        CHECK(job_wait_for(tr, 1000));
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(!job_done(l2));
        go = true;
        job_wait(l1);
        CHECK(job_wait_for(l2, 2000));
        // (at level 3, even a small pipeline waits for memory instead of entering XBSC_XS.dll past the limit)
        in_use = 5073, level = 3;
        const JobRef sm3 = job_push([] {}, false, 105, true, 4 * 1024);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(!job_done(sm3) && job_held(sm3) && !job_wait_most(sm3, 2, true));
        in_use = 0, level = 0;
        CHECK(job_wait_for(sm3, 2000));
    }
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
    (t / "d3d_crumbs.h").write_text((ROOT / "gpu/d3d12/d3d_crumbs.h").read_text(encoding="utf-8"), encoding="utf-8")
    (t / "d3d_pressure.h").write_text((ROOT / "gpu/d3d12/d3d_pressure.h").read_text(encoding="utf-8"), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-pthread", "-I", str(t), str(t / "t.cpp"), str(t / "d3d_jobs.cpp"), "-o",
                    str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True, timeout=60)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("the renderer's workers near the memory limit: " + (r.stdout + r.stderr).strip())
print("near the memory limit the renderer makes one shader at a time, and a shader that never ends holds up nothing for long")

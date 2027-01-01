// (longshot) The Direct3D 12 back end's workers: threads that make what a draw needs while the replay goes on, the back half
// of a translation (each stage's SPIR-V, then Mesa's DXIL) and pipelines (docs/d3d12.md section 3.6). At a first visit to an
// area these held the game's thread for 80 to 120 s, one at a time: Mesa's DXIL was 93% of a translation's time and needs
// nothing of the game's state, and a pipeline only its program's DXIL.
//
// A job runs once: on a worker, oldest first (an urgent one ahead of the rest), or on the thread that waits for it while no
// worker has started it (taken out of the queue, as the Vulkan back end's jobs_wait does, gpu/vk/vk_jobs.cpp), so a wait never
// waits behind the jobs queued before it. One a worker has started is waited for. job_wait_for waits a while and never runs one
// here (the Vulkan back end's jobs_wait_for): what a dispatch that may be left out does. job_hurry moves a job no worker has
// started ahead of the rest, as an urgent one: a dispatch's pipeline started early, behind the translations queued.
//
// Of the pipelines nothing waits for, the one the picture misses most goes first (job_asked: a draw was left out for want of it), not
// the oldest: a Series S near its memory limit made one at a time for minutes, those of rooms long left before those of the one
// the player stood in. What was not asked for of late goes last, and one no draw came to yet between them (job_wanted_most).
//
// The idle lane (job_push_idle): work nothing waits for, which a worker takes only when no job is queued, kIdleMost of them at
// a time (one while the game asks for jobs), at the lowest priority: the graphics pipelines made again from their shaders after the pipeline store's blob made
// them (docs/d3d12.md section 3.7), some of which the driver compiles for seconds.
//
// job_wait_most waits so many seconds at most: a driver's compiler that never comes back takes one draw, not the picture. It never
// runs the job here: the console's replay thread stood in the driver's compiler for good that way (issue 29).
//
// A compiler that never comes back takes no worker either (jobs_tick, once a second; RX_D3D12_STUCK_S): the job's thread is left to
// it, at the lowest priority, and another takes its place. Three such programs held all three of the console's workers, and nothing
// was made after them. A job of a program that is not done after a minute is told to endless_add (d3d_crumbs.h): the next runs of
// this build do not ask for it. So is the one longest in the compiler when the memory runs out (pressure_blames): the console may
// close the app before the minute is over, and the next run came to the same program with nothing known of it (issue 32).
//
// A small pipeline the replay waits for gets a thread of its own when no worker is free within a quarter of a second (run_apart): three large
// culling programs held the workers for 11 to 18 s, and the picture stood still 8 s for one of 2,536 bytes queued behind them.
//
// As many workers make something at a time as the console's memory limit leaves room for (d3d_pressure.h), one near it: three
// large shaders at once took the hundreds of MB that were left. A small pipeline takes far less, and goes beside them, ahead of a large
// one that has to wait (pressure_small). With almost none left no large one begins at all (pressure_holds), and no wait is for it.
#include "d3d_crumbs.h"
#include "d3d_internal.h"
#include "d3d_pressure.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <system_error>
#include <thread>
#include <vector>

namespace d3d {

struct Job {
    std::function<void()> run;
    std::atomic<int> state{0};   // 0 queued, 1 running, 2 done (release: what it made is there)
    void* worker = nullptr;      // (jobs_mu) while a worker runs it: that thread's handle, for a wait to raise it
    uint64_t program = 0;        // whose pipeline it makes (0: not a pipeline's)
    bool small = false;          // a small pipeline's (kSmallPipe)
    size_t bytes = 0;            // of the pipeline's DXIL (0: not known)
    uint64_t from_mb = 0, most_mb = 0;   // (jobs_mu) the memory in use as it began, and the most since (jobs_tick)
    bool first = false;          // (jobs_mu) ahead of the rest whatever the others are asked for: urgent, or a thread waits for it
    std::atomic<uint32_t> asked{0};    // the draws left out for want of it
    std::atomic<int64_t> asked_ms{0};  // when the last of them was
    std::atomic<uint32_t> asked_since{0};   // (work_report's window)
    std::atomic<int64_t> waited_since_ns{0};   // (work_report's window)
    std::atomic<uint32_t> wait_reasons_since{0};   // (work_report's window: memory hold, worker stall or compile)
    std::atomic<int64_t> oldest_wait_ms{0};   // (steady clock: when the oldest ask or wait for it began)
    std::atomic<bool> listed{false};   // in wait_jobs, for work_report
    int seconds = 0;             // (jobs_mu) how long a worker has run it (jobs_tick)
    bool stuck = false;          // (jobs_mu) for too long: it counts no more as made now
    bool replaced = false;       // (jobs_mu) and another worker took its thread's place, which ends with the job
    bool blamed = false;         // (jobs_mu) the memory ran out while it was the one longest in the compiler
};

namespace {

std::mutex jobs_mu;
std::condition_variable queued_cv;   // (jobs_mu) a job queued
std::condition_variable done_cv;     // (jobs_mu) a job done
std::deque<JobRef> queue;            // (jobs_mu) the jobs no thread has started, oldest first
int workers = -1;                    // (jobs_mu) started at the first push
int leaving = 0;                     // (jobs_mu) those that end as they are free (job_workers_set)
std::deque<std::function<void()>> idle;   // (jobs_mu) the idle lane's work not started, oldest first
int idle_running = 0;                     // (jobs_mu)
int making = 0;                           // (jobs_mu) the workers making a job's
int making_small = 0;                     // (jobs_mu) those of them making a small pipeline
int making_large = 0;                     // (jobs_mu) those of them making a large pipeline
bool gave_up = false;                     // (jobs_mu) a wait of job_wait_most's ended without its job
std::vector<JobRef> running;              // (jobs_mu) the jobs workers run
std::vector<JobRef> wait_jobs;            // (jobs_mu) pipeline jobs asked for or waited on, for work_report
int replaced = 0;                         // (jobs_mu) the workers started in place of one that is stuck, at once
int stuck = 0;                            // (jobs_mu) the workers that are
bool apart = false;                       // (jobs_mu) a small job has a thread of its own (run_apart), one at a time
constexpr int kEndless = 60;              // (seconds: a program's pipeline not made by then is not asked for again)
constexpr int kLaterWait = 8;             // (seconds a wait lasts once one ended without its job: the console's large ones take 4 to 6)
constexpr int kIdleMost = 2;              // (the idle lane's work running at once: the other workers stay free for jobs)
constexpr std::chrono::seconds kIdleAlone{5};
std::chrono::steady_clock::time_point asked_at{};   // (jobs_mu) the last job pushed

bool is_large(const Job& j) { return j.program && !j.small; }

/// (jobs_mu) How much of the idle lane's work may run at once now: one while jobs are made, and until none was asked for in kIdleAlone.
/// A scene's load leaves the queue empty for a moment again and again, and two that take up to 30 s left it one worker of three
int idle_most() {
    return making || !queue.empty() || std::chrono::steady_clock::now() - asked_at < kIdleAlone ? 1 : kIdleMost;
}

/// (jobs_mu) The stuck jobs that may end yet: those past kEndless hold nothing back
int slow_jobs() {
    return !stuck ? 0 : (int)std::count_if(running.begin(), running.end(), [](const JobRef& j) { return j->stuck && j->seconds < kEndless; });
}

/// (jobs_mu) The stuck large pipelines that may end yet
int slow_large_jobs() {
    return !stuck ? 0
                  : (int)std::count_if(running.begin(), running.end(),
                                       [](const JobRef& j) { return is_large(*j) && j->stuck && j->seconds < kEndless; });
}

/// (jobs_mu) The seconds large pipelines have waited for memory with none begun (jobs_tick), 0 while none does
int held_s = 0;
std::atomic<bool> starved{false};   // (pressure_starved of it, for who has memory to give)

/// (jobs_mu held) Whether no large pipeline begins now, for want of memory (pressure_holds): one of so many bytes, or (0) of the largest.
/// A job's is one unless it is small. A job with no program is a translation, whose memory is its own few MB and Mesa's
struct LargeHeld {
    uint64_t used = process_memory_mb(), limit = memory_limit_mb();
    int endless = (int)std::count_if(running.begin(), running.end(), [](const JobRef& j) { return j->stuck && j->seconds >= kEndless; });
    bool operator()(size_t bytes) const { return on() && pressure_holds(used, limit, endless, held_s, pressure_takes(bytes)); }
    /// Whether those that waited no time yet are held
    bool short_of_memory() const { return on() && pressure_holds(used, limit, endless); }
    static bool on() {
        static const bool set = env_int("RX_D3D12_LARGE_HOLD", 1) != 0;
        return set;
    }
};
bool large_held(size_t bytes = 0) { return LargeHeld{}(bytes); }

enum : uint32_t { kWaitWhyCompile = 1u, kWaitWhyMemoryHold = 2u, kWaitWhyWorkerStall = 4u };

int64_t wait_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void note_wait(const JobRef& j, uint32_t reason, int64_t start_ms) {
    if (!j || !j->program) return;
    j->wait_reasons_since.fetch_or(reason, std::memory_order_relaxed);
    int64_t current = j->oldest_wait_ms.load(std::memory_order_relaxed);
    while (current == 0 || start_ms < current) {
        if (j->oldest_wait_ms.compare_exchange_weak(current, start_ms, std::memory_order_relaxed)) break;
    }
}

/// (jobs_mu held) j waits for memory if no worker may begin it
bool job_held_locked(const JobRef& j) {
    if (!j || !j->program) return false;
    if (j->state.load(std::memory_order_relaxed) != 0) return false;
    if (memory_level() >= 3) return true;
    return is_large(*j) && large_held(j->bytes);
}

/// (jobs_mu held) j waits for memory if no worker may begin it, for a stalled worker if its own worker is stuck or every worker is
/// busy beside one, and otherwise for the compiler (running, or queued for a free worker).
uint32_t wait_reason_locked(const JobRef& j) {
    if (job_held_locked(j)) return kWaitWhyMemoryHold;
    const int state = j->state.load(std::memory_order_relaxed);
    if (state == 1) return j->stuck ? kWaitWhyWorkerStall : kWaitWhyCompile;
    if (state == 0 && stuck > 0 && making + stuck >= workers) return kWaitWhyWorkerStall;
    return kWaitWhyCompile;
}

/// (jobs_mu held) j counts as one being made (n: 1) or no more (-1)
void count_made(const Job& j, int n) {
    making += n;
    if (j.small) making_small += n;
    if (is_large(j)) making_large += n;
}

void run_here(Job& j) {
    j.run();
    j.run = nullptr;   // (what it holds let go here, not when the last reference goes)
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        j.worker = nullptr;
        j.state.store(2, std::memory_order_release);
    }
    done_cv.notify_all();
}

/// (jobs_mu held) j is this thread's to run, no longer queued
void job_begins(const JobRef& j, void* self) {
    if (is_large(*j)) held_s = pressure_waited_next(held_s), starved = pressure_starved(held_s);   // (the next one waits its own time)
    count_made(*j, 1);
    j->state.store(1, std::memory_order_relaxed);
    j->from_mb = j->most_mb = memory_limit_mb() ? process_memory_mb() : 0;
    j->worker = self;
    running.push_back(j);
}

/// j has run: whether its thread ends with it, another having taken its place
bool job_ended(const JobRef& j) {
    bool ends = false;
    uint64_t from = 0, most = 0;
    int seconds = 0;
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        if (is_large(*j)) from = j->from_mb, most = (std::max)(j->most_mb, process_memory_mb()), seconds = j->seconds;
        running.erase(std::find(running.begin(), running.end(), j));
        if (j->stuck) stuck--;
        else count_made(*j, -1);
        if (j->replaced) ends = true, replaced--;
    }
    if (j->program && (j->seconds >= kEndless || j->blamed)) endless_drop(j->program);   // (it did end)
    // (all that anything took meanwhile is in it: many of them say what a large one takes, pressure_takes)
    static std::atomic<int> told{0};
    if (from && told.fetch_add(1, std::memory_order_relaxed) < 40)
        logf("d3d12: a pipeline of %zu KB of DXIL was made in some %d s: %llu MB in use as it began, %llu at most meanwhile (it was given %llu)",
             j->bytes / 1024, seconds, (unsigned long long)from, (unsigned long long)most, (unsigned long long)pressure_takes(j->bytes));
    if (is_large(*j)) queued_cv.notify_all();
    return ends;
}

/// A thread of run, on its own. false: the system had no room for one (std::thread throws then, which closed the app)
template <class Run>
bool thread_started(Run run) {
    try {
        std::thread(std::move(run)).detach();
        return true;
    } catch (const std::system_error& e) {
        static std::atomic<int> told{0};
        if (told++ < 8) logf("d3d12: the system gives no thread for a worker (%s): the others go on", e.what());
        return false;
    }
}

/// (jobs_mu held) A thread for j alone, which is queued: one more than the workers, so counted as one started in a stuck one's place
void run_apart(const JobRef& j) {
    const auto at = std::find(queue.begin(), queue.end(), j);
    if (at == queue.end()) return;
    queue.erase(at);
    apart = true;
    j->replaced = true, replaced++;
    job_begins(j, nullptr);   // (at the priority a thread starts with, the game's threads': the replay waits for it)
    const bool started = thread_started([j] {
        thread_named(L"worker");
        run_here(*j);
        (void)job_ended(j);
        {
            std::lock_guard<std::mutex> g(jobs_mu);
            apart = false;
        }
        queued_cv.notify_all();   // (it counted as one being made)
    });
    if (started) return;
    apart = false, count_made(*j, -1), replaced--;   // (the next free worker's, as before)
    running.pop_back();
    j->replaced = false;
    j->state.store(0, std::memory_order_relaxed);
    j->first = true;
    queue.push_front(j);
}

std::atomic<int64_t> newest_ask_ms{0};   // the last draw left out for want of any pipeline
/// A small one's asks count so many times: a tester's 365 took 0.2 to 0.6 s when small and 1 to 5 s when not, with 98 waiting as a rule
/// and 762 at most. The many small ones give the picture back sooner, and a large one that much is missing of still goes first
constexpr uint64_t kSmallCounts = 8;
constexpr int64_t kOfLateMs = 2000;      // (of the newest one's time, not of now: the picture stands still while a draw waits)

/// (jobs_mu held) The queued job to make first, a small one alone if only_small, no large pipeline if none may
/// begin but the ones there is room for (held), or when no_more_large keeps another large one behind active ones: the queue's front,
/// unless that is a pipeline nothing waits for; of those that lead the queue then, the one most draws were left out for, if any was
/// of late. A translation keeps its place: they are not looked past
std::deque<JobRef>::iterator job_wanted_most(bool only_small, const LargeHeld& held, bool no_more_large = false, bool no_pipes = false) {
    const int64_t newest = newest_ask_ms.load(std::memory_order_relaxed);
    auto best = queue.end();
    uint64_t most = 0;
    for (auto it = queue.begin(); it != queue.end(); ++it) {
        const Job& j = **it;
        const bool in_line = j.first || !j.program;   // (as it came)
        if (in_line && best != queue.end()) break;
        if ((only_small && !j.small) || (no_pipes && j.program) || (is_large(j) && (no_more_large || held(j.bytes)))) continue;
        if (in_line) return it;
        // (1: asked for once and no more; 2: not yet; above: how often)
        const uint32_t asked = j.asked.load(std::memory_order_relaxed);
        const uint64_t rank = !asked ? 2 : newest - j.asked_ms.load(std::memory_order_relaxed) > kOfLateMs ? 1 : 2 + asked * (j.small ? kSmallCounts : 1);
        if (rank > most) most = rank, best = it;   // (the oldest of those alike)
    }
    return best;
}

/// (jobs_mu held) The queued job this worker may make now, by the memory that is left: the first, or a small one behind it that has room
/// where the first has none; the queue's end when there is none
std::deque<JobRef>::iterator job_next(int level, int slow) {
    if (queue.empty()) return queue.end();
    const LargeHeld held;
    const uint64_t used = process_memory_mb(), limit = memory_limit_mb();
    const bool no_pipes = level >= 3;
    const bool no_more_large = !pressure_another_large(used, limit, making_large + slow_large_jobs());
    const auto next = job_wanted_most(false, held, no_more_large, no_pipes);
    if (next == queue.end()) return next;   // (pipelines held for memory)
    const int large = making - making_small;
    // (the small ones do not hold a large one back while there is room: always one more of them, it would never begin)
    const int against = level >= 2 || (*next)->small ? making : large;
    if (pressure_making(level, true, against, idle_running, slow) < pressure_workers(used, limit, slow, workers)) return next;
    if (no_pipes || !pressure_small(level, used, limit, large + idle_running, making_small, slow)) return queue.end();
    return job_wanted_most(true, held, no_more_large, no_pipes);
}

void worker() noexcept {   // (an exception a job lets out is named, d3d_ends.h, where the crash report has but its code)
    thread_named(L"worker");
    // (below the game's threads: a wait for a job a worker runs is the rare case, the game's frames are not)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    void* const self = thread_handle();
    for (;;) {
        JobRef j;
        std::function<void()> low;
        {
            std::unique_lock<std::mutex> lk(jobs_mu);
            for (;;) {
                const auto wanted = [] { return leaving > 0 || !queue.empty() || (!idle.empty() && idle_running < idle_most()); };
                while (!wanted()) {
                    if (idle.empty() || idle_running >= kIdleMost) queued_cv.wait(lk);
                    else queued_cv.wait_for(lk, std::chrono::milliseconds(500));   // (time alone lets the second begin: idle_most)
                }
                if (leaving > 0) {
                    leaving--;
                    queued_cv.notify_one();   // (what woke this one may have been a job)
                    return;
                }
                // (a job does not count the idle lane's: near the limit it waited for the one pipeline made ahead, up to 23 s)
                const int level = memory_level();
                const int slow = slow_jobs();
                if (const auto at = job_next(level, slow); at != queue.end()) {
                    j = std::move(*at);
                    queue.erase(at);
                    job_begins(j, self);
                    break;
                }
                if (queue.empty() && !large_held() && pressure_making(level, false, making, idle_running, slow) <
                                         pressure_workers(process_memory_mb(), memory_limit_mb(), slow, workers)) {
                    low = std::move(idle.front());
                    idle.pop_front();
                    idle_running++;
                    break;
                }
                queued_cv.wait_for(lk, std::chrono::milliseconds(100));   // (until the one ends, or there is room again)
            }
        }
        if (j) {
            run_here(*j);
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   // (a wait may have raised it: hurry_worker)
            if (job_ended(j)) return;
            continue;
        }
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        low();
        low = nullptr;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        {
            std::lock_guard<std::mutex> g(jobs_mu);
            idle_running--;
        }
        queued_cv.notify_one();   // (the next of the idle lane's, when no job is queued)
    }
}

/// (jobs_mu held) A thread waits for j, which a worker runs: at the game's threads' priority until it is done. Below it, the
/// game's threads, more of them than a console has processors, kept it from running while the picture waited for it
void hurry_worker(const Job& j) {
    if (j.worker) SetThreadPriority(j.worker, THREAD_PRIORITY_NORMAL);
}

/// RX_D3D12_WORKERS, else half the CPU's threads, 8 at most (the game's own threads take the rest)
int workers_wanted() {
    const int set = env_int("RX_D3D12_WORKERS", -1);
    if (set >= 0) return std::min(set, 64);
    return (int)std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
}

/// (jobs_mu held) The workers, started at the first push
void workers_start() {
    if (workers >= 0) return;
    workers = workers_wanted();
    int started = 0;
    while (started < workers && thread_started(worker)) started++;
    workers = started;   // (none: each job is made where it is pushed)
    logf("d3d12: %d workers make programs' DXIL and pipelines while the replay goes on (RX_D3D12_WORKERS)", workers);
}

}  // namespace

JobRef job_push(std::function<void()> run, bool urgent, uint64_t program, bool small, size_t bytes) {
    auto j = std::make_shared<Job>();
    j->run = std::move(run);
    j->program = program;
    j->small = small;
    j->bytes = bytes;
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        workers_start();
        asked_at = std::chrono::steady_clock::now();
        if (workers > 0) {
            j->first = urgent;
            if (urgent) queue.push_front(j);   // (the next free worker's, ahead of the jobs queued before it)
            else queue.push_back(j);
            queued_cv.notify_one();
            return j;
        }
        j->state.store(1, std::memory_order_relaxed);
    }
    run_here(*j);   // (no workers: made here, now, as before them)
    return j;
}

/// (any thread) Add j to work_report's list, once: the first ask or wait for its pipeline
void list_wait_job(const JobRef& j) {
    if (!j || !j->program || j->listed.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> g(jobs_mu);
    if (j->listed.load(std::memory_order_relaxed)) return;
    wait_jobs.push_back(j);
    j->listed.store(true, std::memory_order_relaxed);
}

void job_push_idle(std::function<void()> run) {
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        workers_start();
        if (workers > 0) {
            idle.push_back(std::move(run));
            queued_cv.notify_one();
            return;
        }
    }
    run();   // (no workers: here, now)
}

bool job_done(const JobRef& j) {
    return !j || j->state.load(std::memory_order_acquire) == 2;
}

static thread_local int ran_in_wait = 0;   // (job_wait running the job it waits for on this thread)

bool job_wait_most(const JobRef& j, int seconds, bool small) {
    if (job_done(j)) return true;
    std::unique_lock<std::mutex> lk(jobs_mu);
    const auto done = [&] { return j->state.load(std::memory_order_relaxed) == 2; };
    if (j->state.load(std::memory_order_relaxed) == 0 && seconds <= 0) {   // (no worker has it: taken out of the queue and run here)
        const auto at = std::find(queue.begin(), queue.end(), j);
        if (at != queue.end()) queue.erase(at);
        j->state.store(1, std::memory_order_relaxed);
        lk.unlock();
        ran_in_wait++;
        run_here(*j);
        ran_in_wait--;
        return true;
    }
    if (!j->stuck) hurry_worker(*j);
    j->first = true;
    if (const auto at = std::find(queue.begin(), queue.end(), j); at != queue.end() && at != queue.begin())
        queue.erase(at), queue.push_front(j);   // (the next free worker's: this thread does not make it)
    if (seconds <= 0) return done_cv.wait(lk, done), true;
    // (once one never came back, the next are waited for a shorter time. In whole seconds: a console that stops the app stops
    // this thread too, and the time it was stopped is one of them at most)
    const auto beside = [&] {
        if (small && !apart && j->state.load(std::memory_order_relaxed) == 0 &&
            pressure_apart(process_memory_mb(), memory_limit_mb(), making - making_small + idle_running))
            run_apart(j);
    };
    if (small && done_cv.wait_for(lk, std::chrono::milliseconds(250), done)) return true;   // (a wait may be of one second alone)
    beside();
    for (int s = gave_up ? std::min(seconds, kLaterWait) : seconds; s > 0; s--) {
        // (none begins it for now: what draws with it is left out, and the picture goes on)
        if (j->program && j->state.load(std::memory_order_relaxed) == 0 &&
            (memory_level() >= 3 || (is_large(*j) && large_held(j->bytes))))
            return false;
        if (done_cv.wait_for(lk, std::chrono::seconds(1), done)) return true;
        beside();
    }
    gave_up = true;
    return false;
}

bool job_held(const JobRef& j) {
    if (job_done(j) || !j->program) return false;
    std::lock_guard<std::mutex> g(jobs_mu);
    return job_held_locked(j);
}

const char* pipeline_wait_reason_name(uint32_t bits) {
    if (bits & kWaitWhyMemoryHold) return "memory hold";
    if (bits & kWaitWhyWorkerStall) return "worker stall";
    return "compile";
}

void job_wait(const JobRef& j) { (void)job_wait_most(j, 0, false); }

bool job_run_in_wait() { return ran_in_wait > 0; }

bool job_wait_for(const JobRef& j, int ms) {
    if (job_done(j)) return true;
    std::unique_lock<std::mutex> lk(jobs_mu);
    return done_cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return j->state.load(std::memory_order_relaxed) == 2; });
}

void job_hurry(const JobRef& j) {
    if (job_done(j)) return;
    std::lock_guard<std::mutex> g(jobs_mu);
    if (j->state.load(std::memory_order_relaxed) != 0) return;   // (a worker or a wait has it)
    j->first = true;
    const auto at = std::find(queue.begin(), queue.end(), j);
    if (at == queue.end() || at == queue.begin()) return;
    queue.erase(at);
    queue.push_front(j);   // (the next free worker's, as an urgent push)
}

void job_asked(const JobRef& j) {
    if (job_done(j)) return;
    list_wait_job(j);
    const int64_t ms = wait_now_ms();
    uint32_t reason;
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        reason = wait_reason_locked(j);
    }
    note_wait(j, reason, ms);
    j->asked_ms.store(ms, std::memory_order_relaxed);
    j->asked.fetch_add(1, std::memory_order_relaxed);
    j->asked_since.fetch_add(1, std::memory_order_relaxed);
    newest_ask_ms.store(ms, std::memory_order_relaxed);
}

void job_waited(const JobRef& j, int64_t ns) {
    if (!j || !j->program || ns <= 0) return;
    list_wait_job(j);
    const int64_t end = wait_now_ms();
    uint32_t reason;
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        reason = wait_reason_locked(j);
    }
    note_wait(j, reason, end - ns / 1'000'000);
    j->waited_since_ns.fetch_add(ns, std::memory_order_relaxed);
}

size_t pipeline_waits_take_details(uint64_t* programs, uint32_t* asked, int64_t* waited_ns, size_t* bytes, size_t most,
                                   uint32_t* reasons, int64_t* oldest_age_ms) {
    struct Entry {
        uint64_t program;
        uint32_t asked;
        int64_t waited_ns;
        size_t bytes;
        uint32_t reasons;
        int64_t oldest_ms;
    };
    const int64_t now = wait_now_ms();
    std::vector<Entry> entries;
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        size_t kept = 0;
        for (size_t i = 0; i < wait_jobs.size(); ++i) {
            const JobRef& j = wait_jobs[i];
            const uint32_t asks = j->asked_since.exchange(0, std::memory_order_relaxed);
            const int64_t waited = j->waited_since_ns.exchange(0, std::memory_order_relaxed);
            const uint32_t why = j->wait_reasons_since.exchange(0, std::memory_order_relaxed);
            if (asks || waited > 0) entries.push_back({j->program, asks, waited, j->bytes, why, j->oldest_wait_ms.load(std::memory_order_relaxed)});
            if (!job_done(j)) wait_jobs[kept++] = j;
        }
        wait_jobs.resize(kept);
    }
    if (!most || entries.empty()) return 0;
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.program < b.program; });
    std::vector<Entry> sums;
    for (const Entry& e : entries) {
        if (!sums.empty() && sums.back().program == e.program) {
            sums.back().asked += e.asked;
            sums.back().waited_ns += e.waited_ns;
            sums.back().bytes = std::max(sums.back().bytes, e.bytes);
            sums.back().reasons |= e.reasons;
            if (e.oldest_ms && (!sums.back().oldest_ms || e.oldest_ms < sums.back().oldest_ms)) sums.back().oldest_ms = e.oldest_ms;
        } else {
            sums.push_back(e);
        }
    }
    std::sort(sums.begin(), sums.end(), [](const Entry& a, const Entry& b) {
        if (a.waited_ns != b.waited_ns) return a.waited_ns > b.waited_ns;
        if (a.asked != b.asked) return a.asked > b.asked;
        return a.program < b.program;
    });
    const size_t n = std::min(most, sums.size());
    for (size_t i = 0; i < n; ++i) {
        if (programs) programs[i] = sums[i].program;
        if (asked) asked[i] = sums[i].asked;
        if (waited_ns) waited_ns[i] = sums[i].waited_ns;
        if (bytes) bytes[i] = sums[i].bytes;
        if (reasons) reasons[i] = sums[i].reasons;
        if (oldest_age_ms) oldest_age_ms[i] = sums[i].oldest_ms ? std::max<int64_t>(0, now - sums[i].oldest_ms) : 0;
    }
    return n;
}

size_t pipeline_waits_take(uint64_t* programs, uint32_t* asked, int64_t* waited_ns, size_t* bytes, size_t most) {
    return pipeline_waits_take_details(programs, asked, waited_ns, bytes, most, nullptr, nullptr);
}

void jobs_tick() {
    static const int most = env_int("RX_D3D12_STUCK_S", 0);
    if (most <= 0) return;
    struct Told {
        uint64_t program;
        int seconds;
        enum { late, endless, full, another } what;
    };
    std::vector<Told> told;
    size_t kept = 0, kept_least = 0, kept_most = 0;   // (the large pipelines that wait for memory: said twice a minute while there are any)
    const uint64_t used_mb = process_memory_mb(), limit_mb = memory_limit_mb();
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        for (const JobRef& j : running) {
            j->seconds++;
            j->most_mb = (std::max)(j->most_mb, used_mb);
            if (j->seconds == most) {
                j->stuck = true;
                stuck++, count_made(*j, -1);
                if (j->worker) SetThreadPriority(j->worker, THREAD_PRIORITY_LOWEST);
                told.push_back({j->program, j->seconds, Told::late});
            }
            if (j->seconds == kEndless && j->program) told.push_back({j->program, j->seconds, Told::endless});
        }
        size_t large = 0, least = SIZE_MAX, most_bytes = 0;
        for (const JobRef& j : queue)
            if (is_large(*j)) large++, least = (std::min)(least, j->bytes), most_bytes = (std::max)(most_bytes, j->bytes);
        static int told_s = 0;   // (held_s goes back as one begins)
        if (!large || !LargeHeld{}.short_of_memory()) held_s = told_s = 0;
        else if (held_s++, told_s++ % 30 == 0) kept = large, kept_least = least, kept_most = most_bytes;
        starved = pressure_starved(held_s);
        if (stuck && pressure_blames(used_mb, limit_mb)) {
            const auto at = std::max_element(running.begin(), running.end(), [](const JobRef& x, const JobRef& y) {
                return x->seconds < y->seconds;
            });
            if (Job& j = **at; j.stuck && j.program && !j.blamed) j.blamed = true, told.push_back({j.program, j.seconds, Told::full});
        }
        // (each second, not only as one gets stuck: one kept back near the limit is replaced once there is room again)
        for (const JobRef& j : running) {
            if (!j->stuck || j->replaced ||
                !pressure_replaces(used_mb, limit_mb, stuck, workers + replaced - stuck, replaced))
                continue;
            if (!thread_started(worker)) break;   // (asked for again in a second)
            j->replaced = true, replaced++;
            told.push_back({j->program, j->seconds, Told::another});
        }
    }
    if (kept)
        logf("d3d12: %zu large pipelines wait for memory (RX_D3D12_LARGE_HOLD), of %zu to %zu KB, %llu MB in use of %llu: what draws with "
             "them is left out until there is room, which the picture's older textures make", kept, kept_least / 1024, kept_most / 1024,
             (unsigned long long)used_mb, (unsigned long long)limit_mb);
    for (const Told& t : told) {
        if (t.what == Told::another)
            logf("d3d12: another worker takes the place of program %016llx's (RX_D3D12_STUCK_S); %llu MB in use", (unsigned long long)t.program,
                 (unsigned long long)used_mb);
        else if (t.what == Told::late)
            logf("d3d12: a worker has made one thing for %d s (program %016llx); %llu MB in use", t.seconds, (unsigned long long)t.program,
                 (unsigned long long)used_mb);
        else if (t.what == Told::endless)
            endless_add(t.program, "is not made after a minute");
        else
            endless_add(t.program, "was being made as the memory ran out");
    }
    queued_cv.notify_all();   // (one that was held back for the job that is stuck)
}

bool jobs_starved() { return starved.load(std::memory_order_relaxed); }

size_t jobs_waiting() {
    std::lock_guard<std::mutex> g(jobs_mu);
    return queue.size();
}

int jobs_running() {
    std::lock_guard<std::mutex> g(jobs_mu);
    return making + idle_running + slow_jobs();
}

int job_workers() {
    std::lock_guard<std::mutex> g(jobs_mu);
    return workers;
}

void job_workers_set(int n) {
    {
        std::lock_guard<std::mutex> g(jobs_mu);
        workers_start();
        if (workers <= 0) return;   // (RX_D3D12_WORKERS=0: each job is made where it is pushed)
        n = n > 0 ? std::min(n, 64) : workers_wanted();
        for (; workers < n; workers++) {
            if (leaving > 0) leaving--;
            else if (!thread_started(worker)) break;
        }
        if (workers > n) leaving += workers - n, workers = n;
    }
    queued_cv.notify_all();
}

}  // namespace d3d

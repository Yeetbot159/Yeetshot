"""Near the console's memory limit a pipeline waits for the memory it takes itself, and not for 5 s again after a wait that brought none
(gpu/d3d12/d3d_retry.h, d3d_texture.cpp pipeline_memory). Each was waited for with 64 MB, whatever its size: with 51 MB left, every one
took 5.1 s at the end of a Series S's session, those of 4 KB too, and the picture stood still for 21.7 s
(https://github.com/yeetbot159/yeetshot/issues/59).
One there was no memory for is made later, when something draws with it and there is some (d3d_draw.cpp pipe_job, pipe_again): it stayed
without a pipeline, and what draws with it was missing until the app was started again.

    python -I -B tests/test_d3d12_pipeline_memory.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block  # noqa: E402
RUN_ALL_ARGS = ["--cxx", "{cxx}"]

p = argparse.ArgumentParser()
p.add_argument("--cxx", default="g++")
a = p.parse_args()

texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
# (pipe_again and a masked clear only ask, and wait for nothing: a clear with no memory for its pipeline is tried again at the next)
asks = ("memory_there(pipeline_bytes(pe->bytes), 0)", "memory_there(pipeline_bytes(vertex.p.stages[0].dxil.size() + fs.p.stages[0].dxil.size()), 0)")
if any(draw.count(s) != 1 for s in asks) or draw.count("memory_there(") != len(asks) or draw.count("pipeline_memory(") != 3 or draw.count("if (!pipeline_memory(") != 3:
    raise SystemExit("FAIL: a pipeline is not guarded by pipeline_memory() (d3d_draw.cpp)")

gets = ("return pipe_again(it->second.get());", 2), ("return st_pipes_memo++, pipe_again(pe);", 1), ("job_push(pipe_job(pe, [pe, d", 2)
for text, n in gets:
    if draw.count(text) != n:
        raise SystemExit(f"FAIL: {text} is not there {n} times: a pipeline put off for memory is not made again (d3d_draw.cpp)")

TEST = r"""
#include "d3d_retry.h"
#include <cstdio>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
using namespace d3d;
static size_t room = 0;   // (what the system has left)
static long waited = 0;   // (ms, all of the waits together)
bool d3d::memory_there(size_t bytes, int ms) {
    if (bytes <= room) return true;
    waited += ms;
    return false;
}
namespace d3d {
CUT
}
struct Job { bool done = false; };
using JobRef = std::shared_ptr<Job>;
struct Pipe {
    JobRef job;
    uint64_t program = 7;
    size_t bytes = 4096;
    bool late = false;
    std::function<bool()> make;
    int64_t skipped_at = 0;
};
constexpr size_t kSmallPipe = 32 * 1024;
static int64_t now_ns = 5'000'000'000;
static int64_t work_clock() { return now_ns; }
static int level = 0;
static int memory_level() { return level; }
static bool job_done(const JobRef& j) { return !j || j->done; }
static int pushed = 0;
static bool hold = false;             // (the workers are busy: the job stays queued)
static std::function<void()> queued;
static JobRef job_push(std::function<void()> f, bool, uint64_t, bool, size_t) {
    auto j = std::make_shared<Job>();
    pushed++;
    if (hold) { queued = std::move(f); return j; }
    f(), j->done = true;
    return j;
}
PIPES
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static bool last_ok = false;
static long of(size_t dxil) { const long before = waited; last_ok = pipeline_memory(dxil); return waited - before; }
static bool waited_ms_by_asking(long ms) { return ms != 0; }
int main() {
    CHECK(pipeline_bytes(0) == 8u << 20 && pipeline_bytes(4096) == 10u << 20 && pipeline_bytes(32 * 1024) == 24u << 20);
    CHECK(pipeline_bytes(200 * 1024) == kPipelineBytes && pipeline_bytes(~size_t{0}) == kPipelineBytes);
    room = 51u << 20;   // (5,069 of 5,120 MB in use)
    CHECK(of(3692) == 0 && last_ok && of(3952) == 0 && last_ok && of(17920) == 0 && last_ok && of(32 * 1024) == 0 && last_ok);   // (that player's, 5 s each)
    room = 0;
    CHECK(of(3692) == 5000 && !last_ok);
    for (int i = 0; i < 20; i++) CHECK(of(200 * 1024) == 250 && !last_ok);
    room = 100u << 20;
    CHECK(of(200 * 1024) == 0 && last_ok);
    room = 0;
    CHECK(of(3692) == 5000 && !last_ok);   // (memory was there meanwhile: worth a whole wait again)
    // one there is no memory for, asked for by a draw in each picture
    Pipe pe;
    int made = 0;
    bool given = false;   // (whether the driver's compiler has its room)
    pe.job = job_push(pipe_job(&pe, [&] { return given && ++made; }), false, 0, true, 0);
    CHECK(pushed == 1 && !made && pe.make);
    room = 1u << 30;
    CHECK(pipe_again(&pe) == &pe && pushed == 1);   // (not in the same second)
    now_ns += SkippedPipelines::kAgainNs;
    room = 0, waited = 0;
    for (int i = 0; i < 1000; i++) pipe_again(&pe);
    CHECK(pushed == 1 && !waited_ms_by_asking(waited));
    room = 1u << 30;
    CHECK((pipe_again(&pe), pushed) == 1);           // (none is looked at for a quarter of a second)
    now_ns += SkippedPipelines::kNoRoomNs, level = 3;
    CHECK((pipe_again(&pe), pushed) == 1);           // (at the limit itself none begins)
    now_ns += SkippedPipelines::kNoRoomNs, level = 0;
    CHECK((pipe_again(&pe), pushed) == 2 && !made && pe.make);   // (put off again: kept)
    now_ns += SkippedPipelines::kAgainNs, given = true, hold = true, pe.late = true;
    CHECK((pipe_again(&pe), pushed) == 3 && !pe.make && !pe.late && !job_done(pe.job));
    for (int i = 0; i < 10; i++) pipe_again(&pe);
    CHECK(pushed == 3);                              // (one at a time)
    queued(), pe.job->done = true;
    now_ns += SkippedPipelines::kAgainNs;
    CHECK((pipe_again(&pe), pushed) == 3 && made == 1 && !pe.make);
    puts("PASS: a pipeline waits for its own memory, and shortly once a wait brought none; one put off is made once there is memory");
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(TEST.replace("CUT", block(texture, "bool pipeline_memory(size_t dxil)"))
                             .replace("PIPES", block(draw, "std::function<void()> pipe_job(Pipe* pe") + "\n" + block(draw, "Pipe* pipe_again(Pipe* pe)")))
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o", str(t / "t")], check=True)
    sys.exit(subprocess.run([str(t / "t")], timeout=60).returncode)

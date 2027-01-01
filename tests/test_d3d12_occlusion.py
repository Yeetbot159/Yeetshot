"""Direct3D 12: the game's occlusion queries (RX_D3D12_OCC_QUERIES) never hide what may be in view, and say what is hidden.

The game draws an object's box into the depth alone and leaves the object out when no pixel of the box passed. A wrong 0 is an object that
vanishes, so a count is handed over only when every draw of the run had a query and the GPU's number for it is there; anything else stays
"visible" (4096), as the Vulkan back end has it. Run here, without a GPU, driver or game file:
- gpu/d3d12/d3d_occlusion.h: the queries' numbers go round the heap and none is given again before the GPU is past its list; a list copies
  out exactly the queries it began; a count whose query never ran, or was given to another draw since, is not known;
- a run that is not in one piece, or that is over its most, is not counted, and neither is one with a draw that had no query
  (d3d_occlusion.cpp occ_ask, occ_asked, cut from the source);
- the replay's report and the count after it (d3d_replay.cpp report, occ_reported, occ_count, cut from the source): a hidden box reads 0, a
  slot the game or a newer report wrote in the meantime is left alone.
- a box tested against a depth that may not be the game's (no target, one nothing was written to, a target refused in the last pictures)
  is not counted: near a console's memory limit the whole scene read as hidden.
That the GPU counts right is xbox/app/test/test_renderer.cpp's, which draws boxes.

python -I -B tests/test_d3d12_occlusion.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

replay = (D3D / "d3d_replay.cpp").read_text(encoding="utf-8")
queries = (D3D / "d3d_occlusion.cpp").read_text(encoding="utf-8")
cut = {
    "@REPORT@": between(replay, "std::mutex occ_mu;", "/// The part of a bound target that the game's clear reaches"),
    "@DEFERRED@": block(replay, "struct Deferred {") + ";",
    "@ASK@": block(queries, "void occ_ask(OccRun& run, bool colour, bool depth) {") + "\n" + block(queries, "void occ_asked() {"),
}

# (what each draw of the replay says of its depth, and where a target that was refused is noted)
asks = replay.count("occ_ask(q.occ, q.s.chmask.mask != 0, q.depth.t && q.depth.t->writes && !targets_refused_lately());")
if asks != 2 or replay.count("occ_ask(") != 2:
    sys.exit("d3d_replay.cpp: a draw's query does not look at whether its depth is the game's")
texture = (D3D / "d3d_texture.cpp").read_text(encoding="utf-8")
if "target_refused_at = targets_now + 1;" not in block(texture, "void target_not_made(uint64_t gpu, bool depth) {"):
    sys.exit("d3d_texture.cpp: a render target that is refused is not noted")
# (by the count of the memory, and by the driver, whose failure nothing noted: every box passes no test then, all reads hidden)
makes = block(texture, "Target* target_for(const nvn_tex* t) {")
makes = makes[makes.index("const bool pooled = pool_take("):]
if makes.count("target_not_made(t->gpu, depth)") != 4 or makes.count("nullptr;") != 4 or "return nullptr;" in makes.replace("target_not_made(t->gpu, depth);\n            return nullptr;", "").replace("target_not_made(t->gpu, depth);\n        return nullptr;", ""):
    sys.exit("d3d_texture.cpp: a way a render target is refused is not noted")

TEST = r'''
#include "d3d_depth_far.h"
#include "d3d_occlusion.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace d3d;
constexpr uint64_t NVN_COUNTER_WRITTEN = 1ull << 32;
enum { NVN_COUNTER_TYPE_TIMESTAMP = 0, NVN_COUNTER_TYPE_SAMPLES_PASSED = 1 };
struct nvn_p_counter { uint64_t type, addr; };
uint64_t memory[64];   // (the game's, by its address / 8)
struct Host {
    uint64_t ticks() { return clock += 1000; }
    int64_t now_ns() { return int64_t(clock); }
    void gpu_write(uint64_t at, const void* from, uint64_t n) { memcpy(reinterpret_cast<char*>(memory) + at, from, n); }
    void gpu_read(uint64_t at, void* to, uint64_t n) { memcpy(to, reinterpret_cast<char*>(memory) + at, n); }
    uint64_t clock = 1000;
} the_host, *host = &the_host;
uint64_t ts_anchor_ns;
void logf(const char*, ...) {}
int hidden_said, seen_said;   // (for a black flash's line)
void left_lately_note(const char* why) { (strstr(why, "hidden") ? hidden_said : seen_said)++; }
@DEFERRED@
struct Retire { std::vector<Deferred> ops; };
struct Queue { OccRun occ; };
OccRing ring;
bool occ_sum(uint64_t first, uint64_t n, uint64_t* out) { return ring.sum(first, n, out); }
@REPORT@
int level = 1;
int wanted() { return level; }
OccRun* asked;
@ASK@

constexpr uint64_t kSize = 8;
uint64_t words[kSize], gpu_done;
std::vector<std::pair<uint64_t, uint64_t>> copied;
uint64_t lists;
/// The open list goes to the GPU, which runs it and counts `each` for every query it copies out; done: and is past it
void send(uint64_t each, bool done = true) {
    lists++;
    ring.list_ends(lists, [&](uint64_t slot, uint64_t n) {
        copied.push_back({slot, n});
        NEED(n && slot + n <= kSize);
        for (uint64_t i = 0; i < n; i++) words[slot + i] = each;
    });
    if (done) gpu_done = lists;
}
bool take(uint64_t* q) { return ring.take([] { return gpu_done; }, q); }
/// One draw of a queue's run, as the replay and draw_one have it. has_query: it is drawn the usual way
void draw(OccRun& run, bool colour = false, bool has_query = true, bool depth = true) {
    occ_ask(run, colour, depth);
    uint64_t q = 0;
    if (asked && has_query && take(&q)) asked->took(q), asked = nullptr;
    occ_asked();
    NEED(!asked);
}
Queue q;
Retire r;
void reports(uint64_t at, uint64_t flags = 0) {
    const nvn_p_counter c{NVN_COUNTER_TYPE_SAMPLES_PASSED | flags, at};
    occ_reported(q, r, c, report(c));
}
void gpu_passed() {   // (apply)
    for (const Deferred& d : r.ops) {
        NEED(d.kind == Deferred::count);
        occ_count(d);
    }
    r.ops.clear();
}

int main() {
    ring.start(words, kSize);
    // the heap is given round, and only what the GPU is past: a list not done keeps its own
    uint64_t n = 0, sum = 0;
    for (uint64_t i = 0; i < 6; i++) NEED(take(&n) && n == i);
    send(1, false);
    NEED(copied.size() == 1 && copied[0] == std::pair(uint64_t(0), uint64_t(6)));
    NEED(take(&n) && n == 6 && take(&n) && n == 7 && !take(&n));
    gpu_done = 1;
    NEED(take(&n) && n == 8);
    NEED(words[0] == kOccUnread && words[1] == 1);
    copied.clear(), send(2);   // (6, 7 and, at the heap's start again, 8)
    NEED(copied.size() == 2 && copied[0] == std::pair(uint64_t(6), uint64_t(2)) && copied[1] == std::pair(uint64_t(0), uint64_t(1)));
    copied.clear(), send(3);
    NEED(copied.empty());      // (a list without queries copies nothing)
    NEED(ring.sum(6, 3, &sum) && sum == 6);
    NEED(!ring.sum(0, 1, &sum));   // (0's word is 8's now)
    NEED(ring.sum(1, 5, &sum) && sum == 5);
    NEED(take(&n) && n == 9 && !ring.sum(9, 1, &sum));   // (begun, its list not run)
    send(0);
    NEED(ring.sum(9, 1, &sum) && sum == 0);

    // a box that is hidden, one in view, and a run of both
    q.occ.reset(), draw(q.occ), reports(0);
    NEED(memory[0] == 4096 && memory[1]);
    const uint64_t time = memory[1];
    send(0), gpu_passed();
    NEED(memory[0] == 0 && memory[1] == time);
    q.occ.reset(), draw(q.occ), draw(q.occ), reports(16), send(70), gpu_passed();
    NEED(memory[2] == 140);
    // nothing counted: no draw at all, no reset before, another counter, and one only flagged as written
    q.occ.reset(), reports(32), reports(48);
    NEED(r.ops.empty() && memory[4] == 4096 && memory[6] == 4096);
    q.occ.reset(), draw(q.occ);
    const nvn_p_counter other{NVN_COUNTER_TYPE_TIMESTAMP, 64};
    occ_reported(q, r, other, report(other));
    NEED(r.ops.empty() && memory[8] == 0 && q.occ.open);   // (the run goes on)
    memory[10] = 5, reports(80, NVN_COUNTER_WRITTEN);
    NEED(r.ops.empty() && memory[10] == 5);
    send(0);
    // not certain, so visible: a draw that had no query, whether it was left out or drawn another way, before or after one that had
    for (const int missing : {0, 1}) {
        q.occ.reset(), draw(q.occ, false, missing != 0), draw(q.occ, false, missing != 1), reports(0), send(0), gpu_passed();
        NEED(memory[0] == 4096);
    }
    // a draw that writes colour is counted with =2 alone
    q.occ.reset(), draw(q.occ, true), reports(0), send(0), gpu_passed();
    NEED(memory[0] == 4096);
    level = 2, q.occ.reset(), draw(q.occ, true), reports(0), send(0), gpu_passed(), level = 1;
    NEED(memory[0] == 0);
    // the depth it is tested against may not be the game's: whatever passes says nothing, for the whole run, and with =2 too
    for (const int when : {1, 2}) {
        level = when, q.occ.reset(), draw(q.occ, false, true, false), reports(0), send(0), gpu_passed();
        NEED(memory[0] == 4096);
        q.occ.reset(), draw(q.occ), draw(q.occ, false, true, false), draw(q.occ), reports(0), send(0), gpu_passed();
        NEED(memory[0] == 4096);
        level = 1;
    }
    q.occ.reset(), draw(q.occ), reports(0), send(0), gpu_passed();
    NEED(memory[0] == 0);      // (and the next one is counted again)
    NEED(!refused_lately(0, 0) && !refused_lately(0, 1000));           // (none was refused yet)
    NEED(refused_lately(101, 100) && refused_lately(101, 103) && !refused_lately(101, 104));   // (at present 100)
    // a report ends the run: what is drawn before the next reset is no run's, and a second report does not know its count
    q.occ.reset(), draw(q.occ), reports(0), draw(q.occ), reports(16), send(0), gpu_passed();
    NEED(memory[0] == 0 && memory[2] == 4096);
    // another queue's query in the middle of the run; the GPU still at all the heap's; more draws than a box has
    Queue second;
    second.occ.reset(), q.occ.reset(), draw(q.occ), draw(second.occ), draw(q.occ), reports(0), send(0), gpu_passed();
    NEED(memory[0] == 4096);
    for (uint64_t i = 0; i < kSize; i++) NEED(take(&n));
    send(0, false), q.occ.reset(), draw(q.occ), reports(0), gpu_passed();
    NEED(memory[0] == 4096);
    gpu_done = lists;
    q.occ.reset();
    for (uint32_t i = 0; i <= kOccRunMost; i++) draw(q.occ), send(0);
    NEED(q.occ.n == kOccRunMost && !q.occ.counted());
    // what came into the slot after the report stays: the game's own 1 (a clear it asks for), and a newer report
    q.occ.reset(), draw(q.occ), reports(0), send(0), memory[0] = 1, gpu_passed();
    NEED(memory[0] == 1);
    q.occ.reset(), draw(q.occ), reports(0), send(0);
    const std::vector<Deferred> older = r.ops;
    r.ops.clear(), q.occ.reset(), draw(q.occ), reports(0), occ_count(older[0]);
    NEED(memory[0] == 4096);
    send(9), gpu_passed();
    NEED(memory[0] == 9);
    // a list the device lost: its word is never written
    q.occ.reset(), draw(q.occ), reports(0), gpu_passed();
    NEED(memory[0] == 4096);
    NEED(hidden_said > 0 && seen_said > 0);
    printf("ok: a hidden box reads 0, one in view its samples, and whatever is not certain stays visible\n");
}
'''
for marker, text in cut.items():
    TEST = TEST.replace(marker, text)
with tempfile.TemporaryDirectory() as d:
    source, program = Path(d) / "t.cpp", Path(d) / "t"
    source.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(D3D), str(source), "-o", str(program), "-pthread"], check=True)
    sys.exit(subprocess.run([str(program)]).returncode)

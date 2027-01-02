"""Direct3D 12: Precompile makes the draws' pipelines on a console that keeps none on its disk, and near depth biases share one.

prepare_draws (gpu/d3d12/d3d_drawlist.cpp), draw_ahead (d3d_draw.cpp) and warm_make for a draw (d3d_pipestore.cpp), cut out and run here
with a stand-in for the driver, and d3d_warm.h, d3d_drawstates.h, d3d_drawshare.h, d3d_prepare_journal.h and d3d_depth_bias.h whole:
- with the pipeline store off, every draw noted in play is made and held, and the game gets that one and makes none; it was left to play,
  every session (issues 41, 42 and 45);
- with it on, it goes to the store and nothing is held; the players' lists are guessed from only then;
- those other players shared are made after play's own, on both, each once, with the shaders of its variant where they are there; for as long
  as the guesses may take;
- it stops when what is held takes the memory the game needs, or when it is short, and the workers are the game's again afterwards;
- one the driver takes long over, and the memory it has meanwhile, stops none of the others (d3d_prepare_room.h);
- a depth bias keeps its sign, 0 and whole numbers up to 32, moves by 1/32 of itself at most, and with no bits stays as it is; two draws
  whose bias differs by less ask for one pipeline.
No GPU, driver or game file:

python -I -B tests/test_d3d12_draws_held.py [--cxx g++]
"""
import argparse
from pathlib import Path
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


def source(name):
    return (D3D / name).read_text(encoding="utf-8")


lists, draw, store, pipe = source("d3d_drawlist.cpp"), source("d3d_draw.cpp"), source("d3d_pipestore.cpp"), source("d3d_pipeline.cpp")
CUT = {
    "@ITEM@": block(lists, "struct Item {") + ";\n" + block(lists, "struct Making {") + ";",
    "@BIAS@": block(pipe, "void bias_shared(D3D12_RASTERIZER_DESC& r) {"),
    "@WARM@": block(store, "MadeAhead warm_make(const PipeKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {"),
    "@AHEAD@": block(draw, "MadeAhead draw_ahead(const Program& p, const std::vector<Stage>& stages,"),
    "@SHARED@": block(lists, "bool drawn_with(const Item& i, uint64_t code)") + "\n" + block(lists, "void shared_add(Making& w) {"),
    "@VARIANTS@": block(lists, "std::vector<std::shared_ptr<const Program>> variants_of(const Item& item) {").replace("variants_of(", "real_variants_of("),
    "@CODE@": block(lists, "uint64_t code_of(const void* vs, size_t vs_bytes, const void* ps, size_t ps_bytes)"),
    "@DRAWS@": block(lists, "PrepareEnd prepare_draws(const std::string& list, PrepareFollow& follow) {"),
}
TEST = r'''
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>
#include "d3d_depth_bias.h"
#include "d3d_drawshare.h"
#include "d3d_drawstates.h"
#include "d3d_prepare.h"
#include "d3d_prepare_journal.h"
#include "d3d_prepare_room.h"
#include "d3d_warm.h"
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef int INT;
struct D3D12_RASTERIZER_DESC { INT DepthBias; float DepthBiasClamp, SlopeScaledDepthBias; };
struct Code { const void* pShaderBytecode = nullptr; size_t BytecodeLength = 0; };
struct ID3D12RootSignature {} root;
struct D3D12_GRAPHICS_PIPELINE_STATE_DESC { ID3D12RootSignature* pRootSignature = nullptr; Code VS, PS; D3D12_RASTERIZER_DESC RasterizerState{}; uint64_t state = 0; };
struct ID3D12PipelineState { int refs = 1; void AddRef() { refs++; } void Release() { if (!--refs) delete this; } };
#define SUCCEEDED(x) ((x) >= 0)
#define IID_PPV_ARGS(x) (x)
namespace d3d {
// ---- the driver, and what these use of the back end
int driver_made = 0, driver_refuses = 0;
struct Device {
    int CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, ID3D12PipelineState** out) {
        driver_made++;
        if (driver_refuses) return -1;
        *out = new ID3D12PipelineState;
        return 0;
    }
} device;
struct { Device* dev = &device; } dev;
template <class T> struct Ref {
    T* p = nullptr;
    ~Ref() { if (p) p->Release(); }
    T** put() { return &p; }
    T* get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p; }
};
struct PipeKey { uint64_t a = 0, b = 0; bool operator==(const PipeKey& o) const { return a == o.a && b == o.b; } };
struct KeyHash { size_t operator()(const PipeKey& k) const { return (size_t)(k.a ^ k.b); } };
enum class MadeAhead { kMade, kHad, kKept, kRefused, kLost };
struct Stage { std::vector<uint8_t> dxil; };
struct Program { uint64_t key = 0; bool failed = false, compute = false; std::vector<Stage> stages, mesh_cs, search; };
struct { ID3D12RootSignature* get() const { return &root; } } root_graphics;
std::atomic<ID3D12RootSignature*> warm_root_graphics{&root};
WarmTable<PipeKey, KeyHash, ID3D12PipelineState*> warm;
bool there = true, store_on = false, noted = true;
int level = 0, guessed = 0, workers = 3, workers_most = 0;
uint64_t mb = 300, mb_each = 0;
std::vector<PipeKey> stored;
std::string said, folder;
void logf(const char* f, ...) { char b[1024]; va_list v; va_start(v, f), vsnprintf(b, sizeof b, f, v), va_end(v); said += b, said += "\n"; }
bool device_there() { return there; }
void* thread_handle() { return nullptr; }
int64_t took_ns = 0;   // (between two looks at the clock)
int64_t work_clock() { static int64_t at = 0; return at += took_ns; }
void warm_add(const PipeKey&, const D3D12_GRAPHICS_PIPELINE_STATE_DESC&, int64_t) {}
bool pipestore_on() { return store_on; }
bool pipestore_draws() { return store_on; }
bool pipestore_roomy() { return true; }
void pipestore_lost() {}
bool pipestore_has(const PipeKey& k, bool) { return std::find(stored.begin(), stored.end(), k) != stored.end(); }
MadeAhead pipestore_make(const PipeKey& k, const D3D12_GRAPHICS_PIPELINE_STATE_DESC&) { if (pipestore_has(k, true)) return MadeAhead::kKept; stored.push_back(k); return MadeAhead::kMade; }
bool program_endless(uint64_t) { return false; }
bool program_hung(uint64_t) { return false; }
bool shaders_stopped(uint64_t, const void*, size_t, const void*, size_t) { return false; }
uint64_t shaders_mark(const void*, size_t, const void*, size_t) { return 0; }
void pipeline_lost(uint64_t, int64_t, uint64_t) {}
struct Waiting { Waiting(const char*, uint64_t) {} ~Waiting() {} };
bool pipeline_memory(size_t) { return true; }
PipeKey pipe_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    uint32_t w[3];
    memcpy(w, &d.RasterizerState, sizeof w);
    return {d.state, draw_hash(w, sizeof w)};
}
int depth_bias_bits = 0;
@BIAS@
@WARM@
@AHEAD@
// ---- the draws' step
@ITEM@
std::mutex notes_mu;
DrawStates notes;
int asked_for = 1 << 30;   // (how often the answer is 30 minutes yet: after the step began, their time is over)
int draws_minutes() { return asked_for-- > 0 ? 30 : 0; }
bool notes_read(bool keep) { return notes.open(folder + "/draws.bin", keep); }
std::string cache_file(const char* n) { return folder + "/" + n; }
uint64_t translator_stamp() { return 1; }
uint64_t process_memory_mb() { return mb; }
uint64_t memory_recount_mb() { return mb; }
int memory_level() { return level; }
void job_workers_set(int n) { workers = n ? n : 3, workers_most = std::max(workers_most, workers); }
// (slow: the programs the driver takes long over, slow_takes waits each, with slow_mb in use until it ends; the others are made at once)
struct Job { bool slow = false; int left = 0; };
using JobRef = std::shared_ptr<Job>;
std::unordered_set<uint64_t> slow;
std::vector<JobRef> in_driver;
int slow_takes = 0, waits = 0, beside = 0, most_beside = 0;   // (beside: made while a slow one was not done)
uint64_t slow_mb = 0;
JobRef job_push(std::function<void()> f, bool, uint64_t program) {
    f();
    auto j = std::make_shared<Job>();
    if (slow.count(program)) j->slow = true, j->left = slow_takes, mb += slow_mb, in_driver.push_back(j);
    else if (!in_driver.empty()) beside++;
    most_beside = std::max(most_beside, (int)in_driver.size());
    return j;
}
bool job_done(const JobRef& j) { return !j->left; }
bool job_wait_for(const JobRef&, int) {
    waits++;
    std::erase_if(in_driver, [](const JobRef& j) { return !--j->left && (mb -= slow_mb, true); });
    return true;
}
std::vector<DrawState> shared;
std::vector<DrawState> shared_read() { return shared; }
@SHARED@
@CODE@
std::vector<std::unique_ptr<Program>> progcache_peek(uint64_t) {   // (three variants: of code 1, 2 and 3)
    std::vector<std::unique_ptr<Program>> all;
    for (uint8_t i = 1; i <= 3; i++) all.push_back(std::make_unique<Program>()), all.back()->key = i, all.back()->stages.push_back({{i}});
    return all;
}
@VARIANTS@
template <class Told> void guesses_add(const std::string&, Making&, Told&&) { guessed++; }
std::vector<std::shared_ptr<const Program>> variants_of(const Item& item) {
    auto p = std::make_shared<Program>();
    p->key = item.program, p->stages.push_back({{1, 2, 3}});
    return {p};
}
D3D12_GRAPHICS_PIPELINE_STATE_DESC desc_of(const DrawState& s) { D3D12_GRAPHICS_PIPELINE_STATE_DESC d; d.state = s.program, memcpy(&d.RasterizerState, &s.hidden[2], 12); return d; }
void item_make(const std::shared_ptr<Making>& w, const Item& item, const std::vector<std::shared_ptr<const Program>>& programs) {
    PipeKey key;
    const MadeAhead a = draw_ahead(*programs[0], programs[0]->stages, desc_of(*item.play), &key);
    mb += mb_each;
    if (a == MadeAhead::kLost) w->lost = true;
    if (a == MadeAhead::kMade) w->made++;
    if (a == MadeAhead::kRefused) w->refused++;
}
@DRAWS@

/// The game asks for s's pipeline: whether it was made ahead
bool game_has(const DrawState& s) {
    auto d = desc_of(s);
    bias_shared(d.RasterizerState);   // (fixed_state's)
    const auto made = warm.take(pipe_key(d), [](void*) {});
    return made && *made;
}
DrawState drawn(uint64_t program, int bias) { DrawState s; s.program = program, memcpy(&s.hidden[2], &bias, 4); return s; }
}  // namespace d3d
using namespace d3d;

int main(int, char** argv) {
    // the bias
    for (int i = -32; i <= 32; i++) NEED(bias_rounded((float)i, 5) == (float)i);
    for (float x = 1e-6f; x < 1e7f; x *= 1.0137f) {
        const float y = bias_rounded(x, 5);
        NEED(std::fabs(y - x) <= x / 32 && bias_rounded(-x, 5) == -y && bias_rounded(y, 5) == y);
        NEED(bias_rounded(2 * x, 5) == 2 * y && bias_rounded(x, 0) == x);
    }
    NEED(std::isinf(bias_rounded(INFINITY, 5)) && bias_rounded(0.0f, 5) == 0.0f);
    D3D12_RASTERIZER_DESC r{1003, 0.1001f, 2.5f}, same = r;
    bias_shared(same);
    NEED(same.DepthBias == 1003 && same.SlopeScaledDepthBias == 2.5f && same.DepthBiasClamp == 0.1001f);
    depth_bias_bits = 5;
    bias_shared(r);
    NEED(r.DepthBias == 992 && r.SlopeScaledDepthBias == 2.5f && std::fabs(r.DepthBiasClamp - 0.1001f) < 0.0032f);

    folder = argv[1];
    std::vector<DrawState> all;
    for (uint64_t i = 1; i <= 100; i++) all.push_back(drawn(i, 0));
    notes_read(true);
    for (const DrawState& s : all) notes.add(s);
    notes.add(drawn(500, 1000)), notes.add(drawn(500, 1003));   // (one pipeline)

    // the disk keeps none: all of them held, the game makes none
    PrepareFollow f;
    f.at = [](const PrepareStep&) { return false; };
    f.workers = 6;
    NEED(prepare_draws("", f) == PrepareEnd::kDone);
    if (!driver_made) printf("%s", said.c_str());
    NEED(driver_made == 101 && f.pipelines == 101 && !guessed && !f.memory_short && stored.empty());
    for (const DrawState& s : all) NEED(game_has(s));
    NEED(game_has(drawn(500, 1003)) && game_has(drawn(500, 998)) && !game_has(drawn(500, 2000)) && !game_has(drawn(501, 0)));
    NEED(workers == 3 && workers_most == 6);
    NEED(prepare_draws("", f) == PrepareEnd::kDone && driver_made == 101);   // (pressed again: they are there)

    // the memory the game needs: from here on each takes 10 MB
    warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
    driver_made = 0, mb_each = 10;
    PrepareFollow g;
    g.at = f.at;
    NEED(prepare_draws("", g) == PrepareEnd::kDone && g.memory_short && driver_made == 26 && workers == 3);
    warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
    driver_made = 0, mb_each = 0, level = 1, g.memory_short = false;
    NEED(prepare_draws("", g) == PrepareEnd::kDone && g.memory_short && !driver_made);

    // ten the driver takes long over, each with more memory than the draws may hold while it does: the others are made meanwhile. Each of them
    // stopped all the rest until it was made, 2,103 of a Series S's 2,718 s
    const auto slow_run = [&] {
        warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
        mb = 300, mb_each = 0, level = 0, driver_made = waits = beside = most_beside = 0, slow_mb = 300, slow_takes = 20;
        for (uint64_t i = 5; i <= 95; i += 10) slow.insert(i);
        g = PrepareFollow{}, g.at = f.at;
        const PrepareEnd end = prepare_draws("", g);
        slow.clear();
        NEED(end == PrepareEnd::kDone && in_driver.empty() && workers == 3);
    };
    slow_run();
    // (one that took long is named with its size; the others say nothing)
    NEED(said.find("to make ahead") == std::string::npos);
    took_ns = 21'000'000'000, slow_run(), took_ns = 0;
    NEED(said.find("pipeline (a draw's) took 63 s to make ahead") != std::string::npos);
    slow_run();
    NEED(driver_made == 101 && !g.memory_short && mb == 300);
    if (waits > 40 || beside < 80) printf("waited %d times, %d made beside a slow one\n", waits, beside);
    NEED(waits <= 40 && beside >= 80 && most_beside <= 12);
    warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
    {   // (the rule alone: 250 MB from 500)
        PrepareRoom room(500, 250);
        NEED(!room.over(750) && room.over(751) && room.goes_on());
        int n = 0;
        while (room.goes_on() && n < 100000) room.began(), n++;
        NEED(n == 2667);                             // (250 MB of kPipeHeldKb each)
        room.counted(510); NEED(room.goes_on());     // (all of them took 10)
        for (int i = 0; i < 2500; i++) room.began();
        room.counted(1400); NEED(room.goes_on());    // (a count with a slow one's memory in it says nothing of the others)
        for (int i = 0; i < 100; i++) room.began();
        NEED(!room.goes_on());
    }

    // refused: the game makes it itself (and is told so by the driver)
    level = 0, driver_refuses = 1, g = PrepareFollow{}, g.at = f.at;
    NEED(prepare_draws("", g) == PrepareEnd::kDone && !g.pipelines && !game_has(all[0]));

    // the disk keeps them: there and nowhere else
    warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
    driver_refuses = 0, driver_made = 0, store_on = true, g = PrepareFollow{}, g.at = f.at;
    NEED(prepare_draws("", g) == PrepareEnd::kDone && stored.size() == 101 && !driver_made && guessed == 1 && !game_has(all[0]));

    // what other players shared: after play's own, each once, and those this console asked for already not again
    const auto tag = [](DrawState s, uint64_t code) { s.code = drawshare::tag_of(code); return s; };
    shared = {tag(all[3], 7), tag(drawn(900, 0), 1), tag(drawn(901, 0), 1), tag(drawn(901, 0), 2)};
    g = PrepareFollow{}, g.at = f.at;
    NEED(prepare_draws("", g) == PrepareEnd::kDone && stored.size() == 103 && stored[101].a == 900 && stored[102].a == 901 && !driver_made);
    NEED(said.find("other players shared 4 pipelines, 3 of them are new here") != std::string::npos);
    warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
    store_on = false, g = PrepareFollow{}, g.at = f.at;
    NEED(prepare_draws("", g) == PrepareEnd::kDone && driver_made == 103 && game_has(drawn(900, 0)) && game_has(drawn(901, 0)) && game_has(all[3]));
    warm.~WarmTable(), new (&warm) WarmTable<PipeKey, KeyHash, ID3D12PipelineState*>;
    asked_for = 2, driver_made = 0, g = PrepareFollow{}, g.at = f.at;   // (their time over: play's own all the same)
    NEED(prepare_draws("", g) == PrepareEnd::kDone && driver_made == 101 && !game_has(drawn(900, 0)));
    // (the variant it was drawn with; where the shaders are other ones, the two newest)
    Item it;
    DrawState s;
    const auto of = [&](uint64_t code, bool is_shared) {
        s.code = code, it.play = &s, it.shared = is_shared;
        std::string keys;
        for (const auto& p : real_variants_of(it)) keys += std::to_string(p->key);
        return keys;
    };
    const uint8_t second = 2;
    const uint64_t code = code_of(&second, 1, nullptr, 0);
    NEED(of(code, false) == "2" && of(drawshare::tag_of(code), true) == "2" && of(drawshare::tag_of(code), false) == "23" && of(code ^ 1, true) == "23");
    puts("ok");
}
'''
for k, v in CUT.items():
    TEST = TEST.replace(k, v)
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{D3D}", str(src), "-o", str(exe), "-pthread"], check=True)
    r = subprocess.run([str(exe), d], capture_output=True, text=True, timeout=60)
    if r.returncode or "ok" not in r.stdout:
        raise SystemExit("FAIL: " + r.stdout + r.stderr)
print("PASS: the draws play asked for are made ahead and held where the disk keeps none, and near depth biases share a pipeline")

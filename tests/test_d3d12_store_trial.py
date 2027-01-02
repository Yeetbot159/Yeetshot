"""Direct3D 12: the console's driver gets the pipeline store only after a trial it lived through, and loses it at the third lost device.

With the store on the Xbox's driver lost the device in every early run, so Precompile could hold some 240 of 4,063 pipelines, in memory.
gpu/d3d12/d3d_storetrial.h, run here with its file:
- a trial that went well is remembered, one the app ended in counts as failed, another driver's or a damaged file says nothing;
- where nothing can be written nothing is tried;
- a device lost in the trial puts the store off, one lost later only the third time: thousands of shaders are made with it;
- a store whose loads are no faster than making is not worth it, and five slow loads in a later run put it off.
And in the source: the console package has it on trial, the trial comes before Precompile's pipelines, what the device went or the
app ended in is made last and alone, the trial of shared memory (d3d_share_trial.cpp) runs once and before them, the draws' pipelines have a trial of their own, and one that is on the disk is not held in memory. No GPU, driver or game file:

python -I -B tests/test_d3d12_store_trial.py [--cxx g++]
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


def source(name):
    return re.sub(r"//[^\n]*", "", (D3D / name).read_text(encoding="utf-8"))


store, draw = source("d3d_pipestore.cpp"), source("d3d_draw.cpp")
trial = block(store, "void trial_kind(StoreTrial& of, std::atomic<bool>& used, const char* kind, const std::vector<Desc>& some)")
need(trial.index("!store_tries(dev.name)") < trial.index("StoreTrial::kTrying"), "each new Xbox loses its device once to learn what is known")
need(trial.index("StoreTrial::kTrying") < trial.index("trial_one("), "an end in the trial leaves no word, and each start tries again")
need("(trials_read(), !trial.on())" in block(store, "void file_open()"), "the store is on where its trial did not end well")
need("if (lock != 1) lock = cache_lock(path);" in block(store, "void file_open()"), "file_open locks the store twice after a second trial pass")
for fn, kind in (("MadeAhead warm_make(size_t i, bool* later)", "draw"),
                 ("MadeAhead warm_make(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d)", "false")):
    need(f"const bool held = ok && !pipestore_has(key, {kind});" in block(store, fn), f"{fn}: what is on the disk is held in memory too")
need("pipestore_lost();" in block(source("d3d_device.cpp"), "bool device_ok(HRESULT hr, const char* what)"), "a device lost in play leaves the store on")
need("const bool keeps = compute || pipestore_draws();" in draw and "keeps && pipestore_find(" in draw and "keeps) pipestore_add(" in draw,
     "graphics pipelines are kept where their own trial did not end well")
need("return trial.on() && trial_draws.on();" in block(store, "bool pipestore_draws()"), "the compute pipelines' trial speaks for the draws'")
need("pipestore_remakes()) remake_later(" in draw, "a draw's pipeline is held twice on the console")
lost = block(store, "void pipestore_lost()")
need("draws ? trial_draws : trial" in lost, "a device lost with draws' pipelines puts the compute ones off")
pipes = block(source("d3d_prepare.cpp"), "PrepareEnd prepare_pipelines(const std::vector<PreparedProgram>& programs, PrepareFollow& follow, std::vector<PreparedProgram>* unseen)")
need(pipes.index("store_tried(programs)") < pipes.index("pipestore_on()") < pipes.index("pipeline_ahead("), "pipelines are made before the trial")
need(pipes.index("store_tried(programs)") < pipes.index("journal.open(") and pipes.index("journal.begin(key)") < pipes.index("pipeline_ahead(") and "i >= alone) settle(0)" in pipes,
     "a pipeline the app ends in ends every Precompile")
need(re.search(r"if \(n->lost\) return;.*?journal\.done\(key\)", pipes, re.S), "what the device went in is not remembered")
share, api = source("d3d_share_trial.cpp"), source("d3d_prepare_api.cpp")
shared = block(share, "bool share_trial()")
need(shared.index("StoreTrial::kTrying") < shared.index("OpenExistingHeapFromFileMapping("), "an end in the trial of shared memory ends every Precompile")
need(api.index("roots_ready()") < api.index("if (!share_trial()) return LONGSHOT_PREPARE_LOST;") < api.index("prepare_list("), "it is not Precompile's, or loses its work")
need('{"RX_D3D12_SHARE_TRIAL", "1"}' in (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8"), "the console does not try it")
need("translator_stamp()" in block(store, "void file_open()"), "pipelines of shaders an update changed keep the room for good")
modules = (ROOT / "xbox" / "app" / "modules.h").read_text(encoding="utf-8")
need('{"RX_D3D12_PIPELINE_STORE", "2"}' in modules, "the console has the store without its trial, or not at all")

TEST = r'''
#include "d3d_storetrial.h"
#include <cstdlib>
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
int main(int, char** argv) {
    const std::string at = argv[1];
    NEED(!store_tries("SraKmd_arden") && !store_tries("SraKmd_lockhart") && store_tries("Intel(R) Arc(TM) B580 Graphics") && store_tries(""));
    { StoreTrial t; NEED(t.open(at, 1) == StoreTrial::kUntried && t.set(StoreTrial::kTrying)); }
    { StoreTrial t; NEED(t.open(at, 1) == StoreTrial::kOff); }   // (the app ended in it)
    { StoreTrial t; NEED(t.open(at, 2) == StoreTrial::kUntried && t.set(StoreTrial::kTrying) && t.set(StoreTrial::kWorks)); }
    { StoreTrial t; NEED(t.open(at, 2) == StoreTrial::kWorks && t.set(StoreTrial::kOff)); }
    { StoreTrial t; NEED(t.open(at, 2) == StoreTrial::kOff && t.state() == StoreTrial::kOff); }
    {
        StoreTrial t;
        NEED(t.open(at, 3) == StoreTrial::kUntried && !t.on() && t.set(StoreTrial::kTrying) && !t.on());
        t.lost();
        NEED(t.state() == StoreTrial::kOff && !t.on() && t.set(StoreTrial::kWorks));
    }
    for (int i = 0; i < 3; i++) {
        StoreTrial t;
        t.open(at, 3);
        NEED(t.on());
        t.lost();
        NEED(t.on() == (i < 2));
    }
    { StoreTrial t; NEED(t.open(at, 3) == StoreTrial::kOff); }
    for (const char* bad : {"", "short", "twenty-four bytes of junk"}) {
        FILE* f = fopen(argv[1], "wb");
        fputs(bad, f), fclose(f);
        StoreTrial t;
        NEED(t.open(at, 2) == StoreTrial::kUntried);
    }
    StoreTrial nowhere;
    NEED(nowhere.open(at + "/no/such/folder", 1) == StoreTrial::kUntried && !nowhere.set(StoreTrial::kTrying));
    constexpr int64_t s = 1'000'000'000;
    NEED(store_worth(9 * s, 3 * s) && !store_worth(9 * s, 4 * s) && !store_worth(s, s) && store_worth(s / 5, s));
    StoreLoads l;
    for (int i = 0; i < 1000; i++) NEED(!l.loaded(s / 100));
    for (int i = 0; i < 4; i++) NEED(!l.loaded(3 * s));
    NEED(l.loaded(2 * s) && !l.loaded(9 * s) && l.n == 1006 && l.most == 9 * s);
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe), str(Path(d) / "trial.bin")], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)
print("PASS: the pipeline store is tried once on the console's driver, and goes at the third lost device")

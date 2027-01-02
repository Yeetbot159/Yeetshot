"""Direct3D 12: a pipeline kept on the console's disk is compiled once, and one the disk no longer serves is made ahead again.

gpu/d3d12's own pipeline_new, warm_make, warm_take and pipestore_*, cut out and run with a driver that counts its compiles:
- the game asks for a pipeline while Precompile, stopped by the player, still has it in the driver: the game waits and loads what
  came of it. It compiled it a second time, up to 163 s on a Series S, as one that went to the disk is handed to nobody;
- the store is off for draws after the third lost device: a slow draw's pipeline that is in the file from before is made ahead for the
  game to take, as without the store. It counted as kept, and the game, which reads no draw's from there then, compiled it itself;
- with the store on for draws, one that is in the file is neither made ahead nor held in memory.
No GPU, driver or game file:

python -I -B tests/test_d3d12_kept_once.py [--cxx g++]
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

store, draw = ((D3D / n).read_text(encoding="utf-8") for n in ("d3d_pipestore.cpp", "d3d_draw.cpp"))
cut = [block(store, m) for m in (
    "bool pipestore_find(const PipeKey& key", "bool pipestore_draws()", "bool pipestore_has(const PipeKey& key",
    "void pipestore_add(const PipeKey& key", "uint32_t record_magic(", "MadeAhead warm_make(size_t i, bool* later)",
    "MadeAhead warm_make(const PipeKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d)", "bool warm_take(const PipeKey& key")]
cut.append("template <class Desc>\n" + block(draw, "HRESULT pipeline_new(const Desc& d, const PipeKey& key"))
magics = "\n".join(re.findall(r"constexpr uint32_t kGraphics(?:Last)? = [^;]*;", store))

HEAD = r'''
#include "d3d_storetrial.h"
#include "d3d_warm.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using HRESULT = long;
constexpr HRESULT S_OK = 0;
#define SUCCEEDED(hr) ((hr) >= 0)
#define FAILED(hr) ((hr) < 0)
#define IID_PPV_ARGS(x) (x)
constexpr int THREAD_PRIORITY_NORMAL = 0;
void SetThreadPriority(void*, int) {}
using namespace d3d;
struct PipeKey { uint64_t a = 0, b = 0; bool operator==(const PipeKey&) const = default; };
struct KeyHash { size_t operator()(const PipeKey& k) const { return k.a; } };
template <class T> struct Ref {
    T* p = nullptr;
    ~Ref() { reset(); }
    void reset() { if (p) p->Release(); p = nullptr; }
    T** put() { reset(); return &p; }
    T* get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p; }
};
struct Counted { std::atomic<int> refs{1}; void AddRef() { refs++; } void Release() { refs--; } };
struct ID3DBlob : Counted { size_t GetBufferSize() { return 4; } const void* GetBufferPointer() { return "blob"; } };
struct ID3D12PipelineState : Counted { HRESULT GetCachedBlob(ID3DBlob** b) { static ID3DBlob one; one.AddRef(); *b = &one; return S_OK; } };
struct ID3D12RootSignature {};
struct Cached { const void* at = nullptr; size_t n = 0; };
struct D3D12_COMPUTE_PIPELINE_STATE_DESC { ID3D12RootSignature* pRootSignature; Cached CachedPSO; struct { size_t BytecodeLength = 0; } CS{}; };
struct D3D12_GRAPHICS_PIPELINE_STATE_DESC { ID3D12RootSignature* pRootSignature; Cached CachedPSO; };

std::atomic<int> compiles{0}, loads{0}, slow_ms{0};
std::atomic<bool> in_driver{false};
HRESULT made_by_driver(const Cached& from, ID3D12PipelineState** out) {
    if (from.at) loads++;
    else {
        compiles++, in_driver = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms.load()));
        in_driver = false;
    }
    *out = new ID3D12PipelineState;   // (never freed: the check looks at its references)
    return S_OK;
}
struct Device {
    HRESULT CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* d, ID3D12PipelineState** out) { return made_by_driver(d->CachedPSO, out); }
    HRESULT CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d, ID3D12PipelineState** out) { return made_by_driver(d->CachedPSO, out); }
} device;
struct { Device* dev = &device; } dev;
bool device_there() { return true; }
int64_t work_clock() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
void logf(const char*, ...) {}
void* thread_handle() { return nullptr; }

struct File {   // (a file of records: f, full and index as PipeFile's)
    bool f = true, full = false;
    std::map<uint64_t, std::vector<uint8_t>> index;
    bool find(const PipeKey& k, std::vector<uint8_t>& out) { const auto it = index.find(k.a); return it != index.end() && (out = it->second, true); }
    void close() { f = false; }
};
std::mutex store_mu, slow_mu;
struct Disk {
    bool f = true, full = false;
    struct { std::map<uint64_t, std::vector<uint8_t>> m; size_t count(const PipeKey& k) const { return m.count(k.a); } } index;
    bool find(const PipeKey& k, std::vector<uint8_t>& out) { const auto it = index.m.find(k.a); return it != index.m.end() && (out = it->second, true); }
} file;
File slow_file;
void file_open() {}
void trials_read() {}
void add_blob(const PipeKey& k, ID3DBlob*, bool) { file.index.m[k.a] = {1, 2, 3, 4}; }
StoreTrial trial, trial_draws;
std::atomic<bool> store_used{false}, store_used_draws{false};
int store_mode() { return 2; }
void pipestore_loaded(int64_t) {}
std::string slow_path() { return "nowhere"; }
WarmTable<PipeKey, KeyHash, ID3D12PipelineState*> warm;
std::atomic<ID3D12RootSignature*> warm_root{nullptr}, warm_root_graphics{nullptr}, early_root{nullptr};
struct { ID3D12RootSignature* get() const { return warm_root_graphics; } } root_graphics;
std::vector<PipeKey> warm_keys;
enum class MadeAhead { kMade, kHad, kKept, kRefused, kLost };
void pipestore_add(const PipeKey& key, ID3D12PipelineState* pso, bool draw, bool again = false);   // (as d3d_internal.h has them)
MadeAhead warm_make(size_t i, bool* later = nullptr);
void warm_begin(ID3D12RootSignature*, ID3D12RootSignature*) {}
void warm_add(const PipeKey&, const D3D12_COMPUTE_PIPELINE_STATE_DESC&, int64_t) {}
void warm_add(const PipeKey&, const D3D12_GRAPHICS_PIPELINE_STATE_DESC&, int64_t) {}
HRESULT record_make(const PipeKey&, const std::vector<uint8_t>&, Ref<ID3D12PipelineState>& out) { return made_by_driver({}, out.put()); }
'''
TEST = r'''
int main() {
    static ID3D12RootSignature compute_root, draw_root;
    warm_root = &compute_root, warm_root_graphics = &draw_root;
    const std::vector<uint8_t> draw_record((const uint8_t*)&kGraphics, (const uint8_t*)&kGraphics + 4);
    const auto game = [](const auto& d, uint64_t key) {
        Ref<ID3D12PipelineState> got;
        bool stored = false;
        NEED(SUCCEEDED(pipeline_new(d, PipeKey{key, 0}, got, &stored)) && got);
    };
    const D3D12_COMPUTE_PIPELINE_STATE_DESC c{&compute_root, {}};
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC g{&draw_root, {}};
    const std::string nowhere = "/no/such/folder/trial";
    trial.open(nowhere, 1), trial_draws.open(nowhere, 1);
    trial.set(StoreTrial::kWorks), trial_draws.set(StoreTrial::kWorks);

    // Precompile makes 1 (a dispatch's) and 2 (a slow draw's of an earlier run); the game asks for each as the driver has it
    warm_keys = {{2, 0}, {3, 0}, {4, 0}};
    slow_file.index[2] = slow_file.index[3] = slow_file.index[4] = draw_record;
    for (const PipeKey& k : warm_keys) warm.add(k);
    slow_ms = 200;
    for (const uint64_t key : {1, 2}) {
        compiles = 0;
        std::thread ahead([&] { NEED((key == 1 ? warm_make(PipeKey{key, 0}, c) : warm_make(0)) == MadeAhead::kMade); });
        while (!in_driver) std::this_thread::yield();
        if (key == 1) game(c, key);
        else game(g, key);
        ahead.join();
        printf("pipeline %d: compiled %d times\n", (int)key, compiles.load());
        NEED(compiles == 1);
    }
    slow_ms = 0;

    // (in the file: nothing to make, and what is made goes there and not into memory)
    compiles = loads = 0;
    file.index.m[3] = {1};
    NEED(warm_make(1) == MadeAhead::kKept && compiles == 0);
    game(g, 3);
    NEED(compiles == 0 && loads == 1);

    // The third device lost with draws' pipelines: the game reads none of them from the file
    trial_draws.set(StoreTrial::kOff);
    compiles = loads = 0;
    file.index.m[4] = {1};
    NEED(warm_make(2) == MadeAhead::kMade && compiles == 1);
    game(g, 4);
    printf("after the store went off for draws: compiled %d times\n", compiles.load());
    NEED(compiles == 1 && loads == 0);
    puts("ok");
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(HEAD + magics + "\n" + "\n".join(cut) + TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if r.returncode or "ok" not in r.stdout:
        raise SystemExit("FAIL: a pipeline is compiled more often than once, or not made ahead:\n" + r.stdout + r.stderr)
print("PASS: a pipeline on the console's disk is compiled once, and made ahead where the game does not read it from there")

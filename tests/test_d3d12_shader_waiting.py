"""What a console keeps of its shaders, and what those it has still to make take of its memory (gpu/d3d12; issue 89). No GPU, driver or game
file:
- the program cache knows Mesa's DLL by its bytes (d3d_file_id.h), not by when it was written: each update writes the same DLL anew, and
  every player's 69,000 shaders were made again after each, 1 h 40 min of Precompile, or at the next load with the memory full;
- programs queued for a worker hold their IR: past a budget, smaller near the limit, the next one is made at once where it is asked for
  (d3d_ir_waiting.h), and the count comes back to none however they end; at the limit itself nothing is made here, as no memory is there;
- a stage's pools say what they hold (Eden's ObjectPool), and both ways a program is queued go through the budget.

python -I -B tests/test_d3d12_shader_waiting.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu/d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
SRC = (D3D / "d3d_shader.cpp").read_text(encoding="utf-8")


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


code = "\n".join(line.split("//")[0] for line in SRC.splitlines())
need("ftLastWriteTime" not in code, "the program cache goes by when Mesa's DLL was written: every update drops every shader")
need("file_bytes_id(_wfopen(loaded" in code, "the program cache does not know Mesa's DLL by its bytes")
need(code.count("p.making = job_push(") == 0 and code.count("p.making = queue_back(p, ") == 2, "a program is queued past the budget")

replay = (D3D / "d3d_replay.cpp").read_text(encoding="utf-8")
need("ir_waiting.full(" in block(replay, "void translate_ahead() {"), "the look ahead goes on past the budget, making later draws' shaders itself")

PROGRAM = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "shader_recompiler/object_pool.h"
#include "d3d_file_id.h"
#include "d3d_ir_waiting.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
constexpr uint64_t MB = 1 << 20;
struct Job { std::function<void()> run; bool done = false; };
using JobRef = std::shared_ptr<Job>;
std::vector<JobRef> queue;
int here = 0;
JobRef job_push(std::function<void()> f) { queue.push_back(std::make_shared<Job>(Job{std::move(f)})); return queue.back(); }
JobRef job_here(std::function<void()> f) { here++, f(); return std::make_shared<Job>(Job{{}, true}); }
int level = 0;
uint64_t limit_mb = 5024;
int memory_level() { return level; }
uint64_t memory_limit_mb() { return limit_mb; }
struct Program { bool prepared = false; };
@CUT@
std::string path;
uint64_t id(const std::vector<uint8_t>& b) {
    FILE* f = fopen(path.c_str(), "wb");
    CHECK(f && fwrite(b.data(), 1, b.size(), f) == b.size() && !fclose(f));
    return file_bytes_id(fopen(path.c_str(), "rb"));
}
int main(int, char** v) {
    path = v[1];
    std::vector<uint8_t> dll(3'000'003);
    for (size_t i = 0; i < dll.size(); i++) dll[i] = (uint8_t)(i * 2654435761u >> 24);
    const uint64_t was = id(dll);
    CHECK(was && id(dll) == was);   // (written anew: the same)
    for (size_t at : {(size_t)0, (size_t)1'500'000, dll.size() - 1}) {
        auto other = dll;
        other[at] ^= 1;
        CHECK(id(other) != was);
    }
    auto shorter = dll;
    shorter.pop_back();
    CHECK(id(shorter) != was && !file_bytes_id(nullptr) && !id({}));

    Shader::ObjectPool<uint64_t> pool{512};
    CHECK(pool.Bytes() == 4096);
    for (int i = 0; i < 513; i++) (void)pool.Create(1ull);
    CHECK(pool.Bytes() == 8192);

    Program p;
    int made = 0;
    const auto ask = [&](uint64_t bytes) { return queue_back(p, bytes, [&] { made++; }); };
    const auto work = [&] { for (auto& j : queue) j->run(), j->run = nullptr; queue.clear(); };
    // 300 programs of 3 MB at once, as a castle loads: no more than the budget waits, the rest are made as they are asked for
    for (int i = 0; i < 300; i++) ask(3 * MB);
    CHECK(ir_waiting.bytes() <= IrWaiting::kMost && ir_waiting.bytes() > IrWaiting::kMost / 2 && here > 200 && made == here);
    work();
    CHECK(made == 300 && !ir_waiting.bytes());
    // near the limit, where one is made at a time, fewer wait
    level = 1, here = made = 0;
    for (int i = 0; i < 100; i++) ask(3 * MB);
    CHECK(ir_waiting.bytes() <= IrWaiting::kMostNear && here > 80);
    work();
    // at the limit itself there is no memory to make one with: queued, as before
    level = 3, here = 0;
    for (int i = 0; i < 100; i++) ask(3 * MB);
    CHECK(!here && queue.size() == 100);
    work();
    // no limit (a PC), or Precompile's, which counts its own: as before
    level = 0, limit_mb = 0;
    for (int i = 0; i < 300; i++) ask(3 * MB);
    CHECK(!here);
    work();
    limit_mb = 5024, p.prepared = true;
    for (int i = 0; i < 300; i++) ask(3 * MB);
    CHECK(!here);
    work();
    CHECK(!ir_waiting.bytes());
    puts("ok");
}
"""
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(PROGRAM.replace("@CUT@", block(SRC, "JobRef queue_back(Program& p, uint64_t bytes, std::function<void()> make) {")), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", f"-I{D3D}", f"-I{ROOT / 'gpu/vk/eden'}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe), str(Path(d) / "dll")], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr)
print("PASS: an update keeps the shaders, and those still to be made hold little memory")

"""Near the console's memory limit a pipeline waits for the memory it takes itself, and not for 5 s again after a wait that brought none
(gpu/d3d12/d3d_retry.h, d3d_texture.cpp pipeline_memory). Each was waited for with 64 MB, whatever its size: with 51 MB left, every one
took 5.1 s at the end of a Series S's session, those of 4 KB too, and the picture stood still for 21.7 s
(https://github.com/yeetbot159/yeetshot/issues/59).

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

p = argparse.ArgumentParser()
p.add_argument("--cxx", default="g++")
a = p.parse_args()

texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
if "memory_there(" in draw or draw.count("pipeline_memory(") != 3 or draw.count("if (!pipeline_memory(") != 3:
    raise SystemExit("FAIL: a pipeline is not guarded by pipeline_memory() (d3d_draw.cpp)")

TEST = r"""
#include "d3d_retry.h"
#include <cstdio>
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
#define CHECK(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static bool last_ok = false;
static long of(size_t dxil) { const long before = waited; last_ok = pipeline_memory(dxil); return waited - before; }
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
    puts("PASS: a pipeline waits for its own memory, and shortly once a wait brought none");
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(TEST.replace("CUT", block(texture, "bool pipeline_memory(size_t dxil)")))
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o", str(t / "t")], check=True)
    sys.exit(subprocess.run([str(t / "t")], timeout=60).returncode)

"""A program whose translation runs out of memory is translated again later, and is not kept in the program cache as one that does
not translate (gpu/d3d12/d3d_retry.h, d3d_shader.cpp). A player's Xbox log had six "not translated: std::bad_alloc": they were kept
as failed, so what they draw was missing in every later run, with memory free too. On plain memory:
- std::bad_alloc is known through std::exception, and another error is not taken for it;
- the next try is a second later, then two, four, at most a minute;
- a refused allocation is asked for again for 5 seconds, for one where running out is only put off: on 4.0.46.119 the first refusal
  outside a translation closed the app with no last line (issue 33).
And in d3d_shader.cpp every catch notes it, every save asks it, and every look at a failed program may try again. No GPU, driver or
game file:

python -I -B tests/test_d3d12_memory_failures.py [--cxx g++]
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
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

src = (ROOT / "gpu/d3d12/d3d_shader.cpp").read_text(encoding="utf-8")
catches = re.findall(r"catch \(const std::exception& e\) \{\n(.*)\n", src)
if len(catches) < 4 or any("failed_by(p, e);" not in c for c in catches):
    raise SystemExit(f"d3d_shader.cpp: a translation's failure does not note whether memory ran out: {catches}")
looks = re.findall(r".*program_made\(\*p\) && p->failed.*", src)
if looks:
    raise SystemExit(f"d3d_shader.cpp: a program that ran out of memory is never tried again: {looks}")
saves = re.findall(r"^ .*progcache_save\(.*", src, re.M)
if len(saves) != 4 or any("no_memory" not in s and "keep_program" not in s for s in saves):
    raise SystemExit(f"d3d_shader.cpp: a program that ran out of memory is kept in the cache as one that does not translate: {saves}")

if len(re.findall(r"try \{\n        const MayRunOut put_off;", src)) != len(catches):
    raise SystemExit("d3d_shader.cpp: a translation at the memory limit waits as long as what cannot be put off")
convert = src[:src.index("const bool converted = m.convert(")][-300:]
if "memory_there(kTranslateBytes" not in convert:
    raise SystemExit("d3d_shader.cpp: Mesa is started with no room for what it takes: it reads the null of a refused malloc")
for name in ("d3d_api.cpp", "d3d_prepare_api.cpp"):
    if "memory_waits_start();" not in (ROOT / "gpu/d3d12" / name).read_text(encoding="utf-8"):
        raise SystemExit(f"{name}: the first refused allocation closes the app")
texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
if "std::set_new_handler(allocation_refused)" not in texture:
    raise SystemExit("d3d_texture.cpp: a refused allocation is not waited for")

PROGRAM = r"""
#include "d3d_retry.h"
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace d3d;
int main() {
    bool memory = false, other = true;
    try { throw std::bad_alloc(); } catch (const std::exception& e) { memory = out_of_memory(e); }
    try { throw std::runtime_error("std::bad_alloc"); } catch (const std::exception& e) { other = out_of_memory(e); }
    CHECK(memory && !other);
    const int64_t s = 1'000'000'000;
    CHECK(!translate_again(1, 5 * s, 6 * s - 1) && translate_again(1, 5 * s, 6 * s));
    CHECK(!translate_again(3, 0, 4 * s - 1) && translate_again(3, 0, 4 * s));
    CHECK(!translate_again(500, 0, 60 * s - 1) && translate_again(500, 0, 60 * s));
    CHECK(refused_again(0, false) && refused_again(99, false) && !refused_again(100, false));   // (5 s)
    CHECK(refused_again(19, true) && !refused_again(20, true));                                   // (1 s)
    CHECK(!t_may_run_out);
    { const MayRunOut a; { const MayRunOut b; CHECK(t_may_run_out == 2); } CHECK(t_may_run_out == 1); }
    CHECK(!t_may_run_out);
    puts("ok");
}
"""
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / "t.cpp").write_text(PROGRAM)
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o",
                    str(t / "t")], check=True)
    r = subprocess.run([str(t / "t")], capture_output=True, text=True)
    if r.returncode or r.stdout.strip() != "ok":
        raise SystemExit("d3d_retry.h: " + (r.stdout + r.stderr).strip())

# (the handler itself, under a real limit of the address space: memory another thread lets go is waited for and had, and where running
# out is only put off it throws after a second)
LIMIT = r"""
#include "d3d_retry.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#include <sys/resource.h>
using namespace d3d;
namespace mkwvk { thread_local int t_new_nothrow = 0; }
struct Host { void (*out_of_memory)(const char*); };
static void ended(const char*) { puts("ended"); fflush(stdout); _Exit(0); }
static const Host the_host{ended};
static const Host* host = &the_host;
static int gave = 0;
static int64_t work_clock() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
static void heaps_give_back() { gave++; }
static uint64_t private_commit_bytes() { return 0; }
static void logf(const char*, ...) {}
HANDLER
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); fflush(stdout); _Exit(1); } } while (0)
static void* volatile seen;   // (a compiler may leave out an allocation nothing looks at)
static char* take(size_t n) { void* const p = ::operator new(n); seen = p; return static_cast<char*>(p); }
static char* take_or_null(size_t n) { void* const p = ::operator new(n, std::nothrow); seen = p; return static_cast<char*>(p); }
static void drop(void* p) { ::operator delete(p); }
static double seconds(int64_t from) { return (double)(work_clock() - from) / 1e9; }
int main() {
    std::set_new_handler(allocation_refused);
    constexpr size_t kBig = 300u << 20;
    char* held = take(kBig);
    std::thread later([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); drop(held); });
    const rlimit most{900u << 20, 900u << 20};
    CHECK(!setrlimit(RLIMIT_AS, &most));
    char* rest[64];
    int n = 0;
    { mkwvk::t_new_nothrow++; while (n < 64 && (rest[n] = take_or_null(32u << 20))) n++; mkwvk::t_new_nothrow--; }
    CHECK(n > 0 && n < 64);
    int64_t t = work_clock();
    char* got = take(kBig - (32u << 20));   // (there is room only once the other thread has let go)
    CHECK(got && seconds(t) > 0.1 && seconds(t) < 2 && gave > 0);
    later.join();
    t = work_clock();
    bool threw = false;
    { const MayRunOut put_off; try { drop(take(kBig)); } catch (const std::bad_alloc&) { threw = true; } }
    CHECK(threw && seconds(t) > 0.8 && seconds(t) < 3);
    t = work_clock();
    drop(take(kBig));   // (not put off: the host's line, then the end)
    CHECK(!"went on");
}
"""
if sys.platform.startswith("linux"):
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        (t / "l.cpp").write_text(LIMIT.replace("HANDLER", block(texture, "void allocation_refused()")))
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-pthread", "-I", str(ROOT / "gpu/d3d12"), str(t / "l.cpp"), "-o", str(t / "l")],
                       check=True)
        r = subprocess.run([str(t / "l")], capture_output=True, text=True, timeout=60)
        if r.returncode or r.stdout.strip() != "ended":
            raise SystemExit("d3d_texture.cpp allocation_refused: " + (r.stdout + r.stderr).strip())
print("a translation that ran out of memory is tried again, and not kept as failed")

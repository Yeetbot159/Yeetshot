"""What ends the app past every exception handler says so first (gpu/d3d12/d3d_ends.h; no game/GPU).

A C++ exception that meets a noexcept function, and abort(), end a Windows process with no exception handler asked: a player's log
just stopped (issue 33). Checked: each says one line, with what else is known; one that is out of memory shows the notice; and a second
thread that ends meanwhile does not cut the first one's line off.

python -I -B tests/test_d3d12_ends.py [--cxx clang++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r"""
#include "d3d_ends.h"
#include <new>
#include <vector>
using namespace d3d;
static void say(const char* l) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); puts(l); fflush(stdout); }
static void more() { puts("more"); fflush(stdout); }
static void notice(const char* w) { printf("notice: %s\n", w); fflush(stdout); }
static void size() noexcept { std::vector<int> v; volatile size_t n = ~(size_t)0; v.reserve(n); }
static void memory() noexcept { throw std::bad_alloc(); }
static void other() noexcept { throw 7; }
int main(int, char** v) {
    ends::hooks = {say, notice, more, nullptr};
    std::set_terminate(ends::nothing_caught);
    std::signal(SIGABRT, ends::aborted);
    switch (atoi(v[1])) {
    case 0: size(); break;
    case 1: memory(); break;
    case 2: other(); break;
    case 3: std::abort();
    case 4: {   // (the second one's end, 50 ms into the first one's line)
        std::thread a(size), b([] { std::this_thread::sleep_for(std::chrono::milliseconds(50)); std::abort(); });
        a.join(), b.join();
    }
    }
    puts("went on");
}
"""
SIZE = "FATAL: a C++ exception nothing could catch: std::length_error: "


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    for f, wants in (("gpu/d3d12/d3d_api.cpp", ("ends::nothing_caught", "ends::aborted")), ("gpu/d3d12/d3d_prepare_api.cpp", ("ends_said();",)),
                     ("xbox/app/launcher.cpp", ("ends::nothing_caught", "ends::aborted"))):
        text = (ROOT / f).read_text(encoding="utf-8")
        for want in wants:
            if want not in text:
                raise SystemExit("FAIL: %s has no %s: its log just stops" % (f, want))
    if not sys.platform.startswith("linux"):
        return   # (abort() opens a window here)
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        (t / "t.cpp").write_text(PROGRAM, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-pthread", "-w", "-I", str(ROOT / "gpu/d3d12"), str(t / "t.cpp"), "-o", str(t / "t")],
                       check=True)
        for case, want in enumerate(((SIZE, ["more"]),
                                     ("FATAL: a C++ exception nothing could catch: std::bad_alloc: ",
                                      ["more", "notice: the renderer's C++ allocations"]),
                                     ("FATAL: a C++ exception nothing could catch, not one of the standard's", ["more"]),
                                     ("FATAL: abort(): ", ["more"]), (SIZE, ["more"]))):
            r = subprocess.run([str(t / "t"), str(case)], capture_output=True, text=True, timeout=30)
            got = r.stdout.splitlines()
            if r.returncode != -6 or not got or not got[0].startswith(want[0]) or got[1:] != want[1]:
                raise SystemExit("FAIL: case %d: %d %r" % (case, r.returncode, got))
    print("what ends the app says so")


if __name__ == "__main__":
    main()

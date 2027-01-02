#!/usr/bin/env python3
"""Why draws and dispatches are left out, counted by reason (gpu/d3d12/d3d_whys.h), and said in the log.

    python -I -B tests/test_d3d12_left_out.py [--cxx c++]
"""
import argparse
import pathlib
import subprocess
import sys
import tempfile
RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = pathlib.Path(__file__).resolve().parents[1]
CODE = r'''
#include "gpu/d3d12/d3d_whys.h"
#include <cstdio>
#include <thread>
#define NEED(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    static d3d::WhyCount w;
    NEED(w.line().empty());
    const char same[] = "an empty grid";   // (the text counts, not where it is)
    for (int i = 0; i < 3; i++) w.note("no pipeline");
    for (int i = 0; i < 12; i++) w.note(i & 1 ? same : "an empty grid");
    NEED(w.line() == "12 an empty grid, 3 no pipeline");
    NEED(w.line().empty());   // (each count is said once)
    std::thread t[8];
    for (auto& x : t) x = std::thread([] { for (int i = 0; i < 20000; i++) w.note(i % 4 ? "a" : "b"); });
    for (auto& x : t) x.join();
    NEED(w.line() == "120000 a, 40000 b");
    static char many[60][8];
    for (int i = 0; i < 60; i++) std::snprintf(many[i], 8, "r%d", i), w.note(many[i]);   // (more reasons than places: none is lost)
    NEED(w.line().find("for other reasons") != std::string::npos);
    std::puts("ok");
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="c++")
    cxx = ap.parse_args().cxx
    with tempfile.TemporaryDirectory() as d:
        src, exe = pathlib.Path(d, "t.cpp"), pathlib.Path(d, "t")
        src.write_text(CODE, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-pthread", f"-I{ROOT}", str(src), "-o", str(exe)], check=True)
        if subprocess.run([str(exe)], timeout=60).returncode:
            return 1
    draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
    left = draw[draw.index("bool left(std::atomic<int64_t>& counter"):][:200]
    if "left_whys.note(why)" not in left or "left_out_why()" not in (ROOT / "gpu/d3d12/d3d_present.cpp").read_text(encoding="utf-8"):
        print("FAIL: a draw left out is not counted by its reason, or the log does not say it")
        return 1
    print("PASS draws left out are counted by reason")
    return 0


if __name__ == "__main__":
    sys.exit(main())

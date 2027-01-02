"""A thread whose stack runs out is in the log (host/mkw_glue.c stack_ran_out, ran_out_main), and the console app's threads have the
8 MB the PC's have (issue 42). A Series X's game stood still for 5 s as it loaded an area and was gone, with memory to spare and no line:
the crash report ran on the stack that had just run out. The app named no stack size, so the graphics driver's threads, and those that
translate shaders and call its compiler, had Windows' 1 MB.

Compiles the real handler, stack walk and the thread that writes the line, and lets a thread with a 1 MB stack recurse until it ends:
its line is in the log with the size and the function that ran out, once, and the process still ends with 0xc00000fd. On Linux with
mingw's gcc and wine, which ends a thread at its last page before any handler: there the function raises the exception itself, 64 KB
before it. Where they are not there, the sources alone are read. No game file:

python -I -B tests/test_stack_ran_out.py [--cc <a compiler for Windows>]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cc", default="clang" if os.name == "nt" else "x86_64-w64-mingw32-gcc")
a = p.parse_args()

pc = re.search(r'link_opt\("/stack:(\d+)"\)', (ROOT / "builder/crates/build-compile/src/lib.rs").read_text(encoding="utf-8"))
app = re.search(r"/link .*/STACK:(\d+)", (ROOT / "xbox/app/build.ps1").read_text(encoding="utf-8"))
if not pc or not app or app[1] != pc[1]:
    sys.exit("build.ps1: the console app's threads have not the stack the PC's have")

if "ULONG room = 32 << 10;" not in block((ROOT / "gpu/d3d12/d3d_device.cpp").read_text(encoding="utf-8"), "void thread_named(const wchar_t* what)"):
    sys.exit("d3d_device.cpp: the renderer's threads keep no stack for the handler")
glue = (ROOT / "host/mkw_glue.c").read_text(encoding="utf-8")


def between(start, end):
    at = glue.index(start)
    return glue[at:glue.index(end, at)]


init = block(glue, "void hos_commit_init(void)")
CODE = "\n".join([
    between("enum { STACK_ROOM", "#endif"), between("typedef struct { uint64_t lo, hi; } StackRange;", "#endif"),
    block(glue, "static DWORD WINAPI ran_out_main(void *unused)"),
    "static void handlers(void) {", init[init.index("stack_spare = "):init.index("#endif")], "}"])
C = r"""
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static void hos_log_flush(void) { fflush(stderr); }
static void hos_out_of_memory(int closing) { (void)closing; }
/* (the real one takes 4.3 KB of stack) */
#define hos_log(...) do { volatile char room[4300]; room[0] = 0; (void)room[0]; fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
%s
static int raises;
static const char *bottom;
__attribute__((noinline)) __declspec(dllexport) int deeper(int n) {
    volatile char frame[600];
    frame[n %% 600] = (char)n;
    if (raises && (char *)frame - bottom < 65536) RaiseException(EXCEPTION_STACK_OVERFLOW, 0, 0, NULL);
    return n < 0 ? 0 : deeper(n + 1) + frame[n %% 600];
}
static DWORD WINAPI small_stack(void *p) {
    (void)p;
    ULONG room = 32 << 10;   /* (as the renderer's threads: d3d_device.cpp thread_named) */
    SetThreadStackGuarantee(&room);
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(&room, &mbi, sizeof mbi);
    bottom = mbi.AllocationBase;
    return (DWORD)deeper(1);
}
int main(int argc, char **argv) {
    (void)argv;
    raises = argc > 1;
    handlers();
    fprintf(stderr, "deeper is at +%%#llx\n", (unsigned long long)((uint64_t)(uintptr_t)deeper - (uint64_t)(uintptr_t)GetModuleHandleW(NULL)));
    fflush(stderr);
    WaitForSingleObject(CreateThread(NULL, 1 << 20, small_stack, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL), 60000);
    return 7;
}
"""
cc, wine = shutil.which(a.cc), [] if os.name == "nt" else [shutil.which("wine") or ""]
if not cc or wine == [""]:
    print("the sources are right; not run: no compiler for Windows, or no wine")
    sys.exit()
with tempfile.TemporaryDirectory(prefix="stack-ran-out-") as tmp:
    src, exe = Path(tmp, "t.c"), Path(tmp, "t.exe")
    src.write_text(C % CODE, encoding="utf-8")
    subprocess.run([cc, "-std=gnu11", "-O1", "-fno-optimize-sibling-calls", "-Wall", "-Wno-unused-function", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([*wine, str(exe), *(["raises"] if wine else [])], capture_output=True, text=True, errors="replace", timeout=100, env={**os.environ, "WINEDEBUG": "-all"})
lines = [x for x in r.stderr.splitlines() if "ran out" in x]
print(r.stderr[:1500])
if len(lines) != 1 or "all 1024 KB of it: " not in lines[0] or "t.exe+" not in lines[0]:
    sys.exit("a thread whose stack ran out is not in the log")
at, where = (int(re.search(s, r.stderr)[1], 16) for s in (r"deeper is at \+0x(\w+)", r"of it: (?:kernelbase\.dll\S+ )?t\.exe\+0x(\w+)"))
if not at <= where < at + 400 or lines[0].count("t.exe+") < 10:
    sys.exit("the line does not name what ran out, and its callers")
if not r.returncode or r.returncode == 7:
    sys.exit("the thread went on without a stack")
print("ok")

"""The FPS counter's CPU line (host/process_load.h): the process's CPU time against every core's over the last second; not known at the
first reading, after a stretch nobody asked in, or with no CPU time; read once a second. And the host fills it only for a reader that
asks (LS_STATS_LOAD) whose struct has room. No game or GPU.

python -I -B tests/test_process_load.py [--cc gcc]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
MAIN = r'''
#include <stdio.h>
#include "host/process_load.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\\n", __LINE__, #c), 1; } while (0)
int main(void) {
    const int64_t s = 1000000000LL;
    ProcessLoad l = {0, 0, -1};
    NEED(process_load_due(&l, 5 * s));
    process_load_take(&l, 5 * s, 100 * s, 8);
    NEED(l.percent < 0);                                   /* (the first: nothing to compare with) */
    NEED(!process_load_due(&l, 5 * s + s / 2) && process_load_due(&l, 6 * s));
    process_load_take(&l, 6 * s, 104 * s, 8);              /* (4 of 8 cores) */
    NEED(l.percent > 49.9f && l.percent < 50.1f);
    process_load_take(&l, 7 * s, 113 * s, 8);              /* (more than there is: the two clocks a little apart) */
    NEED(l.percent == 100);
    process_load_take(&l, 60 * s, 200 * s, 8);             /* (nobody asked for a minute: no average since) */
    NEED(l.percent < 0);
    process_load_take(&l, 61 * s, 0, 8);                   /* (no CPU time to be had) */
    NEED(l.percent < 0);
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-process-load-") as tmp:
        src, exe = Path(tmp) / "t.c", Path(tmp) / "t.exe"
        src.write_text(MAIN, encoding="utf-8")
        subprocess.run([a.cc, "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)
    backend = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    at = backend.index("int rx_frame_stats(LsFrameStats *out, int detail) {")
    ask = backend[at:backend.index("\n}\n", at)]
    if not all(t in ask for t in ("detail & LS_STATS_LOAD", "out->size >= sizeof *out", "host_load(out)")):
        raise SystemExit("FAIL: the host does not hold the load to a reader that asks and has room for it")
    print("PASS: the CPU's share")


if __name__ == "__main__":
    main()

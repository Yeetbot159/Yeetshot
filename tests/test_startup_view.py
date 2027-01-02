"""The start-up screen's view reaches the game side while the renderer starts (host/rx_backend.c, #2434).

The renderer prepares its shaders inside its start, and presents the start-up screen from there; the game side draws it,
asking the host for what it shows (rx_startup_view, MkwVkRenderer.startup_view). The host knew the renderer only once
its start had returned, so every ask got none and the window stayed black for the whole preparation.

Compiles the real rx_start and rx_startup_view, cut out of host/rx_backend.c, with a stand-in renderer whose start asks
for the view as the renderer's presents do, then asks again after the start. A second renderer that does not start is
asked after it.

python -I -B tests/test_startup_view.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

BEFORE = r"""#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
typedef void *PVOID;
typedef void *HMODULE;
static void *InterlockedExchangePointer(void **at, void *v) { void *const was = *at; *at = v; return was; }
static void *InterlockedCompareExchangePointer(void **at, void *v, void *when) {
    void *const was = *at;
    if (was == when) *at = v;
    return was;
}
typedef struct { int on; } LsStartupView;
typedef struct {
    unsigned version;
    int (*start)(void *hwnd);
    int (*startup_view)(LsStartupView *out);
} MkwVkRenderer;
static void hos_log(const char *fmt, ...) { (void)fmt; }
static int wgr_start(void *hwnd) { (void)hwnd; return 0; }
static void flush_early(void) {}
static const MkwVkRenderer *load_vulkan(const char *dll);
int rx_startup_view(LsStartupView *out);
"""

AFTER = r"""
static int starts, during, during_on;
static int view(LsStartupView *out) { out->on = 1; return 1; }
static int start(void *hwnd) {
    (void)hwnd;
    LsStartupView v = {0};
    during = rx_startup_view(&v), during_on = v.on;
    return starts;
}
static MkwVkRenderer fake = {79, start, view};
static const MkwVkRenderer *load_vulkan(const char *dll) { (void)dll; return &fake; }
int main(void) {
    for (starts = 1; starts >= 0; starts--) {
        LsStartupView v = {0};
        const int started = rx_start(NULL), after = rx_startup_view(&v);
        printf("%d %d %d %d %d\n", started, during, during_on, after, v.on);
    }
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    rx = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    cut = "\n".join([
        between(rx, "static const MkwVkRenderer *vk;", "/* The game registers its first textures"),
        block(rx, "int rx_start(void *hwnd) {"),
        block(rx, "int rx_startup_view(LsStartupView *out) {"),
    ])
    with tempfile.TemporaryDirectory(prefix="startup-view-") as tmp:
        src, exe = Path(tmp) / "t.c", Path(tmp) / "t.exe"
        src.write_text(BEFORE + cut + AFTER, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-w", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, check=True)
    started, failed = ([int(x) for x in line.split()] for line in r.stdout.splitlines())
    if started[1:3] != [1, 1]:
        raise SystemExit("FAIL: no start-up view while the renderer starts (got %d, on %d): the start-up screen is not "
                         "drawn" % (started[1], started[2]))
    if started[0] != 1 or started[3:] != [1, 1]:
        raise SystemExit("FAIL: after a start that worked: %r" % started)
    if failed[0] != 0:
        raise SystemExit("FAIL: a renderer that did not start counted as started: %r" % failed)
    print("start-up view: ok (during the start and after it)")


if __name__ == "__main__":
    main()

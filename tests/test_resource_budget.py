"""The Xbox tells the game of memory free for its resources while there is some, and of none near the console's limit
(host/resource_budget.h, host/hos_mem.c hos_used_memory, xbox/app/modules.h).

The game keeps the areas it left until it is told of less than 128 MB free. The Xbox's budget was 128 MB, so from the 256th MB
the game mapped it was told of nothing free, whatever the console had: it let go of all it could, and loaded it again. The two
values the launcher sets are read from its source and put through the host's own function:

- with a scene's memory mapped (players' logs: 1.0 to 1.3 GB) and the app well under its limit, some is free;
- past the budget, or with the app near the console's 5,024 MB, less than 128 MB is, so the game lets go;
- a load of the largest block the game maps at once (313 MB, players' logs) past that point still ends under the limit;
- memory that can't be read counts as full; the used memory told never passes the total.

python -I -B tests/test_resource_budget.py [--cc gcc]
"""
import argparse
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

FIXTURE = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "resource_budget.h"
#define LOCK() ((void)0)
#define UNLOCK() ((void)0)
static uint64_t hos_heap_size, hos_total_memory, mapped_bytes, output_boot_bytes, committed;
static int64_t now;
static int env_on(const char *n) { (void)n; return 0; }
static void hos_log(const char *f, ...) { (void)f; }
int64_t hos_now_ns(void);
int64_t hos_now_ns(void) { return now; }
void hos_process_memory(uint64_t *p, uint64_t *w);
void hos_process_memory(uint64_t *p, uint64_t *w) { *p = committed; *w = 0; }
uint64_t hos_used_memory(uint64_t base);
@HOST@
#define MB(n) ((uint64_t)(n) << 20)
static int bad;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); bad = 1; } } while (0)
/* what the game works out as free */
static uint64_t left(uint64_t mapped_mb, uint64_t committed_mb) {
    mapped_bytes = MB(mapped_mb), committed = MB(committed_mb), now += 1000000000;
    const uint64_t used = hos_used_memory(MB(200));
    CHECK(used <= hos_total_memory);
    return (hos_total_memory - used) >> 20;
}
int main(void) {
    hos_total_memory = MB(@TOTAL@), hos_heap_size = MB(6500);
    CHECK(left(100, 2000) > 2000);   /* (before the game maps its resources: it sizes its heaps from this) */
    CHECK(left(1024, 3200) >= 128);
    CHECK(left(1281, 3500) >= 128);
    CHECK(left(@BUDGET@ - 100, 3000) < 128);
    CHECK(left(4000, 3000) == 0);
    CHECK(left(1024, @ROOM@ - 100) < 128);
    CHECK(left(1024, 4900) == 0);
    CHECK(left(1024, 0) == 0);
    CHECK(@ROOM@ + 313 + 200 <= @LIMIT@);
    /* (a reading is kept for 100 ms) */
    left(1024, 3200);
    committed = MB(4900), now += 1000000;
    CHECK(hos_total_memory - hos_used_memory(MB(200)) >= MB(128));
    now += 200000000;
    CHECK(hos_total_memory == hos_used_memory(MB(200)));
    /* the functions alone: no room set is the budget alone */
    CHECK(resource_free(MB(1856), MB(1000), 0, 0) == MB(856));
    CHECK(resource_used(MB(10), MB(5), 0) == MB(5));
    CHECK(resource_used(0, MB(5), MB(9)) == 0);
    return bad;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    mem = (ROOT / "host/hos_mem.c").read_text(encoding="utf-8")
    app = (ROOT / "xbox/app/modules.h").read_text(encoding="utf-8")
    env = dict(re.findall(r'^\s*\{"(\w+)", "(\d+)"\},', app, re.M))
    host = "\n".join(block(mem, s) for s in (
        "static uint64_t resource_env_bytes(", "static uint64_t resource_budget_bytes(void) {", "static uint64_t resource_room_bytes(void) {",
        "static uint64_t resource_committed(void) {", "uint64_t hos_used_memory(uint64_t base) {"))
    fixture = FIXTURE.replace("@HOST@", host)
    for k, v in (("@TOTAL@", "HOS_MEMORY_MB"), ("@BUDGET@", "HOS_RESOURCE_BUDGET_MB"), ("@ROOM@", "HOS_RESOURCE_ROOM_MB"),
                 ("@LIMIT@", "RX_D3D12_HARD_LIMIT_MB")):
        fixture = fixture.replace(k, env[v])
    with tempfile.TemporaryDirectory(prefix="resource-budget-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", f"-I{ROOT / 'host'}", str(c), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60,
                           env={**os.environ, **{k: env[k] for k in ("HOS_RESOURCE_BUDGET_MB", "HOS_RESOURCE_ROOM_MB")}})
        if r.returncode:
            raise SystemExit("test_resource_budget: failed\n" + r.stderr)
    print("PASS: the game is told of free memory while the console has some, and of none near its limit")


if __name__ == "__main__":
    main()

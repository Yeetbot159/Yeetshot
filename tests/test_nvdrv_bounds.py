"""Bounds, empty-range and locking checks for host/nvdrv.c.

Cuts handle, map_floor, map_add, map_remove, va_alloc, cmp_range, hos_gpu_guest_ranges, ioctl_nvmap and ioctl_as_gpu
out of host/nvdrv.c, compiles them with UBSan (-fsanitize=undefined -fno-sanitize-recover=all) against minimal guest-memory
and lock stubs, and verifies:

- hos_gpu_guest_ranges returns 0 cleanly when there are no mappings or tracked pools (no NULL qsort/memcpy UB);
- ioctl_as_gpu REMAP (flags & 0x100) accepts an in-bounds range, rejects out-of-bounds, and rejects overflowing off/sz;
- ioctl_as_gpu MAP_BUFFER_EX with size == 0 and off > h->size returns NV_BAD_VALUE instead of underflowing size.

Also verifies by text that hos_nvmap_address, ioctl_nvmap cases 0x03/0x04/0x05/0x09/0x0E, and ioctl_as_gpu cases
0x06 (non-remap path) and 0x14 take LOCK() before calling handle() or reading handles[].

python -I -B tests/test_nvdrv_bounds.py [--cc gcc]
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]


def block(text, head):
    at = text.find(head)
    if at < 0:
        raise SystemExit("FAIL: not found: " + head)
    depth, i = 0, text.index("{", at)
    for j in range(i, len(text)):
        depth += {"{": 1, "}": -1}.get(text[j], 0)
        if depth == 0:
            return text[at:j + 1]
    raise SystemExit("FAIL: unbalanced: " + head)


def check_locks(src):
    addr_fn = block(src, "uint64_t hos_nvmap_address(uint32_t h) {")
    if "LOCK();" not in addr_fn or addr_fn.index("LOCK();") > addr_fn.index("handle("):
        raise SystemExit("FAIL: hos_nvmap_address does not take LOCK() before handle()")

    nvmap = block(src, "static uint32_t ioctl_nvmap(uint32_t nr, uint64_t p) {")
    for case_id in ("0x03", "0x04", "0x05", "0x09", "0x0E"):
        body = block(nvmap, "case %s: {" % case_id)
        target = "handles[" if case_id == "0x03" else "handle("
        if "LOCK();" not in body or body.index("LOCK();") > body.index(target):
            raise SystemExit("FAIL: ioctl_nvmap case %s does not take LOCK() before %s" % (case_id, target))

    as_gpu = block(src, "static uint32_t ioctl_as_gpu(uint32_t nr, uint64_t p, uint64_t size) {")
    map_ex = block(as_gpu, "case 0x06: {")
    non_remap = map_ex[map_ex.index("uint64_t off = G64(p + 16)"):]
    if "LOCK();" not in non_remap or non_remap.index("LOCK();") > non_remap.index("handle("):
        raise SystemExit("FAIL: ioctl_as_gpu case 0x06 (map) does not take LOCK() before handle()")

    remap = block(as_gpu, "case 0x14: {")
    if "LOCK();" not in remap or remap.index("LOCK();") > remap.index("handle("):
        raise SystemExit("FAIL: ioctl_as_gpu case 0x14 does not take LOCK() before handle()")


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef long LONG;
static uint8_t guest[0x10000];
#define GP(a) ((void *)(guest + (size_t)(a)))
#define G32(a) (*(uint32_t *)(guest + (size_t)(a)))
#define G64(a) (*(uint64_t *)(guest + (size_t)(a)))

enum { NV_OK = 0, NV_NOT_IMPLEMENTED = 1, NV_NOT_SUPPORTED = 2, NV_BAD_PARAMETER = 4, NV_TIMEOUT = 5,
       NV_INSUFFICIENT_MEMORY = 6, NV_BAD_VALUE = 0xB, NV_CONFIG_NOT_FOUND = 0x30006 };

static int lock_depth;
#define LOCK() (lock_depth++)
#define UNLOCK() (lock_depth--)
#define MAP_LOG(...) do {} while (0)
static void InterlockedIncrement(volatile LONG *p) { (*p)++; }
static void hos_gpu_pages_set(uint64_t guest_addr, uint64_t size) { (void)guest_addr; (void)size; }
static void *hos_xrealloc(void *p, size_t n, const char *what) {
    (void)what;
    void *q = realloc(p, n);
    if (!q && n) abort();
    return q;
}

typedef struct { uint32_t size, align, flags, kind, id; uint64_t address; int used, allocated; } Handle;
static Handle handles[8192];
static uint32_t next_id = 1;

typedef struct { uint64_t va, size, guest; } Map;
static Map *maps;
static int nmaps, capmaps;
static uint64_t va_next = 0x400000000ULL, va_end = 1ULL << 40;

static volatile LONG maps_changed = 1;
volatile LONG maps_generation = 1;

typedef struct { uint64_t lo, hi; int n; } Tracked;
static Tracked *tracked;
static int ntracked;

@EXTRACTED@

int main(void) {
    /* 1. Empty guest ranges must not pass NULL to qsort or memcpy. */
    uint64_t out[4][2] = {{0}};
    if (hos_gpu_guest_ranges(out, 4) != 0) {
        fprintf(stderr, "FAIL: hos_gpu_guest_ranges expected 0 for empty maps\n");
        return 1;
    }

    /* 2. Create and allocate an nvmap handle of size 0x10000. */
    memset(guest, 0, 0x100);
    G32(0) = 0x10000;
    if (ioctl_nvmap(0x01, 0) != NV_OK) {
        fprintf(stderr, "FAIL: nvmap CREATE failed\n");
        return 1;
    }
    uint32_t h = G32(4);
    if (!h) {
        fprintf(stderr, "FAIL: nvmap CREATE returned handle 0\n");
        return 1;
    }
    G32(0) = h;
    G32(12) = 0x1000;
    G64(24) = 0x20000000ULL;
    if (ioctl_nvmap(0x04, 0) != NV_OK) {
        fprintf(stderr, "FAIL: nvmap ALLOC failed\n");
        return 1;
    }

    /* 3. MAP_BUFFER_EX with sz == 0 and off > h->size must return NV_BAD_VALUE, not underflow. */
    memset(guest, 0, 0x100);
    G32(0) = 0;
    G32(8) = h;
    G64(16) = 0x20000;
    G64(24) = 0;
    if (ioctl_as_gpu(0x06, 0, 0x30) != NV_BAD_VALUE) {
        fprintf(stderr, "FAIL: MAP_BUFFER_EX accepted off > h->size with sz == 0\n");
        return 1;
    }

    /* 4. Valid MAP_BUFFER_EX creates a mapping for REMAP checks. */
    memset(guest, 0, 0x100);
    G32(0) = 0;
    G32(8) = h;
    G64(16) = 0;
    G64(24) = 0x10000;
    if (ioctl_as_gpu(0x06, 0, 0x30) != NV_OK) {
        fprintf(stderr, "FAIL: valid MAP_BUFFER_EX failed\n");
        return 1;
    }
    uint64_t va = G64(32);

    /* 5. REMAP in-bounds succeeds. */
    memset(guest, 0, 0x100);
    G32(0) = 0x100;
    G64(16) = 0x1000;
    G64(24) = 0x2000;
    G64(32) = va;
    if (ioctl_as_gpu(0x06, 0, 0x30) != NV_OK) {
        fprintf(stderr, "FAIL: in-bounds REMAP failed\n");
        return 1;
    }

    /* 6. REMAP out-of-bounds fails. */
    memset(guest, 0, 0x100);
    G32(0) = 0x100;
    G64(16) = 0x8000;
    G64(24) = 0x9000;
    G64(32) = va;
    if (ioctl_as_gpu(0x06, 0, 0x30) != NV_BAD_VALUE) {
        fprintf(stderr, "FAIL: out-of-bounds REMAP accepted\n");
        return 1;
    }

    /* 7. REMAP with overflowing off + sz must fail cleanly. */
    memset(guest, 0, 0x100);
    G32(0) = 0x100;
    G64(16) = 0xffffffffffff0000ULL;
    G64(24) = 0x20000;
    G64(32) = va;
    if (ioctl_as_gpu(0x06, 0, 0x30) != NV_BAD_VALUE) {
        fprintf(stderr, "FAIL: overflowing REMAP accepted\n");
        return 1;
    }

    if (lock_depth != 0) {
        fprintf(stderr, "FAIL: unbalanced LOCK/UNLOCK (%d)\n", lock_depth);
        return 1;
    }
    free(maps);
    (void)va_end;
    (void)tracked;
    puts("PASS: nvdrv empty-range, bounds, overflow and lock checks passed");
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    src = (ROOT / "host/nvdrv.c").read_text(encoding="utf-8")
    check_locks(src)
    extracted = "\n".join(block(src, head) for head in (
        "static Handle *handle(uint32_t h) {",
        "static int map_floor(uint64_t va) {",
        "static void map_add(uint64_t va, uint64_t size, uint64_t guest) {",
        "static void map_remove(uint64_t va) {",
        "static uint64_t va_alloc(uint64_t size, uint64_t align) {",
        "static int cmp_range(const void *a, const void *b) {",
        "int hos_gpu_guest_ranges(uint64_t (*out)[2], int max) {",
        "static uint32_t ioctl_nvmap(uint32_t nr, uint64_t p) {",
        "static uint32_t ioctl_as_gpu(uint32_t nr, uint64_t p, uint64_t size) {",
    ))
    cc = shutil.which(args.cc)
    if not cc:
        raise SystemExit("test_nvdrv_bounds: no C compiler %r (pass --cc)" % args.cc)
    with tempfile.TemporaryDirectory(prefix="nvdrv-bounds-") as tmp:
        cfile = Path(tmp) / "nvdrv_bounds.c"
        exe = Path(tmp) / "nvdrv_bounds"
        cfile.write_text(HARNESS.replace("@EXTRACTED@", extracted), encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
                        "-fno-sanitize-recover=all", str(cfile), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        if r.returncode:
            raise SystemExit("FAIL: nvdrv_bounds exited %d" % r.returncode)


if __name__ == "__main__":
    main()

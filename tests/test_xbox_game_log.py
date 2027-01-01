"""The Xbox: the game's log is a file the player can send, and the launcher's log says why there is no picture. A PC's builder keeps
what the game writes to stderr; on the console nothing did, so longshot_log.txt was never made and a game with sound and no picture
said nothing. Checked here, on host/uwp/uwp_log.h compiled as it is:
- the file's place: beside launcher.log, <drive>\\Longshot\\longshot_log.txt, from the work folder the app gives;
- which of the game's lines the launcher's log gets: a lost device, a renderer that did not start, Direct3D's failures, the first
  picture, out of memory, a crash; each kind a few times at most, and none of the rest;
- what the committed memory is, on host/mkw_glue.c's hos_memory_map_say with an address space of the test's own: the guest window's
  parts, the largest allocations beside it, all of them by size, and what has no address;
and in the sources, that the game opens the file before its main and every line passes the filter.

python -I -B tests/test_xbox_game_log.py   (CC: the compiler, else clang or gcc)
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import between, block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


PROGRAM = r"""
#include <stdio.h>
#include "uwp_log.h"
#include "uwp_status.h"
static int bad;
#define CHECK(x) do { if (!(x)) bad = 1, printf("FAIL line %d: %s\n", __LINE__, #x); } while (0)
static int path_is(const char *work, const char *want) {
    char got[64];
    return uwp_log_path(work, "longshot_log.txt", got, sizeof got) ? want && !strcmp(got, want) : !want;
}
int main(void) {
    CHECK(path_is("E:\\Longshot\\work", "E:\\Longshot\\longshot_log.txt"));
    CHECK(path_is("E:\\Longshot\\work\\", "E:\\Longshot\\longshot_log.txt"));
    CHECK(path_is("E:/Longshot/work", "E:/Longshot/longshot_log.txt"));
    CHECK(path_is("", NULL));
    CHECK(path_is("work", NULL));
    CHECK(path_is("E:\\0123456789012345678901234567890123456789012345\\work", NULL));   /* (longer than the buffer) */

    CHECK(uwp_log_notice("d3d12: device lost: ID3D12GraphicsCommandList::Close failed (0x887a0005): the device was removed (0x887a0006). Nothing more is drawn"));
    CHECK(!uwp_log_advice("d3d12: started on SraKmd_arden"));
    const char *advice = uwp_log_advice("d3d12: device lost: CreateDescriptorHeap (views kept) failed (0x887a0005)");
    CHECK(advice && strstr(advice, "device lost") && strstr(advice, "longshot_log.txt"));   /* (the launcher's bar stops at it) */
    CHECK(!uwp_log_advice("d3d12: device lost: DRED says the device unknown"));   /* (once) */
    CHECK(uwp_log_notice("rx: renderer: Direct3D 12 (longshot_d3d12.dll)"));
    CHECK(uwp_log_notice("rx: the Direct3D 12 back end did not start: nothing is drawn"));
    CHECK(uwp_log_notice("d3d12: the first picture: 1280x720, DXGI format 28"));
    CHECK(uwp_log_notice("mem: commit of 0x200000 bytes still refused after 5 s at the commit limit"));
    CHECK(uwp_log_notice("CRASH: exception 0xc0000005 (read 0, guest 0) at longshot_game.dll+0x1000"));
    CHECK(uwp_log_notice("FATAL: native NVN: present of window texture 9"));
    CHECK(!uwp_log_notice("CRASH:   x0  0000000000000000  x1  0000000000000000"));
    CHECK(!uwp_log_notice("nvn: QueueSubmitCommands #1: queue 0, 1 handles"));
    CHECK(!uwp_log_notice("vi: 300 frames presented (60.0 fps over the last 5.0 s, interval 1)"));
    CHECK(!uwp_log_notice("mods: a line that says d3d12: device lost: is not one"));
    int told = 0;
    for (int i = 0; i < 500; i++) told += uwp_log_notice("d3d12: CreateCommittedResource failed (0x8007000e)");
    CHECK(told > 0 && told <= 8);
    CHECK(uwp_log_notice("d3d12: device lost: again"));   /* (what matters most is not held back by the others) */

    /* the status line, once a minute */
    char line[700];
    UwpStatus was = {0}, s = {0};
    strcpy(s.clock, "21:14:03");
    was.seconds = 60, was.shown = 1000;
    s.seconds = 125, s.renderer = 1, s.shown = 4900, s.asked = 4950, s.draws = 77, s.memory_mb = 4100, s.most_mb = 4300, s.limit_mb = 5120;
    s.pads = 1, s.read = 214, s.given = 0, s.last_press = 3, s.last_ask = 0.01;
    CHECK(uwp_status_line(line, sizeof line, &s, &was) < (int)sizeof line);
    CHECK(strstr(line, "status: 21:14:03, 2:05 in: 4900 frames shown of 4950 asked for (60.0 a second)"));
    CHECK(strstr(line, "4100 MB in use (most 4300) of 5120"));
    CHECK(strstr(line, "214 presses read, the last 3 s ago, 0 given to the game"));   /* (issue 15's 4.0.39: read, and dropped) */
    CHECK(!strstr(line, "has not asked"));
    s.last_ask = 31, s.menu = 1;
    uwp_status_line(line, sizeof line, &s, &was);
    CHECK(strstr(line, "the Insert menu has it now") && strstr(line, "has not asked for the controller for 31 s"));
    memset(&s, 0, sizeof s), s.last_press = s.last_ask = -1;
    CHECK(uwp_status_line(line, sizeof line, &s, &s) > 0 && strstr(line, "(0.0 a second)") && strstr(line, "no controller seen; the game has not asked for the controller yet"));
    CHECK(uwp_status_line(line, 40, &s, &s) >= 40 && strlen(line) == 39);   /* (no room: cut, not written past) */
    CHECK(!uwp_log_notice("status: 21:14:03, 2:05 in"));   /* (status_say sends it itself, off the page) */

    /* the picture that stands still: once a stop, and as it moves again; never before the first one */
    UwpStill w = {0};
    int found = 0, again = 0, at = 0;
    for (int t = 0; t < 600; t += 5) found += uwp_still(&w, t, 0, t) == 1;
    CHECK(!found);
    for (int t = 600; t < 1000; t += 5) {
        const int r = uwp_still(&w, t, t < 700 ? t : t < 900 ? 700 : t, t < 700 ? t : 700);
        if (r == 1) {
            found++, at = t;
            CHECK(strstr(uwp_still_side(&w, 700), "the game stopped") && strstr(uwp_still_side(&w, 701), "renderer or the graphics driver"));
        }
        again += r == 2;
    }
    CHECK(found == 1 && again == 1 && at >= 700 + kUwpStill && at <= 710 + kUwpStill);
    return bad;
}
"""

MAP = r"""
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MB (1ull << 20)
#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_FREE 0x10000
#define MEM_PRIVATE 0x20000
#define MEM_IMAGE 0x1000000
#define HOS_GUEST_SPACE (1ull << 39)
#define HOS_SYSTEM_BASE 0x01000000ULL
#define HOS_SYSTEM_END 0x07000000ULL
#define HOS_HEAP_BASE 0x1000000000ULL
#define WINDOW 0x100000000000ull
#define GP(a) ((void *)(uintptr_t)(WINDOW + (a)))
typedef struct { void *BaseAddress, *AllocationBase; size_t RegionSize; unsigned State, Type; } MEMORY_BASIC_INFORMATION;
static uint64_t hos_heap_size = 6000 * MB, hos_image_base = 0x80000000ull, hos_image_end = 0x90000000ull;
static const struct { uint64_t at, n, allocation; unsigned type; } held[] = {   /* (by address) */
    {0x7000000000ull, 900 * MB, 0x7000000000ull, MEM_PRIVATE}, {0x7100000000ull, 30 * MB, 0x7100000000ull, MEM_IMAGE},
    {WINDOW + 0x01000000, 96 * MB, WINDOW, MEM_PRIVATE}, {WINDOW + 0x80000000ull, 50 * MB, WINDOW, MEM_PRIVATE},
    {WINDOW + HOS_HEAP_BASE, 700 * MB, WINDOW, MEM_PRIVATE}, {WINDOW + 0x7f00000000ull, 400 * MB, WINDOW, MEM_PRIVATE},
    {0x200000000000ull, 100 * MB, 0x200000000000ull, MEM_PRIVATE}, {0x200000000000ull + 200 * MB, 11 * MB, 0x200000000000ull, MEM_PRIVATE},
};
static int VirtualQuery(const void *p, MEMORY_BASIC_INFORMATION *m, size_t n) {
    const uint64_t a = (uint64_t)(uintptr_t)p;
    uint64_t hi = 0x7FFFFFFF0000ull, before = 0;
    memset(m, 0, n), m->State = MEM_FREE;
    for (size_t i = 0; i < sizeof held / sizeof *held; i++) {
        const uint64_t end = held[i].at + held[i].n;
        if (a >= held[i].at && a < end) {
            hi = end;
            m->State = MEM_COMMIT, m->Type = held[i].type, m->AllocationBase = (void *)(uintptr_t)held[i].allocation;
            break;
        }
        if (end > a) {
            hi = held[i].at;
            if (before == held[i].allocation) m->State = MEM_RESERVE, m->Type = MEM_PRIVATE, m->AllocationBase = (void *)(uintptr_t)before;
            break;
        }
        before = held[i].allocation;
    }
    m->BaseAddress = (void *)p, m->RegionSize = hi - a;
    return 1;
}
static void hos_process_memory(uint64_t *a, uint64_t *b) { *a = 2600 * MB, *b = 0; }
static char said[4096];
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(said + strlen(said), sizeof said - strlen(said), fmt, ap);
    va_end(ap);
    strcat(said, "\n");
}
@SAY@
int main(void) {
    static const char *const want[] = {
        "guest window 1246 MB committed", "image 50 MB, system 96 MB, heap 700/6000 MB, above-heap 400 MB, other 0 MB",
        "2600 MB committed in all, 343 MB of it with no address here",
        "outside the guest window 1011 MB; largest: 7000000000 900 MB, 200000000000 111 MB, 0 0 MB",
        "of 1 to 4 MB 0 MB (0), of 4 to 16 MB 0 MB (0), larger 1011 MB (2)"};
    hos_memory_map_say();
    for (size_t i = 0; i < sizeof want / sizeof *want; i++)
        if (!strstr(said, want[i])) return printf("FAIL: \"%s\" is not in:\n%s", want[i], said), 1;
    return 0;
}
"""

cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
if not cc:
    raise SystemExit("no C compiler (CC)")
if not (ROOT / "host/uwp/uwp_log.h").exists():
    raise SystemExit("FAIL: nothing on the console keeps what the game logs: stderr goes nowhere, and the launcher's log hears none of it")
with tempfile.TemporaryDirectory() as tmp:
    source, program = Path(tmp) / "log.c", Path(tmp) / "log.exe"
    source.write_text(PROGRAM, encoding="utf-8")
    subprocess.run([cc, "-Wall", "-Wextra", "-Werror", "-O1", "-I", str(ROOT / "host/uwp"), str(source), "-o", str(program)], check=True)
    if subprocess.run([str(program)]).returncode:
        raise SystemExit(1)

if "void hos_memory_map_say(void) {" not in read("host/mkw_glue.c"):
    raise SystemExit("FAIL: the console's log gives one figure for all the memory in use, and not what it is")
with tempfile.TemporaryDirectory() as tmp:
    source, program = Path(tmp) / "map.c", Path(tmp) / "map.exe"
    source.write_text(MAP.replace("@SAY@", between(read("host/mkw_glue.c"), "typedef struct { uint64_t bytes[4]; unsigned n[4]; } MemorySizes;", "/* (with the renderer's mem: lines)")), encoding="utf-8")
    subprocess.run([cc, "-Wall", "-O1", str(source), "-o", str(program)], check=True)
    if subprocess.run([str(program)]).returncode:
        raise SystemExit(1)

entry = block(read("host/uwp/uwp_entry.c"), "__declspec(dllexport) int longshot_uwp_main(int argc, char **argv) {")
if not 0 <= entry.find("log_open()") < entry.find("hos_uwp_game_main("):
    raise SystemExit("uwp_entry.c: the game's main runs before its log is open")
thread = read("host/hos_thread.c")
for marker in ("static void hos_vlog(int level, const char *fmt, va_list ap) {", "void hos_fatal(Ctx *c, const char *fmt, ...) {"):
    if "hos_uwp_log_line(" not in block(thread, marker):
        raise SystemExit("hos_thread.c: a line does not reach the launcher's log: " + marker)
watch = block(read("host/uwp/display_uwp.c"), "static DWORD WINAPI picture_watch(void *p) {")
if "uwp_status_line(" not in watch or "hos_memory_map_say()" not in watch or "hos_thread_dump_short()" not in watch or "return 0" in watch:
    raise SystemExit("display_uwp.c: the game's status is not said for as long as it runs")
if 'text' in block(read("host/uwp/display_uwp.c"), "static void status_say(const char *line) {"):
    raise SystemExit("display_uwp.c: status_say")
print("ok: the console's game log is a file beside launcher.log, and the launcher's log says what became of the picture")

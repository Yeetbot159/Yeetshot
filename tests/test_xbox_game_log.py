"""The Xbox: the game's log is a file the player can send, and the launcher's log says why there is no picture. A PC's builder keeps
what the game writes to stderr; on the console nothing did, so longshot_log.txt was never made and a game with sound and no picture
said nothing. Checked here, on host/uwp/uwp_log.h compiled as it is:
- the file's place: beside launcher.log, <drive>\\Longshot\\longshot_log.txt, from the work folder the app gives;
- which of the game's lines the launcher's log gets: a lost device, a renderer that did not start, Direct3D's failures, the first
  picture, out of memory, a crash; each kind a few times at most, and none of the rest;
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
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


PROGRAM = r"""
#include <stdio.h>
#include "uwp_log.h"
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
    return bad;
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

entry = block(read("host/uwp/uwp_entry.c"), "__declspec(dllexport) int longshot_uwp_main(int argc, char **argv) {")
if not 0 <= entry.find("log_open()") < entry.find("hos_uwp_game_main("):
    raise SystemExit("uwp_entry.c: the game's main runs before its log is open")
thread = read("host/hos_thread.c")
for marker in ("static void hos_vlog(int level, const char *fmt, va_list ap) {", "void hos_fatal(Ctx *c, const char *fmt, ...) {"):
    if "hos_uwp_log_line(" not in block(thread, marker):
        raise SystemExit("hos_thread.c: a line does not reach the launcher's log: " + marker)
print("ok: the console's game log is a file beside launcher.log, and the launcher's log says what became of the picture")

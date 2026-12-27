"""The Xbox: the game's window counts as the one in front, so that the controller plays the game. The console has no desktop windows,
and host/uwp/win32_uwp.c answers for them. The game takes its input only while the window in front is its own
(host/nn_hid.c game_in_front, host/game_host.c hos_window_focused and hos_input_taken) and is silent behind another with Mute in
background on (host/nn_audio.c audio_window_in_front): each is cut from its source and run on the console's answers.
"Controller in background" is off, as it is for a player.

python -I -B tests/test_xbox_input_focus.py   (CC: the compiler, else clang or gcc)
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block, between  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


uwp, hid, game, audio = (read("host/" + n) for n in ("uwp/win32_uwp.c", "nn_hid.c", "game_host.c", "nn_audio.c"))
# (the console's answers about windows, whole: from the first of them to the rest's heading)
desktop = between(uwp, "LONG_PTR WINAPI GetWindowLongPtrA(", "BOOL WINAPI AllowSetForegroundWindow(")

PROGRAM = r"""
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#define WINAPI
typedef void *HWND;
typedef uint32_t DWORD, *LPDWORD;
typedef intptr_t LONG_PTR, INT_PTR;
typedef char *LPSTR;
#define GWL_EXSTYLE (-20)
#define WS_EX_TOOLWINDOW 0x80
#define WS_EX_NOACTIVATE 0x08000000
static DWORD GetCurrentProcessId(void) { return 4242; }
static DWORD GetCurrentThreadId(void) { return 7; }
static void hos_log(const char *f, ...) { (void)f; }
static int hos_input_held(void) { return 0; }
static int hos_bridge_key_held(void) { return 0; }
@CUT@
int main(void) {
    int bad = 0;
    (void)GetCurrentThreadId, (void)hos_bridge_key_held;
#define CHECK(x, what) do { if (!(x)) bad = 1, printf("FAIL: %s\n", what); } while (0)
    CHECK(game_in_front(), "the game drops the controller: its window is not in front (nn_hid.c game_in_front)");
    CHECK(hos_window_focused(), "the mods are told the window has no focus (game_host.c hos_window_focused)");
    CHECK(!hos_input_taken(), "the keyboard is not the game's (game_host.c hos_input_taken)");
    CHECK(audio_window_in_front(), "Mute in background silences the game (nn_audio.c audio_window_in_front)");
    return bad;
}
"""

cuts = [desktop, block(hid, "static int game_in_front(void) {"), block(game, "int hos_window_focused(void) {"),
        block(game, "int hos_input_taken(void) {"), block(audio, "static int audio_front_decide("),
        block(audio, "static int audio_window_in_front(void) {")]
cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
if not cc:
    raise SystemExit("no C compiler (CC)")
with tempfile.TemporaryDirectory() as tmp:
    source, program = Path(tmp) / "focus.c", Path(tmp) / "focus.exe"
    source.write_text(PROGRAM.replace("@CUT@", "\n".join(cuts)), encoding="utf-8")
    subprocess.run([cc, "-w", "-O1", str(source), "-o", str(program)], check=True)
    if subprocess.run([str(program)]).returncode:
        raise SystemExit(1)
print("ok: the console's window is the one in front, and the controller, the keyboard and the sound are the game's")

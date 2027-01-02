"""The Insert menu's Speaker layout (Auto, Stereo, 5.1, Mono) reaches the speakers the game is told about (host/nn_audio.c).

The real au_speakers and au_menu_output from host/nn_audio.c are compiled: the fixture saves the row's choice under the
key system/audio declares it by (game/mods/audio/mod.toml, #2434: the game writes the file), then asks the host. No
device or game is opened: the default output's channel count is a parameter of each case. That Mono and Stereo change
live and 5.1 asks for a restart is the game's (longshot-game settings_now.rs restart_value, whose test
a_restart_is_asked_for_what_the_renderer_asked_it_for checks it).

python -I -B tests/test_audio_output_menu.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from area_settings import setting  # noqa: E402
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

using DWORD = unsigned long;
#include "host/options_path.h"
const char *hos_options_file(void) { return "./longshot_options.ini"; }   // (host/options_path.c: the user folder's)
#include "tests/fixtures/game_options_stub.h"   // (the game's lines)
static char logged[256];
static void hos_log(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(logged, sizeof logged, format, args);
    va_end(args);
}
static void au_lock(void) {}
static void au_unlock(void) {}
static int device_channels, device_asked;
static int au_device_channels(void) { device_asked++; return device_channels; }
HOST
int main(int argc, char **argv) {
    assert(argc == 7);
    const char *saved = argv[2];
    device_channels = atoi(argv[3]);
    const int want = atoi(argv[4]), want_asked = atoi(argv[5]);
    if (strcmp(saved, "-")) {   /* (the lines as the game writes them: the setting's key, around others) */
        FILE *f = fopen("longshot_options.ini", "w");
        assert(f);
        fprintf(f, "output_res=1\nmicrophone=1\noptions_version=3\n");
        if (strcmp(saved, "missing")) fprintf(f, "%s=%s\n", argv[1], saved);
        fclose(f);
    }
    const int n = au_speakers();
    assert(au_speakers() == n);   /* (asked once: the second answer is the first) */
    if (n != want || device_asked != want_asked || !strstr(logged, argv[6])) {
        fprintf(stderr, "FAIL: saved %s, device %d: %d speakers (want %d), device asked %d (want %d), log \"%s\" (want \"%s\")\n",
                saved, device_channels, n, want, device_asked, want_asked, logged, argv[6]);
        return 1;
    }
    return 0;
}
"""

# (saved audio_output or "-" for no longshot_options.ini, the default output's channels,
#  the speakers the game is told, whether the device was asked, what the log says)
CASES = (
    ("-", 6, 6, 1, "the selected/default output has 6 channels"),
    ("-", 2, 2, 1, "the selected/default output has 2 channels"),
    ("0", 8, 6, 1, "the selected/default output has 8 channels"),
    ("0", 2, 2, 1, "the selected/default output has 2 channels"),
    ("1", 6, 2, 0, "stereo for the game (the Insert menu's Speaker layout)"),
    ("2", 2, 6, 0, "5.1 for the game (the Insert menu's Speaker layout)"),
    ("3", 6, 2, 0, "stereo for the game (the Insert menu's Speaker layout)"),
    ("4", 6, 2, 0, "stereo for the game (the Insert menu's Speaker layout)"),   # clamped to Mono
    ("missing", 6, 6, 1, "the selected/default output has 6 channels"),
    ("-1", 6, 6, 1, "the selected/default output has 6 channels"),
)


def between(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    audio = (ROOT / "host/nn_audio.c").read_text(encoding="utf-8")
    # (#2434 f: the row is system/audio's declaration, saved under its id; a restart for its channel layout)
    row = setting("audio_output")
    assert row and row["place"]["tab"] == "audio" and row.get("options") == ["Auto", "Stereo", "5.1", "Mono"], row
    assert row.get("restart") is True and row.get("presetExempt") is True and row.get("store") == "options", row
    name = row["id"]
    # (HOS_AUDIO_CHANNELS=2 or 6 sets this setting for a run, Stereo or 5.1: the host reads only the setting)
    assert row.get("switch") == "HOS_AUDIO_CHANNELS" and row.get("switchValues") == ["", "2", "6", ""], row
    assert "HOS_AUDIO_CHANNELS\")" not in audio, "the host reads HOS_AUDIO_CHANNELS itself again"
    now = (ROOT / "game/crates/longshot-game/src/settings_now.rs").read_text(encoding="utf-8")
    assert 'if key == "audio_output" && v == 3 { 1 } else { v }' in now, "Mono no longer restarts as Stereo"
    host = between(audio, "/* (longshot) The Insert menu's Audio output", "/* The device's format,")
    with tempfile.TemporaryDirectory(prefix="audio-output-menu-") as tmp:
        work = Path(tmp)
        source, exe = work / "fixture.cpp", work / "fixture.exe"
        source.write_text(FIXTURE.replace("HOST", host), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(source), "-o", str(exe)], check=True)
        for saved, device, want, asked, log in CASES:
            ini = work / "longshot_options.ini"
            if ini.exists():
                ini.unlink()
            subprocess.run([str(exe), name, saved, str(device), str(want), str(asked), log], cwd=work, check=True)
    print("PASS: Speaker layout: Auto follows the device, Stereo/Mono use two speakers, 5.1 uses six, HOS_AUDIO_CHANNELS "
          "sets the row")


if __name__ == "__main__":
    main()

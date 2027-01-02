"""The game's side of play (docs/dev/reference/build.md, "Play: the version folder and the profile", "Only the builder
starts the game"): the game process refuses a start without the builder's channel (hos_main.c, by source), the
profile's paths (host/longshot_profile.h: by behaviour), and the user folder, the save folder and the settings file the
builder's, its hello's (hos_main.c, nn_fs.c, options_path.c, by source). No game or GPU required.

python -I -B tests/test_game_start.py [--cc gcc]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]

HANDOVER_TEST = r"""
#include "longshot_profile.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    /* (the profile's saves: from LONGSHOT_PROFILE, a separator at its end left out; its settings file is the builder's
       choice, build_core::settings_folder) */
    static char saves[64];
    assert(longshot_profile_saves("/p/ann", '/', saves, sizeof saves) && !strcmp(saves, "/p/ann/saves"));
    assert(longshot_profile_saves("C:\\P\\", '\\', saves, sizeof saves) && !strcmp(saves, "C:\\P\\saves"));
    assert(!longshot_profile_saves(NULL, '/', saves, sizeof saves) && !longshot_profile_saves("", '/', saves, sizeof saves));
    assert(!longshot_profile_saves("/a/long/profile", '/', saves, 12));
    assert(longshot_profile_saves("/a", '/', saves, 9) && !longshot_profile_saves("/a", '/', saves, 8));
    puts("profile: ok");
    return 0;
}
"""


def sources():
    """The code agrees with itself: the game refuses a start without its channel, in both starts, before anything of
    the game runs or is written; the hand-over to a builder is gone"""
    main = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    if (ROOT / "host" / "longshot_exit.h").exists() or "hand_over(" in main or "longshot_handover" in main:
        raise SystemExit("the hand-over to a version folder's builder is back: the game refuses instead")
    refuse = main[main.index("static int started_by_builder(void) {"):]
    refuse = refuse[:refuse.index("\n}\n")]
    if "bc_claim() == 1" not in refuse or "Longshot.exe" not in refuse or "Longshot" not in refuse:
        raise SystemExit("hos_main.c: started_by_builder does not take the channel, or does not name the builder")
    calls = [m.start() for m in re.finditer(r"\n    if \(!started_by_builder\(\)\) return 1;", main)]
    if len(calls) != 2:
        raise SystemExit(f"hos_main.c: started_by_builder is checked {len(calls)} times, not once in each start")
    win = main.index("if (!narrow_paths_ok(argc, argv)) return 1;")
    if not win < calls[0] < main.index("hos_game_layout();", win):
        raise SystemExit("hos_main.c: Windows' start checks for the builder after it lays the folder out")
    linux = main.rindex("int main(int argc, char **argv) {")
    if not linux < calls[1] < main.index("hos_game_layout();", linux):
        raise SystemExit("hos_main.c: Linux's start checks for the builder after it lays the folder out")
    # (the profile: its saves/ the save folder, never the user folder, whatever --user names; its settings.toml the
    # settings file, nothing else naming one)
    # (the user and save folders are the builder's, its hello's: build_core::user_folder; the game works neither out)
    nn_fs = (ROOT / "host" / "nn_fs.c").read_text(encoding="utf-8")
    choose = nn_fs[nn_fs.index("int hos_save_dir_choose(void) {"):]
    choose = choose[:choose.index("\n}\n")]
    if 'game_builder_said("saves"' not in choose or 'game_builder_said("saves_refused"' not in choose or \
            "LONGSHOT_PROFILE" in choose or "hos_user_named" in nn_fs:
        raise SystemExit("nn_fs.c: the save folder is not the builder's choice alone (its hello's saves)")
    if "hos_user_named" in main or "longshot_profile_saves" in main or "saves_dir(" in main or \
            'game_builder_said("user", said, sizeof said)' not in main:
        raise SystemExit("hos_main.c: the user folder is not the builder's choice alone (its hello's user), or it "
                         "still moves saves")
    # (the start slot and the file of switches are the builder's: build_core::game_env's tests)
    for gone in ("load_longshot_env", "profile_start_slot", "longshot_profile_start_slot", '"HOS_START_SLOT"'):
        if gone in main:
            raise SystemExit("hos_main.c: %s is back: the builder hands the game its environment finished" % gone)
    options = (ROOT / "host" / "options_path.c").read_text(encoding="utf-8")
    if 'game_builder_said("settings", file, sizeof file)' not in options or "LONGSHOT_PROFILE" in options.split("*/", 1)[1] or \
            "HOS_OPTIONS_FILE" in options or '"--user"' in options:
        raise SystemExit("options_path.c: the settings file is not the builder's choice alone (its hello's)")
    profile_h = (ROOT / "host" / "longshot_profile.h").read_text(encoding="utf-8")
    crate = (ROOT / "builder" / "crates" / "launcher-profile" / "src" / "lib.rs").read_text(encoding="utf-8")
    for c, rust in (("LONGSHOT_PROFILE", "SWITCH"), ("LONGSHOT_PROFILE_SAVES", "SAVES")):
        value = re.search(r'#define %s "([^"]+)"' % c, profile_h).group(1)
        if f'pub const {rust}: &str = "{value}";' not in crate:
            raise SystemExit(f"host/longshot_profile.h's {c} is not launcher_profile::{rust}")
    play_rs = (ROOT / "builder" / "crates" / "build-driver" / "src" / "play.rs").read_text(encoding="utf-8")
    for line in ("pub const PROFILE_VAR: &str = launcher_profile::SWITCH;", "pub const SAVES: &str = launcher_profile::SAVES;",
                 "pub const SETTINGS: &str = launcher_profile::SETTINGS;", "pub const PROFILE_FILE: &str = launcher_profile::FILE;"):
        if line not in play_rs:
            raise SystemExit(f"play.rs: {line!r} is not there: the profile's names are launcher-profile's")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    sources()
    with tempfile.TemporaryDirectory(prefix="longshot-start-") as tmp:
        src, exe = Path(tmp) / "start_test.c", Path(tmp) / "start-test"
        src.write_text(HANDOVER_TEST, encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-write-strings", "-I", str(ROOT / "host"),
                        str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the start refused without the builder, and the profile's paths")


if __name__ == "__main__":
    main()

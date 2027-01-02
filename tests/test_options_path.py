"""The player's settings file (host/options_path.c): the one the builder chose and said in its channel's hello
(build_core::channel::Start's settings, build_core::settings_folder: the profile's settings/settings.toml, else the game
folder's settings/, its folder made and its moves and one-time copy done there, with that module's Rust tests). Built as
the game builds it (Windows with its own headers, Linux with the POSIX shim), its hello stood in for, and run from a
made-up game folder. No game: authored placeholder files only.

- the file is the builder's word alone: what it said, whatever LONGSHOT_PROFILE, --user or the switch that used to
  (HOS_OPTIONS_FILE) say; none said, none (every setting at its default), and the game works no file out itself;
- the game makes, moves and copies nothing (no settings/ folder made, no longshot_options.ini copied, a settings.ini at a
  profile's top left where it is): the builder did it before the start;
- chosen once; the log says where the file is (hos_options_log);
- the start (host/hos_main.c recover_writes): a "<name>.hosnew" that a killed write of a setting left is removed, beside the
  settings file the builder chose, language.txt and mouse_sens.txt, and the settings are left as they are;
- the Xbox app's module (LONGSHOT_UWP) has no builder to say it: settings/settings.toml in the app's LocalState, its folder made.

python -I -B tests/test_options_path.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
WINDOWS = sys.platform == "win32"
EXE = "longshot-game.exe" if WINDOWS else "longshot-game"

MAIN = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos_paths.h"   /* (first of the game's: windows.h, host/posix's on Linux) */
#include "options_path.h"
#include "hos_atomic_file.h"   /* (recover_writes' hos_atomic_remove_stale) */
#ifdef _WIN32
#define SEP '\\'
#define SEP_S "\\"
#else
#define SEP '/'
#define SEP_S "/"
#endif
const char *hos_user_dir;
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("log: "); vprintf(fmt, ap); printf("\n"); va_end(ap); }
/* (the builder's hello, game/game.h: T_SAID its "settings", asked once) */
static int asked;
int game_builder_said(const char *key, char *out, size_t cap) {
    asked++;
    const char *v = !strcmp(key, "settings") ? getenv("T_SAID") : NULL;
    if (!v || !*v || strlen(v) >= cap) return -1;
    snprintf(out, cap, "%s", v);
    return (int)strlen(out);
}
#ifdef LONGSHOT_UWP
#include "uwp_platform.h"
static LongshotUwpPlatform app;
const LongshotUwpPlatform *hos_uwp;
#endif
@RECOVER@
int main(int argc, char **argv) {
#ifdef LONGSHOT_UWP
    app.local_folder = getenv("T_LOCAL");
    hos_uwp = getenv("T_APP") ? &app : NULL;
#endif
    hos_user_dir = getenv("T_USER");
    (void)argc, (void)argv;
    hos_options_choose();
    hos_options_choose();   /* (once a process: the second call changes nothing) */
    if (getenv("T_RECOVER")) recover_writes();   /* (host/hos_main.c, as the start calls it: after the choice, before the copy) */
    hos_options_log(), hos_options_log();
    printf("asked: %d\n", asked);
    printf("file: %s\n", hos_options_file());
    return 0;
}
'''


def recover_writes_text():
    """recover_writes() of host/hos_main.c, as it is (cut out by its text, as the saves' other fixtures cut nn_fs.c)"""
    source = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    start = source.find("static void recover_writes(void) {")
    assert start >= 0, "host/hos_main.c has no recover_writes()"
    return source[start:source.index("\n}\n", start) + 3]


def same(a, b):
    return os.path.normcase(os.path.normpath(str(a))) == os.path.normcase(os.path.normpath(str(b)))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    cc = shutil.which(a.cc) or shutil.which("clang") or a.cc
    if not (ROOT / "host" / "hos_atomic_file.h").exists():   # (a tree from before the change: nothing here to kill)
        raise SystemExit("test_options_path: host/hos_atomic_file.h is not there: the start's clean-up does not use it")
    with tempfile.TemporaryDirectory(prefix="longshot-options-path-") as tmp:
        tmp = Path(tmp)
        (tmp / "main.c").write_text(MAIN.replace("@RECOVER@", recover_writes_text()))
        built, xbox = tmp / EXE, tmp / ("xbox-" + EXE)
        app = ["-DLONGSHOT_UWP", "-I", str(ROOT / "host" / "uwp")]
        if WINDOWS:
            subprocess.run([cc, "-std=gnu11", *app, "-I", str(ROOT / "host"), "-I", str(ROOT / "game"), "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "host" / "options_path.c"), str(tmp / "main.c"), "-o", str(xbox)], check=True)
            subprocess.run([cc, "-std=gnu11", "-I", str(ROOT / "host"), "-I", str(ROOT / "game"), "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "host" / "options_path.c"), str(tmp / "main.c"), "-o", str(built)], check=True)
        else:
            inc = ["-std=gnu11", "-I", str(ROOT / "host" / "posix"), "-I", str(ROOT / "host"), "-I", str(ROOT / "game")]
            obj = tmp / "options_path.o"   # (no warning in it; the shim is built as the game builds it)
            subprocess.run([cc, *inc, "-Wall", "-Wextra", "-Werror", "-c", str(ROOT / "host" / "options_path.c"), "-o", str(obj)],
                           check=True)
            subprocess.run([cc, *inc, str(obj), str(ROOT / "host" / "posix" / "win32_posix.c"), str(tmp / "main.c"), "-o", str(built),
                            "-lpthread", "-ldl"], check=True)
            subprocess.run([cc, *inc, *app, "-Wall", "-Wextra", str(ROOT / "host" / "options_path.c"), str(ROOT / "host" / "posix" / "win32_posix.c"),
                            str(tmp / "main.c"), "-o", str(xbox), "-lpthread", "-ldl"], check=True)

        def game_folder(name, beside_image=True):
            game = tmp / name / "game"
            game.mkdir(parents=True)
            if beside_image:
                (game / "image.bin").write_text("image")
            shutil.copy2(built, game / EXE)
            return game

        cwd = tmp / "cwd"
        cwd.mkdir()

        def run(game, *args, recover=False, **env):
            e = {k: v for k, v in os.environ.items()
                 if k not in ("HOS_OPTIONS_FILE", "LONGSHOT_PROFILE", "T_SAID", "T_RECOVER", "T_USER")}
            if recover:
                e["T_RECOVER"] = "1"
            e.update(env)
            r = subprocess.run([str(game / EXE), *args], cwd=cwd, env=e, capture_output=True, text=True, timeout=60)
            assert r.returncode == 0, r.stderr
            return r.stdout.split("file: ", 1)[1].strip(), r.stdout

        def builders_word():
            """the file is the one the builder said, once, whatever else says; none said is none, worked out by nobody"""
            g = game_folder("a")
            (g / "longshot_options.ini").write_text("dlss=1\n")
            (g / "settings.toml").write_text("[graphics]\nvsync = 1\n")
            prof = tmp / "profiles" / "ann"
            (prof).mkdir(parents=True)
            (prof / "settings.ini").write_text("dlss=3\n")
            said = str(tmp / "chosen" / "settings.toml")
            got, out = run(g, "--user", str(tmp / "u"), T_SAID=said, LONGSHOT_PROFILE=str(prof), HOS_OPTIONS_FILE=str(tmp / "own.ini"))
            assert same(got, said), "the builder's file: %s" % got
            assert "asked: 1" in out and out.count("options: the settings file is " + said) == 1, out
            got, out = run(g, LONGSHOT_PROFILE=str(prof))
            assert got == "" and "options: the settings file is none" in out, "none said, none: %s" % out
            assert not (g / "settings").exists() and not (prof / "settings").exists(), "the game made a settings folder"
            assert (g / "settings.toml").exists() and (prof / "settings.ini").exists(), "the game moved a file from before"
            assert not (tmp / "chosen").exists(), "the game made the builder's folder"
            return "the builder's file, asked once; none said is none; nothing made, moved or copied"

        def start_removes_what_a_kill_left():
            """recover_writes (hos_main.c) removes what a killed write of a setting left; the settings stay as they are"""
            g = game_folder("r")
            user, prof = tmp / "r" / "user-folder", tmp / "r" / "profile"
            user.mkdir(parents=True)
            (prof / "settings").mkdir(parents=True)
            own = tmp / "r" / "own.ini"   # (a settings file no run reads: HOS_OPTIONS_FILE named one)
            files = [(prof / "settings" / "settings.toml", "dlss = 4\n"), (user / "mouse_sens.txt", "2\n"),
                     (g / "language.txt", "language=de\n"), (own, "dlss=2\n")]
            for f, text in files:
                f.write_text(text)
                Path(str(f) + ".hosnew").write_text("half a write")
            run(g, "--user", str(user), recover=True, T_USER=str(user), T_SAID=str(prof / "settings" / "settings.toml"),
                HOS_OPTIONS_FILE=str(own))
            for f, text in files[:-1]:
                assert not Path(str(f) + ".hosnew").exists(), "the start left %s.hosnew (in %s)" % (f.name, f.parent.name)
                assert f.read_text() == text, "the start changed %s" % f.name
            assert Path(str(own) + ".hosnew").exists() and own.read_text() == "dlss=2\n", \
                "a settings file that no run reads was cleaned (HOS_OPTIONS_FILE)"
            return "the stand-ins of the builder's settings file, language.txt and mouse_sens.txt removed"

        def the_xbox_apps_own():
            """on the Xbox no builder starts the game: the file is the app's, and its folder is there to be written in"""
            local = tmp / "LocalState"
            local.mkdir()

            def ask(**env):
                e = {k: v for k, v in os.environ.items() if k not in ("T_SAID", "T_RECOVER", "T_LOCAL", "T_APP")}
                r = subprocess.run([str(xbox)], cwd=cwd, env={**e, **env}, capture_output=True, text=True, timeout=60)
                assert r.returncode == 0, r.stderr
                return r.stdout.split("file: ", 1)[1].strip(), r.stdout

            want = local / "settings" / "settings.toml"
            for _ in range(2):   # (the second start: its folder there already)
                got, out = ask(T_APP="1", T_LOCAL=str(local))
                assert got and same(got, want), "the app's file is %s, not %s: every setting at its default, nothing saved" % (got or "none", want)
                assert want.parent.is_dir() and not want.exists(), "its folder is not made"
                assert "options: the settings file is " + got in out, out
            for env in ({}, {"T_APP": "1"}, {"T_APP": "1", "T_LOCAL": str(local / ("x" * 5000))}):
                got, out = ask(**env)
                assert got == "" and "options: the settings file is none" in out, "no LocalState, none: %s" % out
            return "settings/settings.toml in its LocalState, the folder made; none without one"

        failed = []
        for check in (builders_word, start_removes_what_a_kill_left, the_xbox_apps_own):
            try:
                print("%s: %s" % (check.__name__, check()))
            except AssertionError as e:
                failed.append("%s: %s" % (check.__name__, e))
        for line in failed:
            print("FAIL: " + line)
        if failed:
            raise SystemExit("test_options_path: %d checks failed" % len(failed))
    print("PASS: the settings file is the builder's word alone (its hello's), chosen once and said in the log; the game makes, moves "
          "and copies nothing (the Xbox app's own in its LocalState); a killed write's .hosnew removed at the start")


if __name__ == "__main__":
    main()

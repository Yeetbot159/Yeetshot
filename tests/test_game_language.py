"""The game's language is the player's, kept with their settings: game_language=<code> in the settings (settings.toml,
under system/interface, game/crates/longshot-game options_store.rs Codec::Language; an older settings.ini's line read into
it), which an update or a rebuild never writes. No build writes language.txt now (the maintainer's call), nor the game; the
builder moves a leftover one into the settings (builder/crates/build-driver folder.rs settle_language). A player's report:
"after an update the game is in English again", because the update wrote language.txt with the launcher's language over
the one chosen in the game's menu.

- host/nn_applet.c desired_language (what the game shows): HOS_LANGUAGE, else the settings' game_language (the game's
  snapshot as the run started, HOS_SETTING_START: the code's place in the game's languages), else language.txt, else English (US); a code any case, one the game does not
  have passed over;
- gpu/vk/vk_lang.cpp (the language the renderer words its few texts in): the language the game started in by the same
  rule, the settings' value in the game's snapshot as the run started (settings_start());
- a profile's older settings file that holds only game_language= (a build's or the launcher's, written before the game
  ever started with that profile) is not yet the player's settings: the game folder's file from before is still copied in
  once, and the choice is kept in it. The builder does that copy before the start (build_core::settings_folder::carry,
  its Rust test a_game_folder_s_old_settings_are_carried_into_a_profile_once); host/options_path.c copies nothing, checked
  here. No language.txt is written at the start.

Cut out of the real sources (tests/srccut.py) and compiled with stand-ins. No game: authored placeholder files only.

python -I -B tests/test_game_language.py [--cc cc] [--cxx c++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from compiler_command import parse_compiler  # noqa: E402
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
SETTINGS_ABI = '#include "%s"' % (ROOT / "game" / "settings_abi.h").as_posix()   # (LsSettings, the game's snapshot)
WINDOWS = sys.platform == "win32"
EXE = "longshot.exe" if WINDOWS else "longshot"

TEMPLATE = ("# The game's language. Change the line below to one of the codes listed here, save, and start the game again.\n\n"
            "%s\n\n# en-US    English (US)\n# zh-Hans  Chinese (Simplified)\n")

HOST = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#else
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#endif
typedef unsigned long DWORD;
static char exe[1024];
static DWORD hos_game_path_a(char *out, DWORD cap) { snprintf(out, cap, "%s", exe); return (DWORD)strlen(out); }
static int hos_organized_build(void) { return 0; }
const char *hos_options_file(void) { const char *p = getenv("T_OPTIONS"); return p ? p : ""; }
/* (the settings file's last key= line; 0 with no file, as a host with no game: no snapshot) */
static int settings_line(const char *key, char *out, size_t cap) {
    FILE *f = fopen(hos_options_file(), "r");
    if (!f || !cap) { if (f) fclose(f); return 0; }
    char line[256];
    const size_t k = strlen(key);
    out[0] = 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, k) && line[k] == '=') snprintf(out, cap, "%.*s", (int)strcspn(line + k + 1, "\r\n"), line + k + 1);
    fclose(f);
    return 1;
}
/* (a line of the settings, as host/options_path.h hos_options_line gives it: the file's last key= line, 0 with none) */
static int hos_options_line(const char *key, char *out, size_t cap) {
    char text[256];
    if (!settings_line(key, text, sizeof text) || !text[0]) return 0;
    return snprintf(out, cap, "%s", text), 1;
}
@SETTINGS@
/* (the start's snapshot as the game makes it from the settings, host/game_settings.h HOS_SETTING_START: game_language its
   line's code, any case, as its place in the game's languages plus one, 0 none or a code it does not have; options_store.rs
   language_value. Defined after the cut, whose languages it reads) */
const LsSettings *game_settings_at_start(void);
#define HOS_SETTING_START(field, otherwise) (game_settings_at_start() ? game_settings_at_start()->field : (otherwise))
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("log: "); vprintf(fmt, ap); printf("\n"); va_end(ap); }
static int hos_atomic_write(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const int ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}
/* (the game side's game languages, game/crates/longshot-game game_language.rs: a mod on adds en-US-x-retold, played in
   en-US, and sv, played in en-GB; any other code whose first part is the game's falls back to that) */
static int hos_mod_language(const char *code, char *out, size_t cap) {
    if (!strcasecmp(code, "en-US-x-retold")) return snprintf(out, cap, "en-US"), 1;
    if (!strcasecmp(code, "sv")) return snprintf(out, cap, "en-GB"), 1;
    if (!strncasecmp(code, "fr-", 3)) return snprintf(out, cap, "fr"), 2;
    return 0;
}
typedef int SRWLOCK;   /* (one thread here: the language's lock does nothing) */
#define SRWLOCK_INIT 0
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void AcquireSRWLockShared(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockShared(SRWLOCK *l) { (void)l; }
@INI_TEXT@
@DESIRED@
const LsSettings *game_settings_at_start(void) {
    static LsSettings s;
    char text[64] = "";
    if (!settings_line("game_language", text, sizeof text)) return NULL;
    text[strcspn(text, " \t")] = 0;
    for (size_t i = 0; i < sizeof languages / sizeof *languages; i++)
        if (!_stricmp(languages[i].code, text)) s.game_language = (int32_t)i + 1;
    return &s;
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    snprintf(exe, sizeof exe, "%s", argv[1]);
    printf("language: %s\n", desired_language());
    printf("id: %s\n", hos_game_language_id());
    return 0;
}
'''

MENU = r'''
@SETTINGS@
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
namespace mkwvk {
std::string game_module_string() { return getenv("T_EXE"); }
bool organized_game() { return false; }
std::string options_path() { const char* p = getenv("T_OPTIONS"); return p ? p : ""; }
// (the start's snapshot as the game makes it from the settings, settings_start(): game_language its line's code, any case,
// as its place in the game's languages plus one; options_store.rs language_value. The cut's kGameLangs, defined after it)
const LsSettings& settings_start();
}
static int hos_atomic_write(const char* path, const void* data, size_t size) {
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    const bool ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}
namespace mkwvk::i18n {
// (the host's answer, MkwVkHost.game_language: T_PLAYED; unset, none, and the renderer's own rule)
const char* (*played_language)() = [] { return (const char*)getenv("T_PLAYED"); };
@CUT@
}  // namespace mkwvk::i18n
static bool same_code(const char* a, const char* b) {
    while (*a && std::tolower((unsigned char)*a) == std::tolower((unsigned char)*b)) a++, b++;
    return !*a && !*b;
}
const LsSettings& mkwvk::settings_start() {
    static LsSettings s{};
    static bool made = false;
    if (made) return s;
    made = true;
    FILE* f = fopen(options_path().c_str(), "r");
    char line[256], text[64] = "";
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "game_language=", 14)) snprintf(text, sizeof text, "%.*s", (int)strcspn(line + 14, " \t\r\n"), line + 14);
    if (f) fclose(f);
    for (int i = 0; i < mkwvk::i18n::kGameLangCount; i++)
        if (same_code(mkwvk::i18n::kGameLangs[i].code, text)) s.game_language = i + 1;
    return s;
}
using namespace mkwvk::i18n;
int main() {
    printf("started: %s\n", game_language().c_str());
    return 0;
}
'''

def host_program():
    src = (ROOT / "host" / "nn_applet.c").read_text(encoding="utf-8")
    desired = between(src, "static const struct { const char *code, *name; } languages[] = {", "HLE(_ZN2nn2oe18GetDesiredLanguageEv)")
    return HOST.replace("@INI_TEXT@", block(src, "static int ini_text(const char *key, char *out, size_t size) {")
                        ).replace("@DESIRED@", desired).replace("@SETTINGS@", SETTINGS_ABI)


def menu_program():
    src = (ROOT / "gpu" / "vk" / "vk_lang.cpp").read_text(encoding="utf-8")
    cut = between(src, "namespace {\nstruct GameLang {", "\nint lang_now() {")
    return MENU.replace("@CUT@", cut).replace("@SETTINGS@", SETTINGS_ABI)


def run(exe, *args, **env):
    e = {k: v for k, v in os.environ.items() if k not in ("HOS_LANGUAGE", "T_OPTIONS", "T_EXE", "T_PLAYED", "LONGSHOT_PROFILE")}
    e.update(env)
    r = subprocess.run([str(exe), *args], env=e, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr
    return r.stdout


def line(out, key):
    for text in out.splitlines():
        if text.startswith(key + ": "):
            return text[len(key) + 2:]
    raise AssertionError("no %s line in:\n%s" % (key, out))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "cc"))
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    a = p.parse_args()
    cc, cxx = parse_compiler(a.cc), parse_compiler(a.cxx)
    if not cc or not shutil.which(cc[0]) or not cxx or not shutil.which(cxx[0]):
        print("test_game_language: skipped (no C or C++ compiler: --cc %r, --cxx %r)" % (a.cc, a.cxx))
        return 0
    bad = []

    def expect(got, want, what):
        if got != want:
            bad.append("%s: %r, not %r" % (what, got, want))

    with tempfile.TemporaryDirectory(prefix="longshot-game-language-") as tmp:
        tmp = Path(tmp)
        game = tmp / "game"
        game.mkdir()
        fake_exe = game / EXE   # (where language.txt is looked for: beside it)
        fake_exe.write_text("")
        options = tmp / "profile" / "settings.ini"
        options.parent.mkdir()
        txt = game / "language.txt"

        # ---- host/nn_applet.c: what the game shows
        (tmp / "host.c").write_text(host_program(), encoding="utf-8")
        host = tmp / ("host" + (".exe" if WINDOWS else ""))
        subprocess.run(cc + ["-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-format-truncation", str(tmp / "host.c"), "-o", str(host)],
                       check=True)

        def shown(options_text=None, language="en-US", **env):
            txt.write_text(TEMPLATE % language, encoding="utf-8")
            if options_text is None:
                options.unlink(missing_ok=True)
            else:
                options.write_bytes(options_text.encode())
            out = run(host, str(fake_exe), T_OPTIONS=str(options), **env)
            return line(out, "language"), out

        got, out = shown("fps=60\ngame_language=zh-Hans\nvsync=1\n")
        expect(got, "zh-Hans", "the settings' game_language over language.txt's en-US (what an update wrote)")
        expect("game_language" in out, True, "the log line says the language came from the settings' game_language")
        expect(shown("game_language=zh-hant\r\n")[0], "zh-Hant", "a code in any case, a CRLF line end")
        txt.unlink()
        options.unlink(missing_ok=True)
        expect(line(run(host, str(fake_exe), T_OPTIONS=str(options)), "language"), "en-US", "no settings, no language.txt: English (US)")
        expect(txt.exists(), False, "no language.txt is written at the start (no template: the language is the settings')")
        expect(shown("fps=60\n", language="fr")[0], "fr", "no game_language in the settings: language.txt's")
        expect(shown(None, language="fr")[0], "fr", "no settings file: language.txt's")
        expect(shown("game_language=xx\n", language="de")[0], "de", "a code the game does not have: passed over, language.txt's")
        expect(shown("game_language=zh-Hans\n", HOS_LANGUAGE="ja")[0], "ja", "HOS_LANGUAGE over the settings")
        # (a game language a mod adds, docs/modding/i18n.md#game-languages: played in its base, its id kept)
        got, out = shown("game_language=en-US-x-retold\n", language="de")
        expect((got, line(out, "id")), ("en-US", "en-US-x-retold"), "a mod's game language: the game is told its base")
        expect("a mod's" in out, True, "the log line says the language is a mod's")
        expect(shown("game_language=SV\n")[0], "en-GB", "a mod's language of any case, its base not its code's")
        got, out = shown("game_language=fr-x-gone\n", language="de")
        expect((got, line(out, "id")), ("fr", "fr"), "a code no mod on adds: its first part, the game's")
        got, out = shown("game_language=de\n", HOS_LANGUAGE="sv")
        expect((got, line(out, "id")), ("en-GB", "sv"), "HOS_LANGUAGE naming a mod's language")
        expect(line(shown("game_language=ja\n")[1], "id"), "ja", "the game's own language: its id is its code")

        # ---- gpu/vk/vk_lang.cpp: the language the renderer words its texts in
        (tmp / "menu.cpp").write_text(menu_program(), encoding="utf-8")
        menu = tmp / ("menu" + (".exe" if WINDOWS else ""))
        subprocess.run(cxx + ["-std=c++20", "-Wall", "-Wextra", "-Wno-unused-function", str(tmp / "menu.cpp"), "-o", str(menu)],
                       check=True)

        def menu_run(options_text, language="en-US", *args, **env):
            txt.write_text(TEMPLATE % language, encoding="utf-8")
            if options_text is None:
                options.unlink(missing_ok=True)
            else:
                options.write_text(options_text, encoding="utf-8")
            return run(menu, *args, T_EXE=str(fake_exe), T_OPTIONS=str(options), **env)

        out = menu_run("game_language=zh-Hans\n")
        expect(line(out, "started"), "zh-Hans", "the menu: the language the game started in, the settings' over language.txt's")
        expect(line(menu_run("fps=60\n", "fr"), "started"), "fr", "the menu: no game_language, language.txt's")
        expect(line(menu_run("game_language=zh-Hans\n", "en-US", HOS_LANGUAGE="ko"), "started"), "ko", "the menu: HOS_LANGUAGE first")
        expect(line(menu_run("game_language=ja\n", "en-US", HOS_LANGUAGE="fr-x-retold"), "started"), "fr",
               "the menu: HOS_LANGUAGE naming a mod's game language, as its code's first part the game has")
        expect(line(menu_run("game_language=fr-CA-x-retold\n", "de", T_PLAYED="fr-CA"), "started"), "fr-CA",
               "the menu: a mod's game language, in the language the host plays it in (its Auto's language)")
        expect(line(menu_run("game_language=ja\n", "de", T_PLAYED="en-GB"), "started"), "en-GB",
               "the menu: the host's language over the renderer's own rule")
        # (the Game language row's choice and what it starts on are the game's: options_store.rs Codec::Language,
        # longshot-game game_language.rs, run by their Rust tests)

        # ---- the carry of a game folder's settings into a profile (#2794's game_language= line kept) is the builder's
        opts = (ROOT / "host" / "options_path.c").read_text(encoding="utf-8")
        folder = (ROOT / "builder/crates/build-core/src/settings_folder.rs").read_text(encoding="utf-8")
        expect("copy_adding" not in opts and "longshot_options.ini" not in opts.split("*/", 1)[1], True,
               "the carry: host/options_path.c copies no settings (the builder's build_core::settings_folder::carry does)")
        expect("fn language_line(" in folder and "game_language=ja" in folder, True,
               "the carry: the builder keeps the game_language= line and tests it")

    if bad:
        print("test_game_language: FAILED")
        for b in bad:
            print("  - " + b)
        return 1
    print("test_game_language: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())

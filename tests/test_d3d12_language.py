"""The languages on Direct3D 12 (gpu/d3d12/d3d_lang.cpp, with the Vulkan back end's gpu/vk/vk_lang.cpp built in): the status gives the
menu's language, without which the menu and every mod's texts were in English whatever language the game is in, and the Game language
and Menu language rows have their choices, where they had Auto alone:
- Auto is the language the game runs in: the host's answer, else the settings' as the run started, a part of it (fr-CA: fr), else English;
- the Menu language row's change shows at once, the Game language row's with a restart;
- no language before the settings are here: Auto's answer is kept for the run, and would be English;
- the lists are whole and in the order the rows' values have.
Compiles the three files with stand-ins for Direct3D's and Vulkan's headers; no GPU, driver or game file:

python -I -B tests/test_d3d12_language.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D, VK = ROOT / "gpu/d3d12", ROOT / "gpu/vk"

HOST = r'''#pragma once
#include <cstdint>
#include "gpu/vk/settings/settings.h"
struct MkwVkHost { void (*output_picture)(uint32_t*, uint32_t*); const char* (*engine_text)(const char*, const char*); };
namespace mkwvk { extern const MkwVkHost* host; }
namespace d3d { bool temporal_full_scale(); void logf(const char*, ...); }
'''
PATHS = '''#pragma once
#include <string>
namespace mkwvk { inline std::string game_module_string() { return "/nowhere/"; } inline bool organized_game() { return false; } }
'''
MAIN = r'''
#include <cstdio>
#include <cstdlib>
#include <string>
#include "settings/options.h"
#include "d3d_settings.h"
#include "vk_lang.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
namespace d3d { bool temporal_full_scale() { return false; } void logf(const char*, ...) {} }
const MkwVkHost* mkwvk::host = nullptr;
static std::string language() {
    LsRendererStatus st{};
    d3d::language_status(&st);
    return st.menu_lang;
}
static std::string played;
// (each run is one of the game's: started with the Game language row at argv[1], the host's language argv[2], "-" not chosen yet)
int main(int, char** argv) {
    static LsSettings first{}, now{}, later{}, wrong{};
    first.size = now.size = later.size = wrong.size = sizeof(LsSettings), first.layout = now.layout = later.layout = LS_SETTINGS_LAYOUT;
    first.game_language = atoi(argv[1]), now.game_language = later.game_language = 13;   // (changed in play: Japanese, from the next start)
    played = argv[2];
    mkwvk::i18n::played_language = [] { return played == "-" ? (const char*)nullptr : played.c_str(); };
    NEED(language().empty() && !d3d::settings_taken(&wrong, &wrong) && language().empty());
    NEED(d3d::settings_taken(&now, &first) && &mkwvk::settings_start() == &first && &mkwvk::settings_now() == &now);
    const std::string automatic = language();
    later.menu_language = 9;
    NEED(d3d::settings_taken(&later, &later) && language() == "pl" && &mkwvk::settings_start() == &first);
    later.menu_language = 1;
    NEED(language() == "en");
    later.menu_language = 0;
    NEED(language() == automatic);
    LsCapabilities c{};
    c.n_menu_langs = c.n_game_langs = 7;
    d3d::languages_caps(&c);
    for (int i = 0; i < c.n_menu_langs; i++) printf("%s|", c.menu_langs[i]);
    puts("");
    for (int i = 0; i < c.n_game_langs; i++) printf("%s|", c.game_langs[i]);
    printf("\n%s\n", automatic.c_str());
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    api = (D3D / "d3d_api.cpp").read_text(encoding="utf-8")
    for where, call in (("int api_renderer_status(LsRendererStatus* out) {", "language_status(out);"), ("int api_capabilities(LsCapabilities* out) {", "languages_caps(out);"),
                        ("const MkwVkRenderer* mkwvk_init(const MkwVkHost* host) {", "mkwvk::i18n::played_language = host->game_language;")):
        if call not in block(api, where):
            raise SystemExit(f"RED: d3d_api.cpp: {where.split('(')[0]} leaves out {call}")
    if "settings_taken(now, at_start)" not in api:
        raise SystemExit("RED: the start's settings are not taken: Auto would follow the Game language row before the restart")
    with tempfile.TemporaryDirectory(prefix="longshot-d3d12-lang-") as tmp:
        t = Path(tmp)
        (t / "settings").mkdir()
        (t / "settings/options.h").write_text(HOST, encoding="utf-8")
        (t / "vk_paths.h").write_text(PATHS, encoding="utf-8")
        for name in ("vk_lang.cpp", "vk_lang.h"):   # (beside the stand-ins, which its own folder's headers would hide)
            shutil.copy(VK / name, t)
        settings = re.sub(r'#include "d3d_(?:internal|temporal)\.h"', "", (D3D / "d3d_settings.cpp").read_text(encoding="utf-8"))
        (t / "d3d_settings.cpp").write_text('#include "settings/options.h"\n' + settings, encoding="utf-8")
        (t / "main.cpp").write_text(MAIN, encoding="utf-8")
        exe = t / "t.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(t), "-I", str(ROOT), "-I", str(D3D), "-I", str(VK),
                        *(str(t / f) for f in ("main.cpp", "vk_lang.cpp", "d3d_settings.cpp")), str(D3D / "d3d_lang.cpp"), "-o", str(exe)], check=True)

        def run(row, played):
            r = subprocess.run([str(exe), str(row), played], capture_output=True, timeout=60)
            if r.returncode:
                raise SystemExit(r.stdout.decode("utf-8", "replace"))
            return r.stdout.decode("utf-8").splitlines()

        menu, game, _ = run(0, "-")
        menu, game = menu.split("|")[:-1], game.split("|")[:-1]
        if (len(menu), len(game)) != (14, 16) or (menu[0], menu[8], menu[10], game[0], game[10], game[12]) != ("English", "Polski", "日本語", "English (US)", "Polski", "日本語"):
            raise SystemExit(f"RED: the rows' lists: {menu}, {game}")
        for row, played, want in ((0, "-", "en"), (11, "-", "pl"), (4, "-", "fr"), (16, "-", "zh-Hant"), (99, "-", "en"), (11, "de", "de"), (0, "pt-BR", "pt-BR"),
                                  (11, "en-GB", "en")):
            got = run(row, played)[2]
            if got != want:
                raise SystemExit(f"RED: Auto, the Game language row at {row} and the host's language {played}: {got}, not {want}")
    print("PASS: the languages on Direct3D 12")


if __name__ == "__main__":
    main()

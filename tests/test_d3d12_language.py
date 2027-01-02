"""The languages on Direct3D 12 (gpu/d3d12/d3d_lang.cpp, with the Vulkan back end's gpu/vk/vk_lang.cpp built in): the status gives the
menu's language, without which the menu and every mod's texts were in English whatever language the game is in, and the Game language
and Menu language rows have their choices, where they had Auto alone:
- Auto is the language the game runs in: the host's answer, else the settings' as the run started, a part of it (fr-CA: fr), else English;
- the Menu language row's change shows at once, the Game language row's with a restart;
- no language before the settings are here: Auto's answer is kept for the run, and would be English;
- the lists are whole and in the order the rows' values have;
- a menu in Chinese, Japanese or Korean only once a font with its letters is there: Windows' where it can be read, else the game's own for
  that script, handed to the game side once; in English without one, never in boxes. Fonts of this file's own making, no game's or system's.
Compiles the three files with stand-ins for Direct3D's and Vulkan's headers; no GPU, driver or game file:

python -I -B tests/test_d3d12_language.py [--cxx g++]
"""
import argparse
from pathlib import Path
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402
from test_game_font import font  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D, VK = ROOT / "gpu/d3d12", ROOT / "gpu/vk"

HOST = r'''#pragma once
#include <cstdint>
#include "gpu/vk/settings/settings.h"
struct MkwVkHost { void (*output_picture)(uint32_t*, uint32_t*); const char* (*engine_text)(const char*, const char*); };
namespace mkwvk { extern const MkwVkHost* host; }
namespace d3d { bool temporal_full_scale(); bool temporal_xess_runs(); void temporal_retry(); void logf(const char*, ...); }
'''
PATHS = '''#pragma once
#include <string>
namespace mkwvk { inline std::string game_module_string() { return "/nowhere/"; } inline bool organized_game() { return false; } }
'''
MAIN = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "settings/options.h"
#include "d3d_settings.h"
#include "vk_lang.h"
#include <fstream>
#include <iterator>
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
static size_t room = ~(size_t)0;
namespace d3d { bool temporal_full_scale() { return false; } bool temporal_xess_runs() { return false; } void temporal_retry() {} void logf(const char*, ...) {} bool memory_there(size_t n, int) { return n <= room; } }
namespace d3d { bool drs_allowed() { return false; } int drs_resolution(int) { return 0; } }   // (dynamic resolution, where d3d_settings.cpp asks for it)
const MkwVkHost* mkwvk::host = nullptr;
static std::string language() {
    LsRendererStatus st{};
    d3d::language_status(&st);
    return st.menu_lang;
}
static std::string played;
// (argv: the Menu language row's value, the font the game has or "-", the bytes there are) What the menu is in before and after the look,
// the game's fonts asked for, and how many were handed over
static int letters(char** argv) {
    static LsSettings s{};
    s.size = sizeof s, s.layout = LS_SETTINGS_LAYOUT, s.menu_language = (uint8_t)atoi(argv[2]), room = (size_t)atoll(argv[4]);
    std::string asked;
    int given = 0;
    const auto look = [&] {
        d3d::language_letters([&](const char* name) {
            asked += std::string(name) + ",";
            std::ifstream f(argv[3], std::ios::binary);
            return std::vector<unsigned char>(std::istreambuf_iterator<char>(f), {});
        }, [&](const unsigned char* bytes, size_t n) { given += bytes && n; });
    };
    look();
    NEED(asked.empty() && d3d::settings_taken(&s, &s));
    const std::string before = language();
    look(), look();
    printf("%s %s %s %d\n", before.c_str(), language().c_str(), asked.c_str(), given);
    return 0;
}
// (each run is one of the game's: started with the Game language row at argv[1], the host's language argv[2], "-" not chosen yet)
int main(int, char** argv) {
    if (!strcmp(argv[1], "letters")) return letters(argv);
    static LsSettings first{}, now{}, later{}, wrong{};
    first.size = now.size = later.size = wrong.size = sizeof(LsSettings), first.layout = now.layout = later.layout = LS_SETTINGS_LAYOUT;
    first.game_language = atoi(argv[1]), now.game_language = later.game_language = 13;   // (changed in play: Japanese, from the next start)
    played = argv[2];
    mkwvk::i18n::played_language = [] { return played == "-" ? (const char*)nullptr : played.c_str(); };
    NEED(language().empty() && !d3d::settings_taken(&wrong, &wrong) && language().empty());
    NEED(d3d::settings_taken(&now, &first) && &mkwvk::settings_start() == &first && &mkwvk::settings_now() == &now);
    for (int k = 0; k < 2; k++) d3d::language_letters([](const char*) { return std::vector<unsigned char>{}; }, [](const unsigned char*, size_t) {});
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


def named(ttf, name=True):
    """That font with a name table of its family's name (or of a copyright line alone)"""
    n = struct.unpack(">H", ttf[4:6])[0]
    tables = [(ttf[o:o + 4], *struct.unpack(">II", ttf[o + 8:o + 16])) for o in range(12, 12 + 16 * n, 16)]
    text = "Test".encode("utf-16-be")
    tables = [(tag, ttf[at:at + size]) for tag, at, size in tables]
    tables.append((b"name", struct.pack(">HHHHHHHHH", 0, 1, 18, 3, 1, 0x409, 1 if name else 0, len(text), 0) + text))
    out, body = ttf[:4] + struct.pack(">HHHH", n + 1, 0, 0, 0), b""
    for tag, data in tables:
        out += tag + struct.pack(">III", 0, 12 + 16 * (n + 1) + len(body), len(data))
        body += data + b"\0" * (-len(data) % 4)
    return out + body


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
                        *(str(t / f) for f in ("main.cpp", "vk_lang.cpp", "d3d_settings.cpp")), str(D3D / "d3d_lang.cpp"), "-I", str(ROOT / "third_party/zstd/lib"), "-D_CRT_SECURE_NO_WARNINGS", "-o", str(exe)], check=True)
        windows = t / "windows"   # (Windows' folder, as the process is told: its fonts by the path the game side reads)
        env = {**os.environ, "WINDIR": str(windows)}
        system = {code: Path(f"{windows}\\Fonts\\{name}") for code, name in re.findall(r'\{"([\w-]+)", "(\w+\.tt[cf])"', (D3D / "d3d_lang.cpp").read_text(encoding="utf-8"))}
        system["ja"].parent.mkdir(parents=True, exist_ok=True)

        def run(row, played):
            r = subprocess.run([str(exe), str(row), played], capture_output=True, timeout=60, env=env)
            if r.returncode:
                raise SystemExit(r.stdout.decode("utf-8", "replace"))
            return r.stdout.decode("utf-8").splitlines()

        menu, game, _ = run(0, "-")
        menu, game = menu.split("|")[:-1], game.split("|")[:-1]
        if (len(menu), len(game)) != (14, 16) or (menu[0], menu[8], menu[10], game[0], game[10], game[12]) != ("English", "Polski", "日本語", "English (US)", "Polski", "日本語"):
            raise SystemExit(f"RED: the rows' lists: {menu}, {game}")
        for row, played, want in ((0, "-", "en"), (11, "-", "pl"), (4, "-", "fr"), (16, "-", "en"), (99, "-", "en"), (11, "de", "de"), (0, "pt-BR", "pt-BR"),
                                  (11, "en-GB", "en")):
            got = run(row, played)[2]
            if got != want:
                raise SystemExit(f"RED: Auto, the Game language row at {row} and the host's language {played}: {got}, not {want}")

        # ---- the letters of Chinese, Japanese and Korean ----
        source = (D3D / "d3d_lang.cpp").read_text(encoding="utf-8")
        scripts = {code: (game.strip('"'), text) for code, game, text in re.findall(r'\{"([\w-]+)", "\w+\.tt[cf]", (nullptr|"[\w-]+"), "(.*?)"\}', source)}
        if list(scripts) != ["ja", "ko", "zh-Hans", "zh-Hant"] or any(len(text) != 40 for code, (_, text) in scripts.items() if code != "ja"):
            raise SystemExit(f"RED: the scripts and their letters are not read: {scripts}")
        side = (ROOT / "game/crates/ui/src/text.rs").read_text(encoding="utf-8")
        for file in system.values():
            if file.name.split("\\")[-1] not in side:
                raise SystemExit(f"RED: the game side does not read {file.name}: its letters would not be drawn")

        def letters(row, game, room=1 << 30):
            fonts = t / "game.ttf"
            fonts.write_bytes(game)
            return subprocess.run([str(exe), "letters", str(row), str(fonts), str(room)], capture_output=True, check=True, timeout=60, env=env).stdout.decode().split()

        def need(what, got, want):
            if got != want:
                raise SystemExit(f"RED: {what}: {got}, not {want}")

        rows = {"ja": 11, "ko": 12, "zh-Hans": 13, "zh-Hant": 14}
        need("a menu in Polish looks for no font", letters(9, b""), ["pl", "pl", "0"])
        for code, (name, text) in scripts.items():
            whole = named(font(*map(ord, text or "あ")))
            asked = [] if name == "nullptr" else [name + ","]   # (Japanese: the game's own is a subset, never taken)
            none = ["en", "en", *asked, "0"]
            need(f"{code}, the game's font", letters(rows[code], whole), ["en", code, *asked, "1"] if asked else none)
            need(f"{code}, no font", letters(rows[code], b""), none)
            need(f"{code}, not a font", letters(rows[code], b"x" * 4000), none)
            if asked:
                need(f"{code}, a font without one of the letters", letters(rows[code], named(font(*map(ord, text[:-1])))), none)
                need(f"{code}, a font with no family name", letters(rows[code], named(font(*map(ord, text)), name=False)), none)
                need(f"{code}, no name table", letters(rows[code], font(*map(ord, text))), none)
                need(f"{code}, no memory for it", letters(rows[code], whole, room=4 * len(whole) - 1), none)
                need(f"{code}, one too large", letters(rows[code], whole + b"\0" * (24 << 20)), none)
            system[code].write_bytes(b"no font here")
            need(f"{code}, Windows' file is no font", letters(rows[code], b""), none)
            for tag in (b"ttcf", b"\0\1\0\0"):
                system[code].write_bytes(tag + b"\0" * 16)
                need(f"{code}, Windows' font", letters(rows[code], whole), ["en", code, "0"])
            system[code].unlink()
    ui = (D3D / "d3d_ui_game.cpp").read_text(encoding="utf-8")
    if "tell_letters();" not in block(ui, "void ui_tick() {") or "host->ui_font(bytes, size)" not in block(ui, "void tell_letters() {"):
        raise SystemExit("RED: d3d_ui_game.cpp: the letters are not looked for")
    print("PASS: the languages on Direct3D 12")


if __name__ == "__main__":
    main()

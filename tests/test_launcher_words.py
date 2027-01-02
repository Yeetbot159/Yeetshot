#!/usr/bin/env python3
"""The launcher's words in the player's language (xbox/app/launcher_words.h), and its What's new tab (xbox/app/whats_new.h).

Every row, heading and guide text of the launcher has its line in the table, and every line of the table is one the launcher
says (a text changed in the code and not in the table would be English in every language, without a word). Then the look-up itself:
what stands at a `%`, the arrows around a value, capitals, and which language is taken. The version xbox/RELEASE.md announces is in the
What's new tab.

    python3 -I tests/test_launcher_words.py

Needs a C++20 compiler (CXX, or g++ or clang++).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "xbox" / "app"
LITERAL = r'"(?:[^"\\\n]|\\.)*"'
# names that are the same in every language here, and headings that are no words of the launcher's
SAME = {"Auto", "ROMFS", "ExeFS", "Module"}


def joined(text):
    """The code's string literals, those beside each other as one (the preprocessor's way), comments left out."""
    text = re.sub(r"^\s*#.*$|(?<![:\"])//[^\n]*", "", text, flags=re.M)
    out = []
    for m in re.finditer(rf"{LITERAL}(?:\s*{LITERAL})*", text):
        out.append("".join(p[1:-1] for p in re.findall(LITERAL, m[0])))
    return out


def body(text, head):
    at = text.index(head)
    end = text.index("\n    }\n", at)
    return text[at:end]


def main():
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        print("no C++ compiler")
        return 77
    launcher = (APP / "launcher.cpp").read_text(encoding="utf-8")
    rows, detail = body(launcher, "std::vector<RowItem> rows()"), body(launcher, "detail(int row) {")
    said = set()
    for m in re.finditer(rf'\{{({LITERAL}), ', rows):
        said.add(m[1][1:-1])
    # (a guide text that is one literal; those with a figure in them go by the table's own check below)
    for m in re.finditer(rf'return \{{({LITERAL}),\s*((?:{LITERAL}\s*)+)\}}', detail):
        said |= {m[1][1:-1], "".join(p[1:-1] for p in re.findall(LITERAL, m[2]))}
    for m in re.finditer(rf'return \{{({LITERAL}),', detail):
        said.add(m[1][1:-1])
    said |= set(re.findall(r'(?:hint|tr|section_label\(tr)\((?:"[A-Z/ -]+", )?"([^"]+)"\)', launcher))
    said |= {"PLAY", "GRAPHICS", "ADVANCED", "WHAT'S NEW", "GAME SETUP", "GRAPHICS & BUDGETS", "MEMORY & ADVANCED", "EVERY VERSION"}
    said -= {"Ready"} | {s for s in said if s in SAME}
    assert len(said) > 90, len(said)

    source = []
    for f in sorted(APP.glob("*.*")):
        if f.suffix in (".h", ".cpp") and f.name not in ("launcher_words_table.h", "whats_new.h", "whats_new_words.h"):
            source += joined(f.read_text(encoding="utf-8"))
    everything = "\0".join(source)
    table = (APP / "launcher_words_table.h").read_text(encoding="utf-8")
    keys = [m[1] for m in re.finditer(rf'^        \{{({LITERAL}),', table, re.M)]
    keys = [k[1:-1] for k in keys]
    bad = [k for k in keys for part in re.split(r"%|: |\. |  |(?<=an older version)|(?<=from )", k)
           if part.strip(" .():|") and part.strip().lstrip(": ") not in everything]   # (the code joins sentences, so each piece on its own)
    assert not bad, f"the table has what the launcher does not say: {bad}"
    assert len(set(keys)) == len(keys), sorted(k for k in keys if keys.count(k) > 1)

    first = (ROOT / "xbox" / "RELEASE.md").read_text(encoding="utf-8").splitlines()[0]
    version = re.search(r"\(v(\d+\.\d+\.\d+)\.\d+\)", first)[1]
    new = (APP / "whats_new.h").read_text(encoding="utf-8")
    assert f'{{"{version}", ' in new, f"{version} (xbox/RELEASE.md) is not in the What's new tab: xbox/app/whats_new.h"

    program = r'''
#include "launcher_words.h"
#include "whats_new.h"
#include <cstdio>
#include <cstring>
#include <algorithm>
using namespace longshot_xbox;
static int bad = 0;
#define CHECK(c, ...) do { if (!(c)) ++bad, std::printf("FAIL: " __VA_ARGS__), std::puts(""); } while (0)
static size_t letters(const char* s) { size_t n = 0; for (; *s; ++s) n += (*s & 0xC0) != 0x80; return n; }
static const char* const kSaid[] = {SAID};
static const char* const kRows[] = {ROWS};
int main() {
    for (const char* s : kSaid) {
        bool has = false;
        for (const Words& w : launcher_words()) has |= !std::strcmp(w.en, s);
        CHECK(has, "no line for: %s", s);
    }
    for (const Words& w : launcher_words())
        for (int l = 0; l < 6; ++l) {
            const char* t = w.in[l];
            CHECK(t && *t, "no words, language %d: %s", l + 1, w.en);
            if (!t) continue;
            const auto slots = [](const char* s) { return std::count(s, s + std::strlen(s), '%'); };
            CHECK(slots(t) == slots(w.en), "another number of %% in language %d: %s", l + 1, w.en);
            CHECK(letters(t) <= 480, "too long for the guide, language %d, %zu: %s", l + 1, letters(t), w.en);
            for (const unsigned char* c = (const unsigned char*)t; *c; ++c) CHECK(*c < 0xC6 || *c == 0xE2, "a letter that may not be in the font: %s", t);
        }
    for (const char* r : kRows)
        for (int l = 0; l < 7; ++l) CHECK(letters(in_language(l, r).c_str()) <= 19, "a row's name too long: %s", in_language(l, r).c_str());
    const auto is = [](const std::string& got, const char* want) { CHECK(got == want, "'%s', not '%s'", got.c_str(), want); };
    is(in_language(0, "Build"), "Build");
    is(in_language(1, "Update"), "Aktualisieren");
    is(in_language(9, "Update"), "Update");
    is(in_language(1, "E:\\Longshot"), "E:\\Longshot");
    is(in_language(5, "<  As set in the game  >"), "<  Jak w grze  >");
    is(in_language(1, "<  1280x720  >"), "<  1280x720  >");
    is(in_language(1, "Game from v4.4.0.0: A updates it"), "Spiel von v4.4.0.0: A aktualisiert es");
    is(in_language(1, "Game from an older version: A updates it"), "Spiel aus \xC3\xA4lterer Version: A aktualisiert es");
    is(in_language(2, "Xbox Series S  -  5.0 GB for this app. Auto applies the safer of the two graphics profiles."),
       "Xbox Series S  -  5.0 GB para esta app. Auto usa el m\xC3\xA1s seguro de los dos perfiles gr\xC3\xA1" "ficos.");
    is(in_language(1, "E:\\game  (1 of 2)  Left/Right switch; A rescans."), "E:\\game  (1 of 2)  Links/Rechts wechselt; A sucht neu.");
    is(in_language(1, "E:\\game  It is not a complete ROMFS (no Pack): choose another, or copy it again.  Left/Right switch; A rescans."),
       "E:\\game  Kein vollst\xC3\xA4ndiges ROMFS (Pack fehlt): W\xC3\xA4hle ein anderes oder kopiere es neu.  Links/Rechts wechselt; A sucht neu.");
    is(upper_words("Ground tiles"), "GROUND TILES");
    is(upper_words("M\xC3\xB6" "glich, \xC3\xA9t\xC3\xA9"), "M\xC3\x96GLICH, \xC3\x89T\xC3\x89");
    is(upper_words("za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84"), "ZA\xC5\xBB\xC3\x93\xC5\x81\xC4\x86 G\xC4\x98\xC5\x9AL\xC4\x84 JA\xC5\xB9\xC5\x83");
    const auto language = [](const char* choice, std::vector<std::string> console) { return std::string(kLauncherLanguages[launcher_language(choice, console)].code); };
    is(language("", {"de-AT", "en-US"}), "de");
    is(language("", {"ja-JP", "pl", "de"}), "pl");
    is(language("", {"ja-JP"}), "en");
    is(language("", {}), "en");
    is(language("", {"deu"}), "en");
    is(language("fr", {"de-DE"}), "fr");
    is(language("en", {"de-DE"}), "en");
    is(language("xx", {"it-IT"}), "it");
    CHECK(whats_new().size() >= 7 && whats_new().size() <= 12, "the tab's rows: %zu", whats_new().size());
    size_t texts = 0;
    for (const Version& v : whats_new()) {
        std::vector<const char*> parts = v.brought;
        parts.push_back(v.headline), parts.push_back(v.date);
        for (const char* p : parts) {
            const Words* has = nullptr;
            for (const Words& w : whats_new_words())
                if (!std::strcmp(w.en, p)) has = &w;
            CHECK(has, "What's new %s: no translations (whats_new_words.h) of: %s", v.number, p);
        }
        for (int l = 0; l < int(kLauncherLanguages.size()); ++l) {
            size_t lines = 0;
            for (const char* b : v.brought) lines += 1 + letters(news_in_language(l, b).c_str()) / 66 + 1;
            CHECK(!v.brought.empty() && lines <= 28, "%s does not fit the page in language %d: %zu lines", v.number, l, lines);
            const std::string head = news_in_language(l, v.headline);
            CHECK(letters(head.c_str()) <= 62, "%s: a headline too long for its row in language %d: %s", v.number, l, head.c_str());
            // (the page passes all it draws through the launcher's own table: it must leave these alone)
            for (const std::string& t : {head, brought_text(v, l)}) CHECK(in_language(l, t) == t, "%s, language %d: changed by the launcher's table", v.number, l);
            CHECK(!l || brought_text(v, l) != brought_text(v), "%s: English in language %d", v.number, l);
        }
    }
    for (const Words& w : whats_new_words()) {
        bool used = false;
        for (const Version& v : whats_new()) {
            used |= !std::strcmp(w.en, v.headline) || !std::strcmp(w.en, v.date);
            for (const char* b : v.brought) used |= !std::strcmp(w.en, b);
        }
        CHECK(used, "whats_new_words.h has what What's new does not say: %s", w.en);
        for (const char* t : w.in) {
            CHECK(t && *t, "no words: %s", w.en);
            for (const unsigned char* c = (const unsigned char*)t; c && *c; ++c) CHECK(*c < 0xC6 || *c == 0xE2, "a letter that may not be in the font: %s", t);
        }
        // (a row it names has the row's own name in that language, in any case and form of it that begins the same)
        for (const char* row : {"Update", "Precompile", "Recommended", "Optimise ROMFS"}) {
            if (std::string_view(w.en).substr(0, std::strlen(row)) != row) continue;
            for (int l = 1; l < int(kLauncherLanguages.size()); ++l)
                CHECK(!std::strncmp(w.in[l - 1], in_language(l, row).c_str(), in_language(l, row).size()), "the row %s has another name in language %d: %s", row, l, w.in[l - 1]);
        }
        ++texts;
    }
    CHECK(texts > 50, "%zu texts", texts);
    std::puts(bad ? "failed" : "ok");
    return bad != 0;
}
'''
    labels = {m[1] for m in re.finditer(rf'\{{({LITERAL}), ', rows)}
    program = program.replace("{SAID}", "{" + ",\n".join(f'"{s}"' for s in sorted(said)) + "}")
    program = program.replace("{ROWS}", "{" + ", ".join(sorted(labels)) + "}")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "words.cpp"
        src.write_text(program, encoding="utf-8")
        exe = Path(tmp) / ("words.exe" if os.name == "nt" else "words")
        subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{APP}", str(src), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8", errors="replace")
        print(run.stdout[-6000:])
        return run.returncode


if __name__ == "__main__":
    sys.exit(main())

"""Every text a player sees has a translation in every language the game ships: the Insert menu's rows as the mods'
mod.toml declare them (label, help, choices, hints, hintWhen, textWhen, noteWhen, lockedWhen, restartWhen, confirm,
verb, unit, defaultText, restartLabel; a text of paragraphs a text each) in the menu system mod's strings/
(game/mods/menu/strings, keyed by the English); the t("...") texts of the menu and Mods tab system mods in their own
strings/; the permissions' words (game/modapi/schema/api.toml `told`, and the risk names) in the Mods tab's, which shows
them; the engine's own texts (tr("...") in game/crates/longshot-game: the menu frame's prompts, the fallback menu) in
game/strings. A text left in English on purpose is a name (NAMES), a developer tool's (DEVELOPER: the Debug tab, the
recordings page, the developer, FPS counter and mod inspector mods), a place or item name of the cheats (the game's own
names stay English, as on main), or the same word in the languages SAME_WORD lists.

What it cannot see: a text a mod builds at run time (a template's pieces, a name from the renderer's lists, a log line
shown in a page), a text drawn by the renderer itself (gpu/vk, read by test_menu_i18n.py's staleness check only), the
builder's windows (builder/crates/ui: English-only, no catalog), whether a translation is any good, and the layout's
tabs and pages (game/mods/menu/test/text-keys.test.ts checks those, in the mods' test harness). No game, no compiler.

Run with: python -I tests/test_i18n_complete.py
"""
import json
import os
import re
import sys
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, os.path.join(ROOT, "scripts"))   # (devtools.mod_manifest: a mod's mod.toml)
from devtools import mod_manifest  # noqa: E402

MODS = ROOT / "game" / "mods"
LANGS = 13   # (the languages but English: vk_menu_i18n.cpp kLangs, test_menu_i18n.py test_languages)

# A row's fields that the menu shows as text (a list's each, a *When list's `text`s).
TEXT_FIELDS = ("label", "help", "confirm", "verb", "unit", "defaultText", "restartLabel")
LIST_FIELDS = ("options", "hints")
WHEN_FIELDS = ("hintWhen", "textWhen", "noteWhen", "lockedWhen", "restartWhen")

# Developer tools: their rows stay English.
DEVELOPER_MODS = {"developer", "fps-counter", "mod-inspector"}
DEVELOPER_TABS = {"debug", "recordings"}
# The cheats' choices that are the game's own place and item names (English, as on main: menu_i18n.h): Teleport's
# places, and the inventory's rows (their labels and their tiers).
NAMED_CHOICES = re.compile(r"^(teleport_to|inv_.*)$")
NAMED_ROWS = re.compile(r"^inv_")

# Names: the same in every language.
NAMES = {
    "A", "B", "X", "Y", "L", "R", "ZL", "ZR", "ZL + ZR", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "HDR", "V-Sync",
    "NVIDIA", "NVIDIA DLSS", "NVIDIA DLAA", "NVIDIA Reflex", "NGX", "Streamline", "AMD Anti-Lag 2", "AMD FSR 3.1", "MAKO Scaler",
    "AMD FSR 4", "AMD FSR 4 Native AA", "Intel XeSS", "Intel XeSS Native AA", "Snapdragon GSR 2", "DLSS 5", "DLSS FG",
    "DLSS FG (Streamline)", "FSR 3.1 FG", "CNN (E)", "CNN (F)", "FP16", "DualSense HD Haptics", "PlayStation 4",
    "PlayStation 5", "Steam Deck", "Switch", "Switch 2 Pro", "Xbox", "Catmull-Rom", "Lanczos", "zfast CRT",
    "Hyllian Fast", "PsychoV35", "Vanilla", "Longshot", "DLAA before the bloom", "Switch 2", "N64 / GameCube",
}
# Texts some languages write the same as English (their strings file leaves them out): the languages that may.
SAME_WORD = {
    "Handheld": {"de", "nl"},
    "MB": {"de", "es-419", "es", "it", "ja", "ko", "nl", "pl", "pt-BR", "zh-Hans", "zh-Hant"},
    "Microphone": {"fr"},
    "Minimum (4GB)": {"de", "nl"},
    "Minus": {"de", "pl"},
    "Mono": {"de", "es-419", "es", "fr", "it", "nl", "pl", "pt-BR"},
    "Native": {"fr", "nl"},
    "Normal": {"de", "es-419", "es", "fr", "pt-BR"},
    "Ocarina": {"es-419", "es", "fr", "it", "nl", "pt-BR"},
    "Per frame": {"nl"},
    "Plus": {"de", "fr", "nl", "pl"},
    "Preset %c (RX_VK_DLSS_PRESET)": {"de", "es-419", "es", "it", "nl", "pt-BR"},
    "Restart": {"pl"},
    "Standard": {"de", "fr", "it"},
    "Stereo": {"de", "it", "nl", "pl"},
    "Teleport": {"de", "nl", "pl"},
    "Transformer (K)": {"de", "es-419", "es", "fr", "it", "ja", "nl", "pl", "pt-BR", "zh-Hans", "zh-Hant"},
    "Transformer 2 (L)": {"de", "es-419", "es", "fr", "it", "ja", "nl", "pl", "pt-BR", "zh-Hans", "zh-Hant"},
    "Transformer 2 (M)": {"de", "es-419", "es", "fr", "it", "ja", "nl", "pl", "pt-BR", "zh-Hans", "zh-Hant"},
    "Ultra": {"de", "es-419", "es", "fr", "it", "nl", "pl", "pt-BR"},
    "Ultra (16GB+)": {"de", "es-419", "es", "it", "nl", "pl", "pt-BR"},
    "Volume": {"fr", "it", "nl", "pt-BR"},
    "Xbox / PC": {"de", "es-419", "es", "fr", "it", "ja", "ko", "nl", "pl", "pt-BR", "zh-Hans", "zh-Hant"},
}


def catalog(folder):
    """{language: {english: text}} of a strings folder, English's own file left out"""
    return {p.stem: json.loads(p.read_text(encoding="utf-8")) for p in sorted(Path(folder).glob("*.json"))
            if p.stem != "en"}


def wordy(text):
    """Whether a text has words to translate (not "%dx%d", "4x" or " ms" alone)"""
    return re.search(r"[A-Za-z]{2}", re.sub(r"%[-+#0]*\d*(?:\.\d+)?[lhz]*[sducxgf%]", "", text)) is not None


def paragraphs(text):
    """A text and, when it has paragraphs, each of them (the menu looks a paragraph up on its own)"""
    return [text] + (text.split("\n\n") if "\n\n" in text else [])


def row_texts():
    """{text: [where]}: every text of a shown row that is not a developer tool's"""
    out = {}
    for folder in mod_manifest.folders(MODS):
        mod = os.path.basename(folder)
        if mod in DEVELOPER_MODS:
            continue
        for s in mod_manifest.read(folder).get("settings", []):
            place = s.get("place") or {}
            if s.get("hidden") is True or place.get("tab") in DEVELOPER_TABS:
                continue
            texts = [s[f] for f in TEXT_FIELDS if isinstance(s.get(f), str)
                     and not (f == "label" and NAMED_ROWS.match(s["id"]))]
            texts += [h["label"] for h in s.get("headings") or []]
            for f in LIST_FIELDS:
                if f == "options" and NAMED_CHOICES.match(s["id"]):
                    continue
                texts += [v for v in s.get(f) or [] if isinstance(v, str)]
            for f in WHEN_FIELDS:
                v = s.get(f)
                for e in v if isinstance(v, list) else [v] if isinstance(v, dict) else []:
                    if isinstance(e, dict) and isinstance(e.get("text"), str):
                        texts.append(e["text"])
            for t in texts:
                for p in paragraphs(t):
                    out.setdefault(p, []).append("%s %s" % (mod, s["id"]))
    return out


def string_literals(source, call):
    """The literal texts a source passes to `call` ("t", "tr"), "a" + "b" joined, escapes read"""
    source = re.sub(r'"\s*\+\s*"', "", re.sub(r"\\\n\s*", "", source))
    return {json.loads('"%s"' % k) for k in re.findall(r'\b%s\(\s*"((?:[^"\\\n]|\\.)*)"' % call, source)}


def mod_t_texts(mod):
    return set().union(*(string_literals(p.read_text(encoding="utf-8"), "t")
                         for p in sorted((MODS / mod / "src").rglob("*.ts*"))))


def told_texts():
    """The permissions' words as the Mods tab shows them"""
    def walk(v):
        if isinstance(v, dict):
            if isinstance(v.get("told"), str):
                yield v["told"]
            for x in v.values():
                yield from walk(x)
        elif isinstance(v, list):
            for x in v:
                yield from walk(x)
    with open(ROOT / "game" / "modapi" / "schema" / "api.toml", "rb") as f:
        return set(walk(tomllib.load(f)))


class I18nCompleteTests(unittest.TestCase):
    def missing(self, texts, folder, allowed=lambda text, lang: False):
        """['text: languages'] of the texts some language of `folder`'s strings lacks"""
        tables = catalog(folder)
        self.assertEqual(len(tables), LANGS, "%s: a language with no strings file" % folder)
        out = []
        for text in sorted(texts):
            langs = [lang for lang, table in tables.items() if text not in table and not allowed(text, lang)]
            if langs:
                out.append("%r: %s" % (text, ", ".join(langs)))
        return out

    def test_rows_are_translated(self):
        texts = {t for t in row_texts() if wordy(t) and t not in NAMES}
        missing = self.missing(texts, MODS / "menu" / "strings", lambda t, lang: lang in SAME_WORD.get(t, ()))
        self.assertFalse(missing, "rows' texts with no translation (translate them in game/mods/menu/strings, or, "
                         "for a name, put it on NAMES):\n" + "\n".join(missing))

    def test_menu_and_mods_tab_texts_are_translated(self):
        for mod in ("menu", "mods-tab"):
            with self.subTest(mod=mod):
                texts = {t for t in mod_t_texts(mod) if wordy(t)}
                self.assertTrue(texts)
                missing = self.missing(texts, MODS / mod / "strings", lambda t, lang: lang in SAME_WORD.get(t, ()))
                self.assertFalse(missing, "%s: t() texts with no translation:\n%s" % (mod, "\n".join(missing)))

    def test_permissions_are_translated(self):
        texts = told_texts() | {"low", "medium", "high", "unsafe"}
        self.assertGreater(len(texts), 40)
        missing = self.missing(texts, MODS / "mods-tab" / "strings")
        self.assertFalse(missing, "permissions' words with no translation in the Mods tab's strings:\n"
                         + "\n".join(missing))
        # (and the Mods tab looks them up: a told text drawn as it comes is English in every language)
        source = (MODS / "mods-tab" / "src" / "main.tsx").read_text(encoding="utf-8")
        self.assertNotRegex(source, r"\{\s*\w+\.told\s*\|\|", "a permission's told drawn untranslated")
        self.assertNotRegex(source, r">\s*\{\s*\w+\.risk\s*\}", "a permission's risk drawn untranslated")

    def test_engine_texts_are_translated(self):
        texts = set().union(*(string_literals(p.read_text(encoding="utf-8"), "tr")
                              for p in sorted((ROOT / "game" / "crates" / "longshot-game" / "src").rglob("*.rs"))))
        self.assertTrue(texts)
        en = json.loads((ROOT / "game" / "strings" / "en.json").read_text(encoding="utf-8"))
        self.assertFalse(sorted(texts - set(en)), "engine texts game/strings/en.json lacks")
        missing = self.missing(set(en), ROOT / "game" / "strings")
        self.assertFalse(missing, "engine texts with no translation in game/strings:\n" + "\n".join(missing))

    def test_lists_are_current(self):
        shown = set(row_texts())
        self.assertFalse(sorted(set(SAME_WORD) - shown), "SAME_WORD texts no row shows")
        self.assertFalse(sorted(NAMES - shown), "NAMES no row shows")
        tables = catalog(MODS / "menu" / "strings")
        translated = sorted(t for t in SAME_WORD if all(t in table for table in tables.values()))
        self.assertFalse(translated, "SAME_WORD texts every language translates now")

    def test_placeholders_kept(self):
        # (the Mods tab's and the engine's strings: test_menu_i18n.py checks the menu's)
        def marks(s):
            return sorted(re.findall(r"\{[!\w|]*\}|<\w+>|%[-+#0]*\d*(?:\.\d+)?[lhz]*[sducxgf%]", s))
        for folder in (MODS / "mods-tab" / "strings", ROOT / "game" / "strings"):
            for lang, table in catalog(folder).items():
                for en, text in table.items():
                    with self.subTest(folder=folder.parent.name, lang=lang, text=en[:40]):
                        self.assertTrue(text)
                        self.assertEqual(marks(en), marks(text))


if __name__ == "__main__":
    unittest.main()

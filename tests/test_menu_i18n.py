"""The Insert menu's translations, the menu system mod's strings/<lang>.json (game/mods/menu, keyed by the renderer's English
texts): every table's texts are the menu's own (vk_menu.cpp and its modules, gpu/vk/settings/, the mods' declarations and
settings-host, game/crates/api, write each English text), every
translation keeps its text's printf conversions in order and its leading and trailing spaces (the menu joins pieces), and
the Menu language row's list (vk_menu_i18n.cpp kLangs) has a table for each of its languages but English. The Automatic prompt hint must remain
present in every translated table. No game, no compiler.

Run with: python -I tests/test_menu_i18n.py
"""
from pathlib import Path
import os
import json
import re
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from menu_model_fixture import menu_sources  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, os.path.join(ROOT, "scripts"))   # (devtools.mod_manifest: a mod's mod.toml)
from devtools import mod_manifest  # noqa: E402
VK = ROOT / "gpu" / "vk"


def c_strings(text):
    """The C string literals of a source, adjacent ones joined, escapes as written"""
    text = re.sub(r'//[^\n]*', '', text)
    text = re.sub(r'"\s*\n\s*"', '', text)
    return re.findall(r'"((?:[^"\\\n]|\\.)*)"', text)


def conversions(s):
    """The printf conversions of s in order (as vk_menu_i18n.cpp conversion() reads them; not ' ': "80% suits" is a sign)"""
    return re.findall(r'%[-+#0]*\d*(?:\.\d+)?[lhz]*[sducxgf%]', s)


# These status strings reach the ReShade menu from the renderer at run time.
RESHADE_STATUS = (
    "Waiting for the gameplay scene", "Preparing ReShade preset", "Ready for linear HDR gameplay",
    "Ready for SDR gameplay", "Use Expanded HDR for imported SDR presets.",
    "This preset requires active Native HDR", "Could not read the ReShade preset",
)


STRINGS = ROOT / "game" / "mods" / "menu" / "strings"


def c_escaped(text):
    """A text as a C string literal's body writes it (the menu's sources are read as such)"""
    return text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t")


def strings_in(value):
    """Every text in a declaration, however deep, as a C string literal's body writes it (as the tables' keys)"""
    if isinstance(value, str):
        return [c_escaped(value)] if value else []
    items = value.values() if isinstance(value, dict) else value if isinstance(value, list) else ()
    return [s for v in items for s in strings_in(v)]


def tables():
    """({code: [(english, translation)]}, [(code, name)]): the strings files, their texts as the sources write them, and
    the Menu language row's languages"""
    out = {}
    for path in sorted(STRINGS.glob("*.json")):
        table = json.loads(path.read_text(encoding="utf-8"))
        out[path.stem] = [(c_escaped(en), c_escaped(tx)) for en, tx in table.items()]
    src = (VK / "vk_lang.cpp").read_text(encoding="utf-8")
    block = src[src.index("constexpr Lang kLangs[] = {"):]
    block = block[:block.index("};")]
    langs = re.findall(r'\{"([\w-]+)", "((?:[^"\\]|\\.)*)"\}', block)
    return out, langs


class MenuI18nTests(unittest.TestCase):
    def setUp(self):
        self.tables, self.langs = tables()
        self.menu = set(c_strings(menu_sources()))   # (vk_menu.cpp's texts and its modules', gpu/vk/settings/: #1633)
        # (the system mods' settings, which the menu system mod draws and translates as
        # its own: their labels, help, choices and hints, as game/mods/*/src writes them, a Rust string's line breaks joined)
        for path in sorted((ROOT / "game" / "mods").glob("*/src/*.rs")):
            self.menu.update(c_strings(re.sub(r"\\\n\s*", "", path.read_text(encoding="utf-8"))))
        # (and a built-in mod's rows of the menu as its manifest declares them: a Rust mod's every setting, a script
        # mod's with a place)
        for folder in mod_manifest.folders(ROOT / "game" / "mods"):
            manifest = mod_manifest.read(folder)
            rust = (Path(folder) / "Cargo.toml").is_file()
            for s in manifest.get("settings", []):
                if not rust and "place" not in s:
                    continue
                self.menu.update(strings_in(s))   # (its label, help, choices, hints, a press's confirm and its other words)
        # (the lines settings-host words for the renderer's rows and state, #2434 f: game/crates/api/src/services and settings, the
        # game's own rows' texts in game/crates/longshot-game/src, the Controls grid's key names in game/crates/key-names)
        for path in sorted((ROOT / "game" / "crates" / "api" / "src" / "services").glob("*.rs")) + \
                sorted((ROOT / "game" / "crates" / "api" / "src" / "settings").glob("*.rs")) + \
                sorted((ROOT / "game" / "crates" / "host-sys" / "src").glob("*.rs")) + \
                sorted((ROOT / "game" / "crates" / "ui" / "src").glob("*.rs")) + \
                sorted((ROOT / "game" / "crates" / "key-names" / "src").glob("*.rs")) + \
                sorted((ROOT / "game" / "crates" / "longshot-game" / "src").glob("*.rs")):
            self.menu.update(c_strings(re.sub(r"\\\n\s*", "", path.read_text(encoding="utf-8"))))
        # (the menu system mod's own words, which it translates through the same tables: game/mods/menu/src)
        for path in sorted((ROOT / "game" / "mods" / "menu" / "src").glob("*.ts*")):
            # (a text split across literals joined with +, as TOGGLE_HELP's Sprint help, read as one)
            self.menu.update(c_strings(re.sub(r'"\s*\+\s*"', "", path.read_text(encoding="utf-8"))))
        # (a text of paragraphs, as a hint and its restart tag or Sprint's help: each a text of its own, "%s\n\n%s")
        self.menu.update(part for text in list(self.menu) if r"\n\n" in text for part in text.split(r"\n\n"))
        # (the names of Longshot's own ReShade presets, which the preset row shows and translates)
        for path in sorted((ROOT / "game" / "mods" / "reshade-presets" / "reshade" / "presets").glob("*.ini")):
            self.menu.update(re.findall(r"^LongshotName=(.+)$", path.read_text(encoding="utf-8"), re.M))
        runtime = set()
        for name in ("fx_runtime.cpp", "fx_preset.cpp"):
            runtime.update(c_strings((VK / "reshade" / name).read_text(encoding="utf-8")))
        self.menu.update(text for text in RESHADE_STATUS if text in runtime)

    def test_languages(self):
        self.assertEqual(self.langs[0], ("en", "English"))
        codes = [code for code, _ in self.langs]
        self.assertEqual(len(codes), len(set(codes)), "a language listed twice")
        self.assertEqual(sorted(codes[1:]), sorted(self.tables), "a language with no strings file, or a file no language reads")

    def test_texts_are_the_menus(self):
        stale = sorted({en for pairs in self.tables.values() for en, _ in pairs if en not in self.menu})
        self.assertFalse(stale, "texts no source says (renamed? then translate them again):\n" + "\n".join(map(repr, stale)))

    def test_current_hints_are_translated(self):
        # Whole-string lookup needs the complete hint. Dropping a stale entry and lowering its count is not a fix.
        hints = {
            "automatic button prompts": (
                "Those of the first controller, from its type and name (SDL's). With none, the keyboard's (the Switch's with XInput "
                "alone)."
            ),
        }
        for name, hint in hints.items():
            self.assertTrue(hint in self.menu, "%s: expected complete hint is no text of vk_menu.cpp" % name)
        for table, pairs in self.tables.items():
            keys = {en for en, _ in pairs}
            for name, hint in hints.items():
                self.assertTrue(hint in keys, "%s: missing current %s hint" % (table, name))

    def test_reshade_texts_are_translated(self):
        texts = (
            "Post-processing", "ReShade preset", "User preset file",
            "Rescan ReShade presets", "Choose a preset",
            "Warm", "Cool", "User", "HDR Vibrance", "Depth View", "Depth Haze",
            "Native HDR supports built-in and LinearHDR presets. Use Expanded HDR for imported SDR presets.",
            "Copy INI files to reshade/presets and FX and FXH files to reshade/shaders, then rescan.",
            *RESHADE_STATUS,
        )
        for text in texts:
            self.assertIn(text, self.menu)
        for table, pairs in self.tables.items():
            for text in texts:
                with self.subTest(table=table, text=text):
                    self.assertIn(text, dict(pairs))

    def test_speaker_layout_texts_are_translated(self):
        texts = ("Speaker layout",
                 "5.1 when the selected/default output has 5.1 or more speakers at startup, else stereo.")
        for text in texts:
            self.assertIn(text, self.menu)
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            for text in texts:
                with self.subTest(table=table, text=text):
                    self.assertIn(text, translated)
                    self.assertNotEqual(translated[text], text)

    def test_output_device_texts_are_translated(self):
        texts = (
            "Output device", "Where the game plays sound. Changes apply without restarting the game.",
            "Where the game plays sound. A change briefly restarts only the audio stream.",
            "Overridden by HOS_AUDIO_DEVICE", "Selected output", "Default", " (not connected)",
        )
        self.assertEqual(len(self.tables), 13)
        for text in texts:
            self.assertIn(text, self.menu)
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            for text in texts:
                with self.subTest(table=table, text=text):
                    self.assertIn(text, translated)
                    self.assertNotEqual(translated[text], text)

    def test_microphone_test_texts_are_translated(self):
        explanation = (
            r"Shows microphone signal strength, not note recognition.\n\n"
            r"- First percentage: incoming peak before gain.\n"
            r"- Second percentage: peak after Microphone gain, also shown by the bar.\n\n"
            "At 100% gain they match. Increasing gain also raises noise and can clip the signal."
        )
        gain_help = (
            "Adjust capture for YeetShot only; system volume is unchanged. Use the microphone test to see live levels "
            "while adjusting gain. Changes apply to new samples."
        )
        test_help = (
            "Start or stop microphone capture. No playback or audio files. You can adjust Microphone gain while testing. "
            "Leaving Audio, closing the menu or selecting Off stops the test; the game can still use the mic."
        )
        texts = (
            "Microphone gain", "Test microphone", gain_help, test_help, explanation,
            "Testing: %d%% -> %d%%", "Test stopped", "Microphone unavailable", "Waiting for samples", "Clipping",
            "Default fallback", " (Default fallback)", "Microphone Off", "Stop test", "Start test", "Unavailable",
        )
        self.assertEqual(len(self.tables), 13)
        for text in texts:
            self.assertIn(text, self.menu)
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            for text in texts:
                with self.subTest(table=table, text=text):
                    self.assertIn(text, translated)
                    self.assertNotEqual(translated[text], text)
            with self.subTest(table=table):
                # Keep the overview, separate percentage bullets and gain/clipping note in every language.
                self.assertEqual(translated[explanation].count(r"\n\n"), 2)
                self.assertEqual(translated[explanation].count(r"\n- "), 2)
                self.assertEqual(translated[explanation].count(r"\n"), explanation.count(r"\n"))
                self.assertEqual(conversions(translated["Testing: %d%% -> %d%%"]), ["%d", "%%", "%d", "%%"])
                self.assertIn(translated["Microphone gain"], translated[test_help])

    def test_custom_output_texts_are_translated(self):
        texts = (
            "Custom output size",
            "An Output resolution of your own, typed as width x height: your monitor's size, such as 3440x1440, 2560x1080 or "
            "2560x1600. Each side is rounded down to a multiple of 8; a size the Output resolution offers is chosen there. Empty: "
            "none. Docked only. Applies after a restart.",
            "Type the width, an x, then the height: 3440x1440.",
            "Not a size the game can draw: at least 640x360, at most 7680x2160's pixels, from 5:4 to 48:9 in shape.",
            "None", "Cancel",   # (the field's empty word and the questions' Cancel, the menu mod's; the field has no Done)
        )
        self.assertEqual(len(self.tables), 13)
        for text in texts:
            self.assertIn(text, self.menu)
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            for text in texts:
                with self.subTest(table=table, text=text):
                    self.assertIn(text, translated)
                    self.assertNotEqual(translated[text], text)

    def test_streamline_texts_are_translated(self):
        # (what the Frame generation rows and NVIDIA Reflex say while NVIDIA Streamline makes DLSS FG's frames, or could:
        # gpu/vk/settings/framegen.cpp. The restart's name keeps the table's own name of the Frame generation row)
        texts = (
            "After a restart, NVIDIA Streamline makes DLSS FG's frames and shows them at even times. Until then, NVIDIA's NGX "
            "makes them.",
            "NVIDIA Streamline runs until the game restarts, and no other maker can run beside it: until then no frames are "
            "made. This choice applies after a restart.",
            "NVIDIA DLSS Frame Generation through NVIDIA Streamline: made from the Upscaler's depth and motion, and shown at "
            "even times.",
            "With this Upscaler NVIDIA's NGX makes these frames, without NVIDIA Streamline's even pacing: choose NVIDIA DLSS "
            "or DLAA for it.",
            "Frame generation (Streamline)",
            "Who makes the frames at 2x and up. NVIDIA DLSS Frame Generation needs a temporal Upscaler (DLSS, DLAA or FSR) for "
            "the scene's depth and motion. Changes at once, or after a restart where NVIDIA Streamline makes the frames. "
            "Where Streamline could make them, a restart brings it in.",
            "NVIDIA Streamline keeps Reflex on: Off is On here.",
            "NVIDIA Streamline keeps Reflex on: Off is On here. With this menu closed and V-Sync On or Auto, the frames shown "
            "stay just under the display's refresh (116 FPS at 120 Hz).",
            "Through NVIDIA Streamline. With this menu closed and V-Sync On or Auto, the frames shown stay just under the "
            "display's refresh (116 FPS at 120 Hz).",
            "Through NVIDIA Streamline: the driver paces the frames for less latency.",
            "Through NVIDIA Streamline, the GPU's clocks kept up. With this menu closed and V-Sync On or Auto, the frames shown "
            "stay just under the display's refresh (116 FPS at 120 Hz).",
            "Through NVIDIA Streamline: the driver paces the frames for less latency, and the GPU's clocks are kept up.",
        )
        self.assertEqual(len(self.tables), 13)
        for text in texts:
            self.assertIn(text, self.menu)
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            for text in texts:
                with self.subTest(table=table, text=text):
                    self.assertIn(text, translated)
                    self.assertNotEqual(translated[text], text)
                    self.assertIn("Streamline", translated[text])   # (a product's name: never translated)
                    if "116 FPS at 120 Hz" in text:   # (the frame limit's example: its numbers kept)
                        self.assertIn("116", translated[text])
                        self.assertIn("120", translated[text])
            with self.subTest(table=table):
                self.assertIn(translated["Frame generation"], translated["Frame generation (Streamline)"])

    def test_custom_output_hint_uses_local_row_name(self):
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            with self.subTest(table=table):
                hint = translated["Your own size, from Custom output size below."]
                self.assertNotIn("Custom output size", hint)
                self.assertIn(translated["Custom output size"], hint)

    def test_colour_vision_modes_translated(self):
        texts = ("Colour vision", "Protan (red-green)",
                 "Deutan (red-green)", "Tritan (blue-yellow)",
                 "Recolours the picture for red-green or blue-yellow colour vision deficiency. Changes apply immediately.")
        self.assertTrue(set(texts) <= self.menu)
        for table, pairs in self.tables.items():
            translated = dict(pairs)
            with self.subTest(table=table):
                self.assertTrue(set(texts) <= translated.keys())

    def test_sprint_help(self):
        for prefix in ("Toggle for Sprint: On,", "With Sprint On, by default",
                       "Left stick press", "Right stick press"):
            texts = [text for text in self.menu if text.startswith(prefix) and r"\n\n" not in text]
            self.assertEqual(len(texts), 1)
            for table, pairs in self.tables.items():
                with self.subTest(table=table, text=texts[0]):
                    translated = dict(pairs)
                    self.assertIn(texts[0], translated)
                    self.assertNotEqual(translated[texts[0]], texts[0])

    def test_conversions_and_spaces(self):
        for table, pairs in self.tables.items():
            keys = [en for en, _ in pairs]
            self.assertEqual(len(keys), len(set(keys)), "%s: a text twice" % table)
            for en, text in pairs:
                self.assertTrue(text, "%s: %r has an empty translation" % (table, en))
                self.assertEqual(conversions(en), conversions(text), "%s: %r and %r" % (table, en, text))
                for side in (lambda s: s[:len(s) - len(s.lstrip(" "))], lambda s: s[len(s.rstrip(" ")):]):
                    self.assertEqual(side(en), side(text), "%s: the spaces around %r" % (table, en))


if __name__ == "__main__":
    unittest.main()

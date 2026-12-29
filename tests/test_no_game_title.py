"""No file of the tree names the game's title: docs, READMEs, comments, identifiers, log lines, tests and strings say
"the game" (or name the game's things neutrally), and no path carries it. The title's words are spelled in pieces
below so this file does not name them.

The exceptions are the few places that must name it, each with its reason (ALLOWED_FILES, ALLOWED_SPANS).

    python -I -B tests/test_no_game_title.py
"""
from pathlib import Path
import os
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]

_O, _Z = "Ocar" "ina", "Zel" "da"
TITLE = re.compile(
    r"(?i:" + _O + r"\s+of\s+time)"          # the title
    r"|(?i:" + _Z + r")"                     # the series
    r"|(?<![A-Za-z0-9])(?:o{2}t|O{2}T|O[o]t|O[o]T)(?![a-z0-9])")   # its initials, as a word or an identifier's part

# Whole files that name it, and why.
ALLOWED_FILES = {
    "README.md": "the trademark notice names the game's owner's marks",
    "website/src/lib/public-copy.ts": "the website's scrubber: it finds the title in forge text to replace it",
    "website/tests/public-copy.test.ts": "the scrubber's tests feed it the title",
    "website/tests/publication.test.ts": "the site check's test feeds it the title, to see it rejected",
    "builder/crates/game-files/src/title.rs": "the game's own name by title id, for the window's title (a .nup's name "
                                              "drops the colon the game shows)",
    "game/mods/cheats/mod.toml": "the cheats' item and song names, as the game shows them to the player",
    "game/mods/cheats/debug.json": "the Debug tools' item and song names, as the game shows them to the player",
    "xbox/app/AppxManifest.xml": "the package's description, as the console shows it: which game it runs",
    "xbox-release-notes.md": "the release page says which game it runs",
    "xbox/app/test/test_app.cpp": "made-up folders on a USB drive, named as players name theirs",
    "host/uwp/test/test_win32_uwp.c": "a made-up path and clipboard text",
    "docs/user/images/guide/manifest.json": "the guide shots' sources: each file's path and hash at a past revision",
}

# Spans allowed anywhere: names that are not ours to change.
ALLOWED_SPANS = re.compile("|".join((
    r"o{2}t-save-backups",            # the old save script's backup folder, on players' disks
    r"o{2}t-recomp",                  # an upstream project's name
    r"o{2}t-gather-fix",              # a contributor's fork's branch
    _Z.lower() + r"-o{2}t-oz",        # RenoDX's mod for the game: its folder in RenoDX's repository
    _Z.lower() + r"-totk",            # another port's folder (TOTKPort)
    _Z.lower() + r"o{2}tr",           # a reviewer's handle
    r"EvilO{2}T",                     # a contributor's handle
    r"NV_USen_Custom_" + _Z + r"\w*",  # the game's voice files' names
    r"O[o]t-GonDog",                   # another port's name, credited in our notes
    r"epd\." + _Z.lower() + r"mods\.org",  # a wiki's address
    r"nx2/o{2}t_\w+\.py",             # the builder's scripts this lifter came with
    r"Item_\w*" + _Z + r"\w*",        # the game's item keys
    _Z.lower() + r"sLullaby",           # the song's name in the Mod API (playSong, the songs' enum): the game's
    _Z + r"'s Lullaby",                # that song as the game names it
    _Z + r" \(Outfits\)",              # a mod's own name, in a contributed pipeline list's settings
    r"GONE\((?:HOS|RX_VK)_O{2}T\w*",  # switches gone: kept so a player who still sets one is told
    r"`HOS_O{2}T_[A-Z_*]*`",          # those switches in switches.md's list of the gone ones, by the names players set
)))

SKIP_DIRS = {".git", ".jj", "third_party", "node_modules", "target", "work", ".venv", "dist", "__pycache__"}


def tracked():
    """The tree's files: jj's list in a jj workspace (git's index may lag there), git's in a git checkout."""
    for marker, cmd in ((".jj", ["jj", "file", "list"]), (".git", ["git", "ls-files"])):
        if not (ROOT / marker).exists():
            continue
        try:
            out = subprocess.run(cmd, cwd=ROOT, capture_output=True, check=True).stdout.decode("utf-8")
        except (OSError, subprocess.CalledProcessError):
            continue
        files = [f.replace(os.sep, "/") for f in out.splitlines() if f]
        if files:
            return [f for f in files if not set(Path(f).parts) & SKIP_DIRS]
    found = []
    for top, dirs, names in os.walk(ROOT):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
        found += [str((Path(top) / n).relative_to(ROOT)).replace(os.sep, "/") for n in names]
    return found


def hits(rel, text):
    text = ALLOWED_SPANS.sub("", text)
    return ["%s:%d: %s" % (rel, text.count("\n", 0, m.start()) + 1, m.group(0)) for m in TITLE.finditer(text)]


class NoGameTitle(unittest.TestCase):
    def test_pattern(self):
        for text in (_O + " of Time", _O + "  of  time", _Z, _Z.upper(), "o" "ot_state", "hos_" "o" "ot_x",
                     "HOS_" "O" "OT_X", "O" "otGame", "O" "oT's", "crates/" "o" "ot/src", "control: o" "ot"):
            self.assertTrue(hits("x", text), text)
        for text in ("root", "boot_save", "foot", "Hookshot", "shoot", "Boot", "BOOT_X", "ocarina", "the game",
                     "EvilO" "OT", "o" "ot-save-backups"):
            self.assertFalse(hits("x", text), text)

    def test_no_file_names_the_title(self):
        files = tracked()
        self.assertGreater(len(files), 1000)
        found = []
        for rel in files:
            found += hits(rel, rel)
            if rel in ALLOWED_FILES:
                continue
            try:
                text = (ROOT / rel).read_text(encoding="utf-8")
            except (UnicodeDecodeError, OSError):
                continue
            found += hits(rel, text)
        self.assertEqual(found, [], "say \"the game\" (or name the game's things neutrally), or add an exception "
                                    "with its reason")

    def test_allowed_files_exist(self):
        self.assertEqual([f for f in ALLOWED_FILES if not (ROOT / f).is_file()], [])


if __name__ == "__main__":
    unittest.main()

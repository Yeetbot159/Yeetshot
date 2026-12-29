"""The commands the docs show are commands the programs have: every `longshot-builder <command>`, `Longshot.exe
<command>` (`Longshot` on Linux: the builder, as a version folder names it), `... mod <command>` and
`longshot-builder dev <command>` in a code span or a fenced block of the docs and the READMEs names one the code
dispatches, and no doc tells a modder to run the game exe's old `longshot mod <command>` (gone: the mod tools are the
builder's `mod` command). The known commands are listed here from the code, and each is checked to still be a string
its dispatcher matches, so a renamed or removed command fails here as well as a doc's typo.

    python -I -B tests/test_doc_commands.py
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILDER = "builder/crates/longshot-builder/src"

# (each command, from the file whose dispatcher matches its name)
COMMANDS = {
    f"{BUILDER}/main.rs": [
        "build", "check", "perf-report", "verify", "steam-art", "doctor", "from-source", "panic-test", "dev",
        "diagnostics", "fetch", "info", "mod", "help", "extract-romfs", "extract-models", "game",
        "sandbox-revoke",
    ],
    f"{BUILDER}/play.rs": ["play"],
}
DEV_COMMANDS = {
    # (the build's stages: main.rs's DEV_COMMANDS, taken only after `dev`)
    f"{BUILDER}/main.rs": ["build", "runtime", "image", "index", "compile", "prepare", "share", "sources", "stamps", "storage"],
    f"{BUILDER}/dev/mod.rs": ["discover", "sites", "site-hooks", "lift", "words", "profile", "decode", "facts", "disasm",
                              "tools"],
}
MOD_COMMANDS = {
    "game/crates/modtool/src/lib.rs": [
        "help", "init", "types", "schema", "permissions", "check", "format", "test", "run", "dev", "where", "doctor",
        "allow", "vendor", "pack", "shaders", "anim", "skeleton", "sites", "publish", "data", "serve", "source", "show",
        "install", "update", "remove", "search", "details", "installed", "resolve", "build-state", "settings", "pin",
        "tags", "enable", "order", "disable", "unpin", "add", "import", "emulators", "gc",
    ],
    "game/crates/modtool/src/cmd/live.rs": [
        "status", "log", "reload", "restart", "relaunch", "eval", "shot", "press", "stick", "sequence", "release",
        "wait", "teleport", "age", "option", "saves", "slots", "watch", "mem", "quit", "raw",
    ],
}

# (a program at the start of a code span or a code line, maybe after a path or `$ `, then the builder's own flags
# that may come before `mod`, then its command and the word after it)
PROGRAM = re.compile(
    r"^\s*(?:\$\s*)?(?:\S*[/\\])?(longshot-builder|Longshot\.exe|Longshot\.x86_64)"
    r"(?:\s+--(?:profile|output|cache)[ =]\S+)*\s+([a-z][a-z0-9-]*)(?:\s+([a-z][a-z0-9-]*))?"
)
OLD_MOD = re.compile(r"\blongshot mod [a-z]")
PROSE = {"or", "with", "the"}   # (a program named in a sentence of a README's file tree, not run)


def names(table):
    return {name for listed in table.values() for name in listed}


def doc_files():
    globs = ("docs/**/*.md", "README.md", "builder/**/README.md", "game/**/README*")
    for pattern in globs:
        yield from (p for p in sorted(ROOT.glob(pattern)) if "node_modules" not in p.parts and p.is_file())


def code(text):
    """(line number, text) of each fenced line and each inline code span"""
    fence = False
    for n, line in enumerate(text.splitlines(), 1):
        if line.lstrip().startswith("```"):
            fence = not fence
        elif fence:
            yield n, line
        else:
            for m in re.finditer(r"`([^`]+)`", line):
                yield n, m.group(1)


class DocCommands(unittest.TestCase):
    def test_listed_commands_are_dispatched(self):
        for table in (COMMANDS, DEV_COMMANDS, MOD_COMMANDS):
            for file, listed in table.items():
                source = (ROOT / file).read_text(encoding="utf-8")
                gone = [name for name in listed if f'"{name}"' not in source]
                self.assertEqual(gone, [], f"{file} no longer matches these commands: update this list and the docs")

    def test_docs_name_real_commands(self):
        builder, dev, mods = names(COMMANDS), names(DEV_COMMANDS), names(MOD_COMMANDS)
        bad, seen = [], 0
        for doc in doc_files():
            for n, span in code(doc.read_text(encoding="utf-8")):
                where = f"{doc.relative_to(ROOT)}:{n}: {span.strip()}"
                if OLD_MOD.search(span):
                    bad.append(f"{where} (the game exe has no mod tools: Longshot.exe mod)")
                m = PROGRAM.match(span)
                if not m or m.group(2) in PROSE:
                    continue
                seen += 1
                command, sub = m.group(2), m.group(3)
                if command not in builder:
                    bad.append(f"{where} (no command {command})")
                elif command == "mod" and sub and sub not in mods:
                    bad.append(f"{where} (no mod command {sub})")
                elif command == "dev" and sub and sub not in dev:
                    bad.append(f"{where} (no dev command {sub})")
        self.assertGreater(seen, 100, "the docs' commands were not found: the pattern no longer matches them")
        self.assertEqual(bad, [], "docs name commands the programs do not have:\n" + "\n".join(bad))


if __name__ == "__main__":
    unittest.main()

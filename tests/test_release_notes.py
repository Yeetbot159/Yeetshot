#!/usr/bin/env python3
"""A release's page holds that version's notes alone (.github/workflows/release.yml, xbox/RELEASE.md).

4.0.46's page was 50 KB: its own notes, then those of the 13 versions before it. RELEASE.md begins with one title that names the
version, and the workflow cuts it at the next title: its own command is run here over notes of two versions.
Needs no game files. Exit code 0 = pass.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
notes = (ROOT / "xbox/RELEASE.md").read_text(encoding="utf-8")
flow = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
bad = []

titles = re.findall(r"^# .*", notes, re.M)
if len(titles) != 1 or not notes.startswith("# ") or not re.search(r"\(v\d+\.\d+\.\d+\.0\)", titles[0]):
    bad.append(f"xbox/RELEASE.md needs one title, its first line, with the version as (vX.Y.Z.0): {titles}")

if re.findall(r"body_path: (\S+)", flow) != ["release-notes.md"]:
    bad.append("the release's text is not the cut notes")
cut = re.search(r"run: (awk .*?) xbox/RELEASE\.md > release-notes\.md", flow)
if not cut:
    bad.append("the workflow does not cut the notes at the next version")
else:
    with tempfile.TemporaryDirectory() as d:
        two = Path(d) / "two.md"
        two.write_text("# New (v4.1.0.0)\n\n## A part\n- a line\n# Old (v4.0.46.0)\n\nold text\n", encoding="utf-8")
        got = subprocess.run(["bash", "-c", f'{cut[1]} "$1"', "-", str(two)], capture_output=True, text=True).stdout
    if got != "# New (v4.1.0.0)\n\n## A part\n- a line\n":
        bad.append(f"the cut notes of two versions are {got!r}")

if bad:
    sys.exit("FAIL: " + "\n      ".join(bad))
print("PASS: a release's page holds its own version's notes")

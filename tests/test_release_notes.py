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

# what a run makes, asked of the workflow's own step: a tag's or a hand-started release's tag, a nightly, or neither
look = re.search(r"- id: look\n.*?run: \|\n(.*?)\n        env:", flow, re.S)
version = re.search(r"\(v(\d+\.\d+\.\d+)\.0\)", titles[0])[1] if titles else ""
branch = ("refs/heads/xbox-series-5gb", "xbox-series-5gb", "branch")
CASES = [   # (what starts it, its ref, stable asked for, the version's tag is there: the release, the nightly; None: it stops)
    ("workflow_dispatch", branch, "false", False, ("", "yes")),
    ("workflow_dispatch", branch, "true", False, (f"xbox-v{version}", "no")),
    ("workflow_dispatch", branch, "true", True, None),
    ("workflow_dispatch", ("refs/heads/other", "other", "branch"), "true", False, None),
    ("push", (f"refs/tags/xbox-v{version}", f"xbox-v{version}", "tag"), "", True, (f"xbox-v{version}", "no")),
    ("schedule", branch, "", False, ("", "yes")),
]
for event, (ref, name, kind), stable, there, want in CASES if look else []:
    with tempfile.TemporaryDirectory() as d:
        out, gh = Path(d) / "out", Path(d) / "gh"
        gh.write_text(f"#!/bin/sh\ncase \"$*\" in *tags/xbox-v*) exit {0 if there else 1};; esac\necho 0\n", encoding="utf-8")
        gh.chmod(0o755), out.touch()
        ran = subprocess.run(["bash", "-e", "-c", look[1]], capture_output=True, text=True, cwd=ROOT, env={
            "PATH": f"{d}:/usr/bin:/bin", "GITHUB_OUTPUT": str(out), "GH_REPO": "o/r", "EVENT": event, "REF": ref, "REF_NAME": name,
            "REF_TYPE": kind, "STABLE": stable, "SHA": "1"})
        said = dict(l.split("=", 1) for l in out.read_text(encoding="utf-8").splitlines())
    got = None if ran.returncode else (said.get("release"), said.get("nightly"))
    if got != want:
        bad.append(f"{event} on {name}, stable {stable or 'not asked'}, the tag {'there' if there else 'not there'}: {got}, not {want}: {ran.stderr}")
if not look:
    bad.append("the workflow has no step that looks at what to make")

if bad:
    sys.exit("FAIL: " + "\n      ".join(bad))
print("PASS: a release's page holds its own version's notes, and a run makes the release or the nightly it should")

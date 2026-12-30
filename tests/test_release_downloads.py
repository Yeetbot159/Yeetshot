#!/usr/bin/env python3
"""A GitHub release is built from pinned bytes alone, and its signing key does not outlive its step.

The release builds took llvm-mingw, the headers, FFmpeg and zstd from the network and ran or linked them unchecked, whatever
numpy and DirectX-Headers were newest went into the app, a third party's action was named by a tag its owner can move, and the
private key SHA256SUMS is signed with stayed in the runner's folder while that action ran. Read here, in every workflow and
action under .github and in scripts/ci/pack-builder.ps1:
- each action is named by its commit;
- each file downloaded has its SHA-256 compared before anything reads it, there or in the setup's fetch.ps1, and is the one
  tools.lock names when its address is one of tools.lock's;
- pip installs from a list with hashes alone; another project's source is one commit;
- a signing key is deleted in the step that writes it, also when the step fails.
No network, no game file:

    python -I -B tests/test_release_downloads.py
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FLOWS = sorted(p for p in (ROOT / ".github").rglob("*.yml"))
SETUP = ROOT / ".github" / "actions" / "xbox-setup"
PS1 = [ROOT / "scripts" / "ci" / "pack-builder.ps1"]
CODE = {p.relative_to(ROOT).as_posix(): "\n".join(line for line in p.read_text(encoding="utf-8").splitlines() if not line.lstrip().startswith("#"))
        for p in FLOWS + PS1}


def steps(text):
    """The steps of a workflow or an action, as text"""
    return re.split(r"(?m)^ {4,6}- (?=name:|uses:|id:|run:)", text)[1:]


class Pinned(unittest.TestCase):
    def test_the_files_are_read(self):
        self.assertGreater(len(FLOWS), 3)
        self.assertGreater(sum(len(steps(t)) for t in CODE.values()), 20)

    def test_every_action_is_named_by_its_commit(self):
        for name, text in CODE.items():
            for used in re.findall(r"(?m)^\s*(?:- )?uses:\s*(\S+)", text):
                if not used.startswith("./"):
                    self.assertRegex(used, r"@[0-9a-f]{40}$", name)

    def test_every_file_downloaded_is_compared(self):
        for name, text in CODE.items():
            for m in re.finditer(r"Invoke-WebRequest\b.*?-OutFile\s+(\"[^\"]+\"|\S+)", text):
                file = m[1]
                after = text[m.end():]
                check = re.search(r"Get-FileHash\s+%s\s+-Algorithm SHA256.*?\n\s*if \(\$sha -ne [^)]+\) \{ throw" % re.escape(file), after, re.S)
                self.assertTrue(check, "%s: %s is used unchecked" % (name, file))
                self.assertNotIn(file, after[:check.start()].replace("-MaximumRetryCount", ""), "%s: %s is used before its check" % (name, file))

    def test_the_setups_download_is_compared(self):
        script = (SETUP / "fetch.ps1").read_text(encoding="utf-8")
        self.assertRegex(script, r"(?s)Invoke-WebRequest \$Url -OutFile \$File.*\$got = \(Get-FileHash \$File -Algorithm SHA256\).*"
                                 r"if \(\$got -ne \$Sha256\) \{\s*Remove-Item \$File\s*throw ")
        lock = (ROOT / "tools.lock").read_text(encoding="utf-8")
        seen = 0
        for name, text in CODE.items():
            for url, sha in re.findall(r"& \$fetch \$(\w+) \S+(.*)", text):
                seen += 1
                address = re.search(r"\$%s = \"(https://[^\"]+)\"" % url, text)[1]
                pinned = {line.split()[4] for line in lock.splitlines() if line.startswith("tool ") and address in line.split()}
                self.assertEqual({sha.strip()}, pinned, "%s: $%s" % (name, url))
        self.assertGreaterEqual(seen, 3)

    def test_pip_takes_hashed_files_alone(self):
        for name, text in CODE.items():
            for line in re.findall(r"(?m)^\s*(?:python -m )?pip install.*", text):
                self.assertIn("--require-hashes", line, name)
                self.assertRegex(line, r"--only-binary[ =]:all:", name)
        lists = sorted(SETUP.glob("requirements*.txt"))
        self.assertTrue(lists)
        for file in lists:
            listed = [line for line in file.read_text(encoding="utf-8").splitlines() if line and not line.startswith("#")]
            self.assertTrue(listed, file.name)
            for line in listed:
                self.assertRegex(line, r"^[a-z0-9]+==[0-9.]+( --hash=sha256:[0-9a-f]{64})+$", file.name)

    def test_another_projects_source_is_one_commit(self):
        for name, text in CODE.items():
            for line in re.findall(r"git clone.*", text):
                self.assertIn("$FROM", line, name)   # (this repository itself, to copy it)
            for line in re.findall(r"git .*\bfetch .*https:.*", text):
                self.assertRegex(line, r" [0-9a-f]{40}$", name)

    def test_the_signing_key_goes_with_its_step(self):
        seen = 0
        for name, text in CODE.items():
            for step in steps(text):
                if "release.pem" not in step:
                    continue
                seen += 1
                self.assertRegex(step, r"(?s)try \{.*WriteAllText\(\$key.*\} finally \{\s*Remove-Item [^\n]*\$key", name)
        self.assertEqual(seen, 2)


if __name__ == "__main__":
    unittest.main()

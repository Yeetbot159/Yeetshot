"""Every link from one of the repository's Markdown pages to a file of the repository leads to one that is there.
(The files that hold the vendored code and the website's own pages are left out.)

    python -I -B tests/test_doc_links.py
"""
from pathlib import Path
import re
import subprocess
import sys
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]
pages = subprocess.run(["git", "ls-files", "-z", "*.md"], cwd=ROOT, capture_output=True, check=True).stdout.decode().split("\0")
bad, links = [], 0
for page in filter(None, pages):
    if page.startswith(("third_party/", "website/")) or not (ROOT / page).exists():
        continue
    text = re.sub(r"```.*?```", "", (ROOT / page).read_text(encoding="utf-8"), flags=re.S)
    for target in re.findall(r"\]\(([^)\s]+)\)", text):
        if re.match(r"[a-z]+:|#|<", target):
            continue
        links += 1
        if not ((ROOT / page).parent / unquote(target.split("#")[0])).exists():
            bad.append("%s: %s" % (page, target))
for b in bad:
    print("FAIL: no such file:", b)
if links < 100:
    sys.exit("FAIL: only %d links were found: the check no longer reads the pages" % links)
print("%d links, %d lead nowhere" % (links, len(bad)))
sys.exit(1 if bad else 0)

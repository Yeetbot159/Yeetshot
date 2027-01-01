"""A release has the machines before the pull requests' checks (scripts/ci/release_first.py, .github/workflows/release-first.yml): which
checks are cancelled for it, which are started again after it, and that the workflow is the one that does it. And the game-free checks run for a
pull request that is ready for review, not for a draft (.github/workflows/checks.yml). Nothing is asked of GitHub.

    python -I -B tests/test_release_first.py
"""
import datetime
import importlib.util
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("release_first", ROOT / "scripts/ci/release_first.py")
rf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rf)
NOW = datetime.datetime(2027, 1, 2, 12, 0, tzinfo=datetime.timezone.utc)


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def check(i, status, conclusion=None, sha="a", event="pull_request", at="2027-01-02T11:00:00Z", made="2027-01-02T10:00:00Z"):
    return {"id": i, "status": status, "conclusion": conclusion, "head_sha": sha, "event": event, "updated_at": at, "created_at": made}


def release(status, event="workflow_dispatch", sha="r"):
    return {"status": status, "event": event, "head_sha": sha}


need(rf.builds(release("queued"), "") and rf.builds(release("in_progress", sha="n"), "n"), "a release asked for is not seen")
need(not rf.builds(release("completed"), ""), "a release that ended still counts")
need(not rf.builds(release("queued", "schedule", "n"), "n") and rf.builds(release("queued", "schedule", "x"), "n"),
     "the night's run without anything to build stops the checks, or the one with something does not")

checks = [check(1, "in_progress"), check(2, "queued", sha="b"), check(3, "completed", "success"),
          check(4, "in_progress", event="push"), check(5, "queued", event="workflow_dispatch")]
need(rf.to_cancel([release("queued")], checks) == [1, 2], "a release takes the place of pull requests' checks that go on, and of nothing else")
need(rf.to_cancel([], checks) == [], "checks are cancelled with no release to make room for")

ended = [check(10, "completed", "cancelled"),
         check(11, "completed", "cancelled", "b"), check(12, "completed", "success", "b"),    # (started again by hand, and passed)
         check(13, "completed", "failure", "c"),
         check(14, "completed", "cancelled", "old"),                                          # (the pull request moved on, or is closed)
         check(15, "completed", "cancelled", "d", at="2026-12-20T00:00:00Z"),
         check(16, "completed", "cancelled", "e", event="push"),
         check(17, "queued", None, "f"),
         check(19, "completed", "cancelled", "g"), check(18, "completed", "success", "g"),
         check(20, "completed", "cancelled", "h", made="2027-01-01T19:02:00Z")]               # (from before drafts had none)
heads = {**dict.fromkeys("abcdefg", True), "h": True}
need(rf.to_start([], ended, heads, NOW) == [10, 19], f"started again: {rf.to_start([], ended, heads, NOW)}, not 10 and 19 alone")
need(rf.to_start([], ended, {**heads, "h": False}, NOW) == [10, 19, 20], "one that is ready for review is not started again")
need(rf.to_start([release("queued")], ended, heads, NOW) == [], "checks are started again while the next release is built")

flow = (ROOT / ".github/workflows/release-first.yml").read_text(encoding="utf-8")
names = re.search(r"workflows: \[(.*)\]", flow)[1]
for file in (*rf.RELEASES, rf.CHECKS):   # (a workflow is followed by its name: renamed, it would be followed no more)
    name = re.search(r"^name: (.*)$", (ROOT / ".github/workflows" / file).read_text(encoding="utf-8"), re.M)[1]
    need(f'"{name}"' in names, f"{file} is named {name}, which release-first.yml does not follow")
need("types: [requested, completed]" in flow, "the workflow does not start as a release is asked for, or as it ends")
# (it may cancel and start runs: it takes no code and no text of a pull request's)
need("permissions: {}" in flow and "contents: write" not in flow, "the workflow may do more than it has to")
need("head_sha" not in flow and "head_branch" not in flow and "ref:" not in flow, "the workflow takes something of the run it follows")

checks = (ROOT / ".github/workflows/checks.yml").read_text(encoding="utf-8")
types = re.search(r"  pull_request:\n(?:    .*\n)*?    types: \[(.*?)\]", checks)
need(types and {"opened", "synchronize", "reopened", "ready_for_review"} <= set(types[1].split(", ")), "a draft marked ready is not checked")
job = re.search(r"\n  tests:\n(?:    .*\n|\n)*", checks)[0]
need(re.search(r"^    if: github.event_name != 'pull_request' \|\| !github.event.pull_request.draft$", job, re.M), "the game-free checks run for a draft")
print("a release has the machines before the pull requests' checks, which are started again after it")

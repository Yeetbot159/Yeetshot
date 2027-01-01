#!/usr/bin/env python3
"""A release comes before the pull requests' checks (.github/workflows/release-first.yml). GitHub starts jobs in the order they were asked
for and has no priority to give them, and this account's jobs share a few machines: a release waited behind a dozen pull requests' checks.

    release_first.py make-room    a release began, or a pull request's checks while one is built: those checks are cancelled
    release_first.py give-back    no release is built any more: the checks cancelled last are started again, where the pull request is
                                  still open and still at the commit they were for

Needs gh, GH_TOKEN (actions: write) and GH_REPO. Only runs of checks.yml for pull requests are ever cancelled or started: what it reads
from a pull request is its state, its commit's hash and nothing else."""
import datetime, json, subprocess, sys, time

RELEASES = ("release.yml", "pc-release.yml")
CHECKS = "checks.yml"
GOING = ("queued", "in_progress", "waiting", "pending", "requested")
BACK_DAYS = 2   # (checks cancelled longer ago stay so)
# (a run started again goes by the checks.yml it was made with: from before this, it runs the game-free checks for a draft too. Of no use
# BACK_DAYS later)
DRAFT_RULE = "2027-01-01T19:50:00Z"


def builds(release, nightly):
    """Whether this run of a release's has something to build. Each night's looks for a minute and ends when the last nightly (the commit
    `nightly`) has it all: nobody's checks start over for that."""
    return release["status"] in GOING and not (release["event"] == "schedule" and release["head_sha"] == nightly)


def to_cancel(going, checks):
    """The ids of the checks that make room. going: the releases being built; none: no check goes."""
    if not going:
        return []
    return [c["id"] for c in checks if c["event"] == "pull_request" and c["status"] in GOING]


def to_start(going, checks, heads, now):
    """The ids of the checks to start again: none while a release is built. heads: the commit each open pull request is at, and whether
    it is a draft. Of each commit its newest run counts: one that passed, failed or runs already is left alone."""
    if going:
        return []
    since = (now - datetime.timedelta(days=BACK_DAYS)).strftime("%Y-%m-%dT%H:%M:%SZ")
    newest = {}
    for c in checks:
        if c["event"] == "pull_request" and c["head_sha"] in heads:
            if c["head_sha"] not in newest or c["id"] > newest[c["head_sha"]]["id"]:
                newest[c["head_sha"]] = c
    return sorted(c["id"] for c in newest.values()
                  if c["status"] == "completed" and c["conclusion"] == "cancelled" and c["updated_at"] >= since
                  and not (heads[c["head_sha"]] and c["created_at"] < DRAFT_RULE))


def gh(path, post=False):
    r = subprocess.run(["gh", "api", *(["-X", "POST"] if post else []), path], capture_output=True, text=True, timeout=60)
    if r.returncode:
        raise RuntimeError(f"{path}: {r.stderr.strip()[:300]}")
    return json.loads(r.stdout) if r.stdout.strip() else {}


def runs(workflow):
    return gh(f"repos/{{owner}}/{{repo}}/actions/workflows/{workflow}/runs?per_page=100")["workflow_runs"]


def going():
    """The releases that are being built, or wait for a machine"""
    try:
        nightly = gh("repos/{owner}/{repo}/git/ref/tags/xbox-nightly")["object"]["sha"]
    except RuntimeError:   # (none yet)
        nightly = ""
    return [r for w in RELEASES for r in runs(w) if builds(r, nightly)]


def each(ids, what, said):
    for i in ids:
        try:
            gh(f"repos/{{owner}}/{{repo}}/actions/runs/{i}/{what}", post=True)
            print(f"{said}: run {i}")
        except RuntimeError as e:   # (it ended meanwhile, or is too old to start again: the others go on)
            print(f"::warning::run {i} was not {said}: {e}")


def main(what):
    if what == "make-room":
        ids = to_cancel(going(), runs(CHECKS))
        each(ids, "cancel", "cancelled")
        print(f"{len(ids)} pull request checks wait for the release")
        return
    # (a cancelled run takes a moment to end, and a release that had nothing to build ends at once: looked at twice)
    for wait in (0, 90):
        time.sleep(wait)
        heads = {p["head"]["sha"]: p["draft"] for p in gh("repos/{owner}/{repo}/pulls?state=open&per_page=100")}
        ids = to_start(going(), runs(CHECKS), heads, datetime.datetime.now(datetime.timezone.utc))
        each(ids, "rerun", "started again")


if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] not in ("make-room", "give-back"):
        sys.exit(__doc__)
    main(sys.argv[1])

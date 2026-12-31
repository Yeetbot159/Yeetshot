"""The copy of a release to CodeFloe (scripts/ci/codefloe_releases.py), against a made-up CodeFloe: no network.

- a release that is there stays there, with files that belong together: a creation, an upload or a request that fails leaves the
  old copy whole, or one that the next run finishes;
- the first copy of a release is a draft until every file is there;
- what a failed run left goes with the next, and is never taken for a copy.

The made-up one does what the real one (Forgejo 17) did on 2026-12-31: a tag keeps its entry when its release is deleted, and
another release renamed to that tag gets 500. The nightly was gone from CodeFloe by it.

    python -I -B tests/test_codefloe_releases.py
"""
from pathlib import Path
import os
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts/ci"))
import codefloe_releases as tool  # noqa: E402

there, tags, next_id = {}, {"xbox-nightly"}, [1]   # (the tags are pushed before the releases are copied)
calls = {"left": None, "n": 0}                     # (left: how many changes are still taken; None: all)
github = {"tag_name": "xbox-nightly", "name": "Nightly", "prerelease": True, "draft": False, "html_url": "x", "body": "notes", "assets": []}
NAMES = ("Longshot.msix", "SHA256SUMS", "SHA256SUMS.sig")


def nightly(n):
    github["body"] = "notes %d" % n
    github["assets"] = [{"name": name, "digest": str(n), "browser_download_url": "%d/%s" % (n, name)} for name in NAMES]


def new_id():
    next_id[0] += 1
    return next_id[0]


def change():
    """A request that changes something: refused once `left` are used up"""
    if calls["left"] is not None:
        if not calls["left"]:
            raise RuntimeError("refused")
        calls["left"] -= 1
    calls["n"] += 1


def call(url, token=None, method="GET", data=None):
    if url.startswith(tool.GITHUB):
        return [github]
    if method == "GET":
        return [{**r, "assets": [dict(a) for a in r["assets"]]} for r in there.values()]
    change()
    if method == "POST":
        assert all(r["tag_name"] != data["tag_name"] for r in there.values()), "409: a second release of " + data["tag_name"]
        i = new_id()
        there[i] = {"id": i, "assets": [], **data}
        return dict(there[i])
    release, _, asset = url.split("/releases/")[1].partition("/assets/")
    r = there[int(release)]
    if asset:
        a = next(a for a in r["assets"] if a["id"] == int(asset))
        if method == "DELETE":
            r["assets"].remove(a)
        else:
            a.update(data)
    elif method == "DELETE":
        tags.add(r["tag_name"])
        del there[int(release)]
    else:
        assert data.get("tag_name", r["tag_name"]) == r["tag_name"] or data["tag_name"] not in tags, "500: the tag has its entry"
        r.update(data)


def upload(url, path, token):
    change()
    there[int(url.split("/releases/")[1].split("/")[0])]["assets"].append(
        {"id": new_id(), "name": url.split("?name=")[1], "from": path.read_text(encoding="utf-8")})


class Curl:
    @staticmethod
    def run(argv, check):
        Path(argv[argv.index("-o") + 1]).write_text(argv[-1].split("/")[0], encoding="utf-8")


def seen():
    """What a visitor sees of the nightly: {file: which nightly it is of}, None when there is none"""
    shown = [r for r in there.values() if not r["draft"]]
    assert len(shown) < 2, shown
    return {a["name"]: a["from"] for a in shown[0]["assets"]} if shown else None


def whole(n):
    return {name: str(n) for name in NAMES}


def run():
    try:
        tool.main()
        return True
    except RuntimeError:
        return False


tool.call, tool.upload, tool.check, tool.subprocess = call, upload, lambda folder: None, Curl
os.environ["CODEFLOE_TOKEN"] = "t"

# (the first copy, broken off after each of its requests: nobody sees a part of it, and the next run makes it)
nightly(1)
for left in range(100):
    there.clear()
    calls.update(left=left)
    done = run()
    assert seen() == (whole(1) if done else None), "FAIL: broken off after %d requests a visitor sees %s" % (left, seen())
    calls.update(left=None)
    assert run() and seen() == whole(1) and len(there) == 1, "FAIL: the next run does not make it: %s" % there
    if done:
        break
assert done and left > 3
calls.update(n=0)
assert run() and calls["n"] == 0, "FAIL: an unchanged release is copied again"

# (a new nightly over it, broken off after each of its requests)
for left in range(100):
    there.clear()
    nightly(1)
    calls.update(left=None)
    assert run()
    nightly(2)
    calls.update(left=left)
    done = run()
    got = seen()
    assert got is not None, "FAIL: broken off after %d requests CodeFloe has no nightly" % left
    mine = {n: v for n, v in got.items() if n in NAMES}
    # (the files are changed one by one once all are there: from there on one can be missing or newer, never before)
    assert left > len(NAMES) or mine == whole(1), "FAIL: an upload that fails leaves %s" % got
    calls.update(left=None)
    assert run() and seen() == whole(2) and len(there) == 1, "FAIL: the next run does not finish it: %s" % there
    if done:
        break
assert done and left > 6
assert "notes 2" in next(iter(there.values()))["body"]

# (what the version of 2026-12-31 left: a draft under a name of its own, the tag with no release)
left_over = {"id": 900, "tag_name": "xbox-nightly" + "-being-copied", "draft": True, "body": tool.mark(github), "assets": []}
there.clear()
there[900] = left_over
assert run() and seen() == whole(2) and 900 not in there, "FAIL: %s" % there
print("PASS: CodeFloe keeps the release it has while the new files come")

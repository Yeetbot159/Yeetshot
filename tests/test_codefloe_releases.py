"""The copy of a release to CodeFloe (scripts/ci/codefloe_releases.py), against a made-up CodeFloe: no network.

- the copy that is there is removed only once the new one has every file: a creation or an upload that fails leaves it;
- CodeFloe takes no second release of a tag, so the new one waits as a draft under a name of its own;
- what a failed run left is removed by the next, and is never taken for a copy.

    python -I -B tests/test_codefloe_releases.py
"""
from pathlib import Path
import os
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts/ci"))
import codefloe_releases as tool  # noqa: E402

there, files, next_id = {}, {}, [1]
fail = {"upload": 0, "create": False}
github = {"tag_name": "xbox-nightly", "name": "Nightly", "prerelease": True, "draft": False, "html_url": "x", "body": "notes",
          "assets": [{"name": n, "digest": "1", "browser_download_url": "x/" + n} for n in ("SHA256SUMS", "SHA256SUMS.sig", "Longshot.msix")]}


def call(url, token=None, method="GET", data=None):
    if url.startswith(tool.GITHUB):
        return [github]
    if method == "GET":
        return [dict(r) for r in there.values()]
    if method == "POST":
        if fail["create"]:
            raise RuntimeError("not created")
        assert all(r["tag_name"] != data["tag_name"] for r in there.values()), "a second release of " + data["tag_name"]
        there[next_id[0]] = {"id": next_id[0], **data}
        next_id[0] += 1
        return dict(there[next_id[0] - 1])
    of = int(url.rsplit("/", 1)[1])
    if method == "DELETE":
        del there[of]
        files.pop(of, None)
    else:
        assert all(r["tag_name"] != data["tag_name"] for i, r in there.items() if i != of), "a second release of " + data["tag_name"]
        there[of].update(data)


def upload(url, path, token):
    of = int(url.split("/releases/")[1].split("/")[0])
    if fail["upload"] and len(files.get(of, [])) + 1 == fail["upload"]:
        raise RuntimeError("not uploaded")
    files.setdefault(of, []).append(path.name)


class Curl:
    @staticmethod
    def run(argv, check):
        Path(argv[argv.index("-o") + 1]).write_bytes(b"x")


def seen():
    """The releases a visitor sees: (tag, how many files, which copy)"""
    return [(r["tag_name"], len(files.get(i, [])), r["body"][-20:]) for i, r in there.items() if not r["draft"]]


tool.call, tool.upload, tool.check, tool.subprocess = call, upload, lambda folder: None, Curl
os.environ["CODEFLOE_TOKEN"] = "t"
tool.main()
first = seen()
assert len(first) == 1 and first[0][:2] == ("xbox-nightly", 3), first
tool.main()
assert seen() == first and next_id[0] == 2, "an unchanged release is not copied again"
for how in ({"create": True}, {"upload": 1}, {"upload": 3}):
    github["assets"][2]["digest"] = str(how)   # (a new nightly)
    fail.update({"upload": 0, "create": False}, **how)
    try:
        tool.main()
        raise SystemExit("FAIL: the failure was not said")
    except RuntimeError:
        pass
    assert seen() == first, "FAIL: with %s the copy that was there is gone: %s" % (how, seen())
fail.update(upload=0, create=False)
tool.main()
now = seen()
assert len(there) == 1 and len(now) == 1 and now[0][:2] == ("xbox-nightly", 3) and now != first, there
print("PASS: CodeFloe keeps the copy it has until the new one is whole")

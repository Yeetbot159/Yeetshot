#!/usr/bin/env python3
"""Copies the newest Xbox releases from GitHub to CodeFloe: the last 3 stable ones and the nightly.

A file is uploaded only after the release's SHA256SUMS has YeetShot's signature and the file has the sum named there.
GitHub is the one that counts. On CodeFloe only releases this script made are changed or removed.
Needs CODEFLOE_TOKEN, and curl and openssl."""
import base64, hashlib, json, os, pathlib, re, subprocess, sys, tempfile, urllib.error, urllib.request

REPO = "Yeetbot159/Yeetshot"
GITHUB = f"https://api.github.com/repos/{REPO}"
CODEFLOE = f"https://codefloe.com/api/v1/repos/{REPO}"
MARK = "<!-- copied-from-github "
STABLE = 3   # (stable releases kept on CodeFloe, about 250 MB each)
NEW = "new-"   # (before the name of a file whose release still has the old ones)
LEFT = "-being-copied"   # (behind the tag of the drafts one version of this script left)
KEYS = pathlib.Path(__file__).resolve().parents[1] / "release_keys.json"


def call(url, token=None, method="GET", data=None):
    head = {"User-Agent": "yeetshot-mirror", "Accept": "application/json"}
    if token:
        head["Authorization"] = f"token {token}"
    if data is not None:
        head["Content-Type"] = "application/json"
        data = json.dumps(data).encode()
    with urllib.request.urlopen(urllib.request.Request(url, data, head, method=method), timeout=60) as r:
        body = r.read()
    return json.loads(body) if body else None


def wanted(releases):
    """Of GitHub's releases, newest first: the ones to have on CodeFloe."""
    live = [r for r in releases if not r["draft"] and any(a["name"] == "SHA256SUMS.sig" for a in r["assets"])]
    stable = [r for r in live if r["tag_name"].startswith("xbox-v") and not r["prerelease"]]
    stable.sort(key=lambda r: [int(n) for n in re.findall(r"\d+", r["tag_name"])], reverse=True)
    return stable[:STABLE] + [r for r in live if r["tag_name"] == "xbox-nightly"]


def mark(release):
    """What the copy holds: a new mark whenever a file of the release changed."""
    files = sorted(f"{a['name']} {a.get('digest') or a['updated_at']}" for a in release["assets"])
    return MARK + hashlib.sha256("\n".join(files).encode()).hexdigest() + " -->"


def check(folder):
    """SHA256SUMS is signed by one of YeetShot's keys, and every other file is named there with its sum."""
    sums = folder / "SHA256SUMS"
    with tempfile.TemporaryDirectory() as tmp:
        sig, key = pathlib.Path(tmp, "sig"), pathlib.Path(tmp, "key")
        sig.write_bytes(base64.b64decode((folder / "SHA256SUMS.sig").read_bytes()))
        signed = False
        for text in json.loads(KEYS.read_text())["keys"]:
            key.write_bytes(base64.b64decode(text))
            signed = signed or subprocess.run(["openssl", "dgst", "-sha256", "-verify", key, "-keyform", "DER", "-signature", sig, sums],
                                              capture_output=True).returncode == 0
    if not signed:
        raise SystemExit("SHA256SUMS has no signature of YeetShot's: nothing was copied")
    named = dict(line.split()[::-1] for line in sums.read_text().splitlines() if line.strip())
    for f in folder.iterdir():
        if f.name.startswith("SHA256SUMS"):
            continue
        with f.open("rb") as stream:
            got = hashlib.file_digest(stream, "sha256").hexdigest()
        if named.get(f.name) != got:
            raise SystemExit(f"{f.name} is not the file SHA256SUMS names: nothing was copied")


def upload(url, path, token):
    # (the token reaches curl on stdin, so that it is in no list of processes)
    subprocess.run(["curl", "-sS", "--fail-with-body", "--retry", "3", "-o", os.devnull, "-K", "-", "-F", f"attachment=@{path}", url],
                   input=f'header = "Authorization: token {token}"\n', text=True, check=True)


def copy(release, old, token):
    with tempfile.TemporaryDirectory() as tmp:
        folder = pathlib.Path(tmp)
        for a in release["assets"]:
            name = pathlib.Path(a["name"]).name
            subprocess.run(["curl", "-sSfL", "--retry", "3", "-o", folder / name, a["browser_download_url"]], check=True)
        check(folder)
        note = (f"A copy of [this release on GitHub]({release['html_url']}), made by itself. GitHub is where YeetShot's downloads "
                "come from: if the two differ, take GitHub's.\n\n")
        fields = {"name": release["name"] or release["tag_name"], "prerelease": release["prerelease"],
                  "body": note + (release["body"] or "") + "\n\n" + mark(release)}
        files = sorted(folder.iterdir())
        if old and old["draft"]:   # (left by a run that failed: nobody has seen it)
            call(f"{CODEFLOE}/releases/{old['id']}", token, "DELETE")
            old = None
        if not old:
            # (a draft until every file is there, so that nobody sees half a release)
            new = call(f"{CODEFLOE}/releases", token, "POST", {"tag_name": release["tag_name"], "draft": True, **fields})
            for f in files:
                upload(f"{CODEFLOE}/releases/{new['id']}/assets?name={f.name}", f, token)
            call(f"{CODEFLOE}/releases/{new['id']}", token, "PATCH", {"draft": False})
            return
        # The release that is there stays, and its files are changed once the new ones are all there. It is never deleted for a new
        # one: that would have to take its tag, which CodeFloe refuses (500: a deleted release's tag keeps its entry)
        at = f"{CODEFLOE}/releases/{old['id']}"
        had = []
        for a in old["assets"]:
            if a["name"].startswith(NEW):   # (left by a run that failed)
                call(f"{at}/assets/{a['id']}", token, "DELETE")
            else:
                had.append(a)
        for f in files:
            upload(f"{at}/assets?name={NEW}{f.name}", f, token)
        came = next(r for r in call(f"{CODEFLOE}/releases?limit=50", token) if r["id"] == old["id"])["assets"]
        for a in had:
            call(f"{at}/assets/{a['id']}", token, "DELETE")
        for a in came:
            if a["name"].startswith(NEW):
                call(f"{at}/assets/{a['id']}", token, "PATCH", {"name": a["name"].removeprefix(NEW)})
        call(at, token, "PATCH", fields)   # (its mark last: until then the next run does all this again)


def main():
    token = os.environ.get("CODEFLOE_TOKEN")
    if not token:
        print("::warning::The secret CODEFLOE_TOKEN is not set, so no release was copied to CodeFloe.")
        return
    want = wanted(call(f"{GITHUB}/releases?per_page=100", os.environ.get("GITHUB_TOKEN")))
    if not want:
        raise SystemExit("GitHub named no release to copy: CodeFloe is left as it is")
    # (no "draft" in the address: with it CodeFloe lists the drafts alone. A token that may write is shown them without)
    there = call(f"{CODEFLOE}/releases?limit=50", token)
    ours = {}
    for r in there:
        if MARK not in (r.get("body") or ""):
            continue
        if r["draft"] and r["tag_name"].endswith(LEFT):
            call(f"{CODEFLOE}/releases/{r['id']}", token, "DELETE")
            print(r["tag_name"], "removed: that copy was not whole")
        else:
            ours[r["tag_name"]] = r
    for release in want:
        old = ours.get(release["tag_name"])
        if old and not old["draft"] and mark(release) in old["body"]:
            print(release["tag_name"], "is there already")
            continue
        copy(release, old, token)
        print(release["tag_name"], "copied")
    for tag in set(ours) - {r["tag_name"] for r in want}:
        call(f"{CODEFLOE}/releases/{ours[tag]['id']}", token, "DELETE")
        print(tag, "removed: newer ones are there, and it stays on GitHub")


if __name__ == "__main__":
    try:
        main()
    except urllib.error.HTTPError as e:
        print(f"::error::{e.url.split('?')[0]} answered {e.code}: {e.read()[:300]!r}")
        sys.exit(1)

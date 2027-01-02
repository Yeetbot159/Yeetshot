"""The pipelines players of the Xbox version share (docs/d3d12.md section 3.9): read, checked, kept and merged for Precompile.

A console notes what its draws asked for (gpu/d3d12/d3d_drawstates.h). The launcher's Share pipelines row makes a file of it,
pipelines_to_share.txt (gpu/d3d12/d3d_drawshare.h says how it is written), and players attach that to a comment of a GitHub issue. Kept here:

    assets/pipeline_states/d3d12/<name>.txt      one a player, their GitHub name: all they sent, each pipeline once

    python -I scripts/d3d12_pipelines.py read <file>...        what each holds, and what is wrong with it
    python -I scripts/d3d12_pipelines.py add <name> <file>...  the files' pipelines put with <name>'s
    python -I scripts/d3d12_pipelines.py gather                the .txt files attached to the issue and its comments put with their
                                                               writers' (each package is built after it; text in the comment itself
                                                               is taken too; GITHUB_TOKEN is used where it is set; reading needs none)
    python -I scripts/d3d12_pipelines.py merge --out <file>    every source as one text, what most players sent first: xbox/app/build.ps1
                                                               puts it beside the renderer (longshot_d3d12_pipelines.txt)
    python -I scripts/d3d12_pipelines.py check                 the sources are whole

What is sent is someone else's text. Each pipeline is hashes of the game's shaders and Direct3D's numbers for the state around them: no
code and no game data. Every number has to be one Direct3D knows, or the part it is in is left out; a program this console's game has not
is passed over there. What is kept is written anew from what was read, so that nothing else of a comment gets in.
"""
import argparse
import base64
import json
import math
import os
from pathlib import Path
import re
import struct
import sys
import urllib.request
import zlib

ROOT = Path(__file__).resolve().parents[1]
SOURCES = ROOT / "assets" / "pipeline_states" / "d3d12"
REPO, ISSUE = "Yeetbot159/Yeetshot", 60
ISSUES = (ISSUE, 83)   # (and the reports players put their file in instead)
SEEN, HIDDEN, ELEMENTS = 98, 20, 97   # (words of a table's row: d3d_drawshare.h)
EACH_MOST, MOST, PART = 16384, 16384, 2048   # (a player's, the package's: what the renderer reads, DrawStates::kMost; one part's)
TEXT_MOST = 2 << 20
NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9-]{0,38}")


class Bad(Exception):
    pass


# ---- the numbers a pipeline may have

BOOL, ANY = range(2), range(1 << 32)
BLEND, OP, COMPARE = range(1, 20), range(1, 6), range(1, 9)
TARGET = [BOOL, BOOL, BLEND, BLEND, OP, BLEND, BLEND, OP, range(16), range(16)]
FORMAT = range(116)
SEEN_IS = [BOOL, BOOL] + TARGET * 8 + [range(2, 4), BOOL, BOOL, range(1, 4), ANY] + [FORMAT] * 8 + [range(9), (0, 20, 40, 45, 55), (1, 2, 4, 8)]
FACE = [COMPARE] * 4   # (three operations and a comparison: 1 to 8 as well)
HIDDEN_IS = [range(1, 4), BOOL, ANY, float, float, BOOL, BOOL, COMPARE, BOOL, range(256), range(256)] + FACE * 2 + [range(3)]
assert len(SEEN_IS) == SEEN and len(HIDDEN_IS) == HIDDEN


def fits(row, rules, what):
    for i, (v, rule) in enumerate(zip(row, rules)):
        if not (math.isfinite(struct.unpack("<f", struct.pack("<I", v))[0]) if rule is float else v in rule):
            raise Bad(f"{what} {i} is {v}")


def elements_fit(row):
    n = row[0]
    if n > 16 or any(row[1 + 6 * n:]):
        raise Bad("vertex elements past their number")
    last = -1
    for i in range(n):
        semantic, form, slot, offset, kind, step = row[1 + 6 * i:7 + 6 * i]
        if not (last < semantic < 16 and 0 < form < 116 and slot <= 16 and offset < 2048 and kind <= 1 and (kind or not step)):
            raise Bad(f"vertex element {i}")
        last = semantic


# ---- the text (d3d_drawshare.h)

class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0

    def bytes(self, n):
        self.at += n
        if self.at > len(self.data):
            raise Bad("it ends early")
        return self.data[self.at - n:self.at]

    def number(self):
        v = 0
        for shift in range(0, 35, 7):
            b = self.bytes(1)[0]
            v |= (b & 0x7F) << shift
            if not b & 0x80:
                if v >> 32:
                    break
                return v
        raise Bad("a number too large")

    def table(self, words, most):
        rows, row = [], [0] * words
        n = self.number()
        if n > most:
            raise Bad("too many rows")
        for _ in range(n):
            i, changed = 0, self.number()
            if changed > words:
                raise Bad("a row too long")
            for _ in range(changed):
                i += self.number()
                if i >= words:
                    raise Bad("a row too long")
                row[i] = self.number()
                i += 1
            rows.append(tuple(row))
        return rows


def part_read(data, most=EACH_MOST):
    """[(program, seen, hidden, elements, tag)] of a part's bytes"""
    r = Reader(data)
    if r.bytes(1) != b"\1":
        raise Bad("another version's")
    seen, hidden, elements = (r.table(n, most) for n in (SEEN, HIDDEN, ELEMENTS))
    for row in seen:
        fits(row, SEEN_IS, "state")
        if any(row[87 + row[95]:95]):
            raise Bad("targets past their number")
    for row in hidden:
        fits(row, HIDDEN_IS, "depth or stencil state")
    for row in elements:
        elements_fit(row)
    n = r.number()
    if n > most:
        raise Bad("too many pipelines")
    out = []
    for _ in range(n):
        program = struct.unpack("<Q", r.bytes(8))[0]
        at = r.number(), r.number(), r.number()
        if at[0] >= len(seen) or at[1] >= len(hidden) or at[2] >= len(elements):
            raise Bad("a row that is not there")
        out.append((program, seen[at[0]], hidden[at[1]], elements[at[2]], struct.unpack("<H", r.bytes(2))[0]))
    if r.at != len(data):
        raise Bad("something follows it")
    return out


def read(text):
    """The pipelines of every part in text, and what is wrong with the others"""
    out, wrong = [], []
    for m in re.finditer(r"YSP1 (\d{1,6}) ([0-9a-f]{8})[ \t\r]*\n(.*?)(?=YSP1 |\Z)(YSP1 end)?", text[:TEXT_MOST], re.S):
        try:
            if not m[4]:
                raise Bad("its end is missing")
            digits = re.sub(r"\s+", "", m[3])
            try:
                data = base64.b64decode(digits, validate=True)
            except ValueError as e:
                raise Bad("not all of it is base64") from e
            if zlib.crc32(data) != int(m[2], 16):
                raise Bad("not as it was written: a piece is missing or changed")
            part = part_read(data)
            if len(part) != int(m[1]):
                raise Bad("another number of pipelines than it says")
            out += part
        except Bad as e:
            wrong.append(f"the part of {m[1]}: {e}")
    if not out and not wrong:
        wrong.append("no whole part in it" if "YSP1" in text else "no pipelines in it")
    return out, wrong


def number(v):
    out = bytearray()
    while v >= 0x80:
        out.append(v & 0x7F | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def part_write(states):
    tables, listed = ({}, {}, {}), bytearray()
    for program, *rows, tag in states:
        listed += struct.pack("<Q", program)
        for table, row in zip(tables, rows):
            listed += number(table.setdefault(row, len(table)))
        listed += struct.pack("<H", tag)
    out = bytearray(b"\1")
    for table, words in zip(tables, (SEEN, HIDDEN, ELEMENTS)):
        out += number(len(table))
        last = (0,) * words
        for row in table:
            changed = [i for i in range(words) if row[i] != last[i]]
            out += number(len(changed))
            after = 0
            for i in changed:
                out += number(i - after) + number(row[i])
                after = i + 1
            last = row
    out += number(len(states)) + listed
    digits = base64.b64encode(bytes(out)).decode()
    lines = [digits[i:i + 100] for i in range(0, len(digits), 100)]
    return "\n".join([f"YSP1 {len(states)} {zlib.crc32(bytes(out)):08x}", *lines, "YSP1 end", ""])


def write(states):
    return "".join(part_write(states[i:i + PART]) for i in range(0, len(states), PART))


# ---- the sources

def source_add(folder, name, states):
    """Those of states the source of name has not, put after its own; how many"""
    if not NAME.fullmatch(name):
        raise SystemExit(f"{name!r} is no name for a list")
    at = folder / f"{name}.txt"
    had = source_read(at) if at.exists() else []
    met = list(dict.fromkeys(had + states))
    all_of = met[:EACH_MOST]
    if len(met) > EACH_MOST:
        print(f"{name}: {len(met) - EACH_MOST} left out, more than {EACH_MOST} are not kept")
    if len(all_of) > len(had):
        folder.mkdir(parents=True, exist_ok=True)
        at.write_text(write(all_of), encoding="ascii", newline="\n")
    return len(all_of) - len(had)


def source_read(at):
    states, wrong = read(at.read_text(encoding="ascii"))
    if wrong:
        raise SystemExit(f"{at.name}: {'; '.join(wrong)}")
    return states


def merged(folder):
    """What most players sent first, then in the order they met it; each pipeline once, with four variants of its shaders at most"""
    met = {}
    for at in sorted(folder.glob("*.txt")):
        for i, (*draw, tag) in enumerate(source_read(at)):
            who, places, tags = met.setdefault(tuple(draw), (set(), [], {}))
            who.add(at.name)
            places.append(i)
            tags[tag] = tags.get(tag, 0) + 1
    order = sorted(met.items(), key=lambda m: (-len(m[1][0]), sum(m[1][1]) / len(m[1][1]), m[0]))
    out = [(*draw, tag) for draw, (_, _, tags) in order for tag in sorted(tags, key=lambda t: (-tags[t], t))[:4]]
    return out[:MOST]


# ---- the issue

def fetch(url, most, token=None):
    ask = urllib.request.Request(url, headers={"User-Agent": "yeetshot-pipelines", **({"Authorization": f"Bearer {token}"} if token else {})})
    with urllib.request.urlopen(ask, timeout=30) as got:
        data = got.read(most + 1)
    if len(data) > most:
        raise Bad("too large")
    return data


def comments_of(issue, fetch=fetch):
    """The issue's own text, as its first comment, then its comments"""
    token = os.environ.get("GITHUB_TOKEN")
    try:
        yield json.loads(fetch(f"https://api.github.com/repos/{REPO}/issues/{issue}", 32 << 20, token))
    except (OSError, Bad) as e:
        print(f"issue {issue}: its text was not read: {e}")
    for page in range(1, 51):
        some = json.loads(fetch(f"https://api.github.com/repos/{REPO}/issues/{issue}/comments?per_page=100&page={page}", 32 << 20, token))
        yield from some
        if len(some) < 100:
            return


def gather(folder, issue, fetch=fetch):
    """How many pipelines are new"""
    new = 0
    for c in comments_of(issue, fetch):
        user, body = c.get("user") or {}, c.get("body") or ""
        name = user.get("login") or ""
        if user.get("type") != "User" or not NAME.fullmatch(name):
            continue
        texts = [body]
        urls = dict.fromkeys(re.findall(r"https://github\.com/user-attachments/files/\d+/[\w.-]+\.txt", body))
        for url in sorted(urls, key=lambda u: "pipelines" not in u)[:8]:   # (a report has its logs there too)
            try:
                texts.append(fetch(url, TEXT_MOST).decode("utf-8", "replace"))
            except (OSError, Bad) as e:
                print(f"comment {c['id']} of {name}: {url} was not read: {e}")
        for text in texts:
            if "YSP1" not in text:
                continue
            states, wrong = read(text)
            for w in wrong:
                print(f"comment {c['id']} of {name}: {w}")
            added = source_add(folder, name, states) if states else 0
            print(f"comment {c['id']} of {name}: {len(states)} pipelines, {added} of them new")
            new += added
    return new


def gather_all(folder, issues, fetch=fetch):
    new = 0
    for issue in issues:
        try:
            new += gather(folder, issue, fetch)
        except (OSError, Bad) as e:
            print(f"issue {issue} was not read: {e}")
    return new


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--dir", type=Path, default=SOURCES)
    does = p.add_subparsers(dest="does", required=True)
    does.add_parser("read").add_argument("files", nargs="+", type=Path)
    add = does.add_parser("add")
    add.add_argument("name")
    add.add_argument("files", nargs="+", type=Path)
    does.add_parser("gather").add_argument("--issue", type=int, nargs="+", default=ISSUES)
    does.add_parser("merge").add_argument("--out", type=Path, required=True)
    does.add_parser("check")
    a = p.parse_args()
    if a.does in ("read", "add"):
        states, bad = [], 0
        for f in a.files:
            got, wrong = read(f.read_text(encoding="utf-8", errors="replace"))
            print(f"{f.name}: {len(got)} pipelines of {len({s[0] for s in got})} programs" + "".join(f"\n  {w}" for w in wrong))
            states += got
            bad += len(wrong)
        if a.does == "add":
            print(f"{a.name}: {source_add(a.dir, a.name, states)} new")
        return 1 if bad else 0
    if a.does == "gather":
        print(f"{gather_all(a.dir, a.issue)} new pipelines")
    if a.does == "merge":
        states = merged(a.dir)
        said = f"{len(states)} pipelines of {len(list(a.dir.glob('*.txt')))} players"
        a.out.write_text(said + "\n" + write(states), encoding="ascii", newline="\n")   # (never empty: the package's check looks for it)
        print(f"{said} in {a.out.name}")
    if a.does == "check":
        for at in sorted(a.dir.glob("*.txt")):
            if not NAME.fullmatch(at.stem):
                raise SystemExit(f"{at.name}: no player's name")
            print(f"{at.name}: {len(source_read(at))} pipelines")
        print(f"{len(merged(a.dir))} in the package")
    return 0


if __name__ == "__main__":
    sys.exit(main())

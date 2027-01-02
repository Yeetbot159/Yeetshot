"""Direct3D 12: the pipelines players of the Xbox version share, from one console's file to every console's Precompile.

gpu/d3d12/d3d_drawshare.h, run here, and scripts/d3d12_pipelines.py:
- the script reads what the console wrote, and the console what the script wrote, each pipeline as it was and in its order;
- a file cut short, changed at any place or made up is left out whole, by both, and neither reads past its end;
- a number Direct3D does not know is refused, so that nothing of a stranger's file reaches a console's driver but states the game could have;
- the files attached to an issue's comments are taken in by their writers' names, each pipeline once; one that can't be fetched, a bot's
  and an odd name cost nothing else; what most players sent comes first;
- the package has the merged list where the renderer looks for it, and a build does not fail for a bad file.
No GPU, network or game file:

python -I -B tests/test_d3d12_shared_pipelines.py [--cxx g++]
"""
import contextlib
import io
import argparse
import importlib.util
import json
from pathlib import Path
import random
import re
import struct
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
spec = importlib.util.spec_from_file_location("d3d12_pipelines", ROOT / "scripts" / "d3d12_pipelines.py")
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


TEST = r'''
#include <cstdlib>
#include "d3d_drawshare.h"
using namespace d3d;
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
std::string file(const char* at) {
    std::string s;
    FILE* f = fopen(at, "rb");
    NEED(f);
    for (int c; (c = fgetc(f)) != EOF;) s += (char)c;
    fclose(f);
    return s;
}
int main(int, char** argv) {
    // (each pipeline as its words: what the script reads and writes in the test)
    const std::string raw = file(argv[1]);
    NEED(raw.size() % sizeof(DrawState) == 0);
    std::vector<DrawState> all(raw.size() / sizeof(DrawState));
    memcpy((void*)all.data(), raw.data(), raw.size());
    const std::string text = "a word before\r\n" + drawshare::part(all.data(), all.size());
    FILE* f = fopen(argv[2], "wb");
    fwrite(text.data(), 1, text.size(), f), fclose(f);
    size_t bad = 9;
    const auto same = [&](const std::vector<DrawState>& got) {
        if (got.size() != all.size()) return false;
        for (size_t i = 0; i < all.size(); i++) {
            DrawState want = all[i];
            want.code &= 0xFFFF;
            if (memcmp(&want, &got[i], sizeof want)) return false;
        }
        return true;
    };
    NEED(same(drawshare::read_parts(text, 100000, &bad)) && !bad);
    if (argv[3]) {
        NEED(same(drawshare::read_parts(file(argv[3]), 100000, &bad)) && !bad);
        puts("ok");
        return 0;
    }
    NEED(drawshare::read_parts(text, all.size() - 1, &bad).empty() && bad == 1);
    // a second part after a damaged one is read
    std::string two = text + text;
    two[60] = two[60] == 'A' ? 'B' : 'A';
    NEED(same(drawshare::read_parts(two, 100000, &bad)) && bad == 1);
    // the bytes damaged behind the check's back: refused, or states all the same, and never read past their end
    const std::string bytes = drawshare::bytes_of(all.data(), 40);
    for (size_t i = 0; i < bytes.size(); i++) {
        std::vector<DrawState> got;
        NEED(!drawshare::bytes_read(bytes.substr(0, i), 1000, got) && got.empty());
        for (const int with : {0, 1, 0x7F, 0x80, 0xFF}) {
            std::string b = bytes;
            b[i] = (char)with;
            if (drawshare::bytes_read(b, 1000, got)) for (const DrawState& s : got) NEED(s.elements <= kDrawElements);
            got.clear();
        }
    }
    for (const char* s : {"", "YSP1 ", "YSP1 end", "YSP1 1 0\nYSP1 end", "YSP1 1 0", "YSP1 4294967295 0\n\nYSP1 end", "YSP1 0 00000000\nYSP1 end"}) NEED(drawshare::read_parts(s, 9).empty());
    puts("ok");
}
'''


def state(r, program):
    """One the game could have, as the console's words (DrawState)"""
    nrt = r.randrange(9)
    seen = [r.randrange(2), 1]
    for _ in range(8):
        seen += [r.randrange(2), 0, r.randrange(1, 20), r.randrange(1, 20), r.randrange(1, 6), r.randrange(1, 20), r.randrange(1, 20), r.randrange(1, 6), 4, r.randrange(16)]
    seen += [3, 1, 0, 3, 0xFFFFFFFF] + [28] * nrt + [0] * (8 - nrt) + [nrt, 40, 1]
    f = struct.unpack("<I", struct.pack("<f", r.uniform(-9, 9)))[0]
    hidden = [r.randrange(1, 4), 1, r.randrange(1 << 32), 0, f, 1, 1, r.randrange(1, 9), 0, 255, 255] + [1, 1, 1, 8] * 2 + [0]
    n = r.randrange(4)
    elements = [n] + sum(([i * 2, 6, i, r.randrange(2048), 1, 1] for i in range(n)), []) + [0] * (96 - 6 * n)
    return program, tuple(seen), tuple(hidden), tuple(elements), r.randrange(1 << 16)


def words(s):
    return struct.pack("<QQ", s[0], s[4] | 0xABCD0000) + struct.pack("<98I20I2I96I", *s[1], *s[2], s[3][0], 0, *s[3][1:])


r = random.Random(5)
shapes = [state(r, 0) for _ in range(60)]
states = [(r.getrandbits(64), *shapes[r.randrange(60)][1:4], r.randrange(1 << 16)) for _ in range(1500)]
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / "t.cpp").write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'gpu' / 'd3d12'}", str(d / "t.cpp"), "-o", str(d / "t.exe")], check=True)

    def run(*args):
        got = subprocess.run([str(d / "t.exe"), *map(str, args)], capture_output=True, text=True, timeout=60)
        need(got.returncode == 0 and "ok" in got.stdout, got.stdout + got.stderr)

    (d / "states").write_bytes(b"".join(map(words, states)))
    run(d / "states", d / "sent.txt")
    text = (d / "sent.txt").read_text(encoding="ascii")
    got, wrong = tool.read(text)
    need(got == states and not wrong, f"the script reads {len(got)} of {len(states)}: {wrong}")
    need(len(text) < 40 * len(states), f"{len(text)} characters for {len(states)} pipelines")
    (d / "kept.txt").write_text(tool.write(states), encoding="ascii")
    run(d / "states", d / "sent.txt", d / "kept.txt")

    # damaged
    for i in range(20, len(text) - 1, 997):
        for bad in (text[:i], text[:i] + ("A" if text[i] != "A" else "B") + text[i + 1:]):
            got, wrong = tool.read(bad)
            need(not got and wrong, f"a file damaged at {i} is taken")
    need(tool.read(text.replace("\n", "\r\n"))[0] == states, "a file with Windows' line ends is refused")
    need(tool.read("hello")[1] and tool.read("YSP1 is what I sent")[1], "nothing is said of a file that is none")
    good = states[0]

    def refused(place, at, value, why):
        s = [list(x) if isinstance(x, tuple) else x for x in good]
        s[place][at] = value
        got, wrong = tool.read(tool.part_write([tuple(tuple(x) if isinstance(x, list) else x for x in s)]))
        need(not got and wrong, why)

    for at, value in ((0, 2), (4, 0), (4, 20), (6, 6), (11, 16), (82, 1), (85, 4), (87, 999), (95, 9), (96, 28), (97, 3)):
        refused(1, at, value, f"state {at} may be {value}")
    for at, value in ((0, 0), (3, 0x7F800000), (4, 0x7FC00000), (7, 0), (7, 9), (9, 256), (11, 9), (19, 3)):
        refused(2, at, value, f"depth or stencil state {at} may be {value}")
    refused(3, 0, 17, "17 vertex elements")
    refused(3, 96, 1, "an element past their number")

    # the issue: two players' files, one of them sent twice, a bot's, an odd name's, one that is not there, one of nonsense
    link = "https://github.com/user-attachments/files/{}/pipelines_to_share.txt"
    files = {link.format(1): tool.write(states[:900]), link.format(2): tool.write(states[600:1000]), link.format(3): "no pipelines", link.format(4): text}

    def comment(i, who, body, kind="User"):
        return {"id": i, "user": {"login": who, "type": kind}, "body": body}

    comments = [comment(1, "ann", f"here: [pipelines_to_share.txt]({link.format(1)})"), comment(2, "Bob-2", link.format(2) + " " + link.format(9)),
                comment(3, "ann", link.format(1)), comment(4, "a[bot]", link.format(4), "Bot"), comment(5, "../x", link.format(4)),
                comment(6, "cy", link.format(3) + " https://example.org/files/1/a.txt"), {"id": 7, "user": None, "body": None}] + [comment(9, "dee", "hi")] * 100
    asked = []

    def fetch(url, most, token=None):
        asked.append(url)
        if "/issues/404" in url:
            raise OSError("404")
        if "/comments?" in url:
            page = int(url.rsplit("=", 1)[1])
            return json.dumps(comments[(page - 1) * 100:page * 100]).encode()
        if url.endswith("/issues/83"):   # (a report with its file in its own text, after more others than are read)
            others = " ".join(f"https://github.com/user-attachments/files/{n}/crash_{n}.txt" for n in range(100, 120))
            return json.dumps(comment(83, "eve", others + " " + link.format(1))).encode()
        if url not in files:
            raise OSError("404")
        return files[url].encode()

    kept = d / "kept"
    need(tool.gather(kept, 60, fetch) == 1300 and sorted(f.name for f in kept.iterdir()) == ["Bob-2.txt", "ann.txt"], "the issue's files are taken in wrongly")
    need(not any("example.org" in u for u in asked) and sum("/comments?" in u for u in asked) == 2, "another address was asked, or not every comment was read")
    need(tool.gather(kept, 60, fetch) == 0, "taken in again, they are new again")
    need(tool.gather(d / "report", 83, fetch) == 2200 and (d / "report" / "eve.txt").exists(), "a file in an issue's own text is not taken in")
    need(tool.ISSUES[0] == tool.ISSUE and 83 in tool.ISSUES, "a report players put their file in is not read")
    need(tool.gather_all(d / "all", (404, 60), fetch) == 1300, "an issue that can't be read keeps the others out")
    all_of = tool.merged(kept)
    need(len(all_of) == 1000 and set(all_of) == set(states[:1000]) and set(all_of[:300]) == set(states[600:900]), "what both players sent does not come first")
    need(tool.read(tool.write(all_of))[0] == all_of, "the merged list does not read")
    # (two players sent 13,000 and more: at 8,000 a player and 12,000 in the package, what came last was dropped and nothing said so)
    takes = int(re.search(r"kMost = (\d+);", (ROOT / "gpu/d3d12/d3d_drawstates.h").read_text(encoding="utf-8"))[1])
    many = [(i + 1, *states[0][1:]) for i in range(takes + 100)]
    need(tool.source_add(d / "many", "ann", many[:13000]) == 13000 and len(tool.merged(d / "many")) == 13000, "a player's pipelines are dropped")
    said = io.StringIO()
    with contextlib.redirect_stdout(said):
        tool.source_add(d / "many", "ann", many)
    need(len(tool.merged(d / "many")) == takes and "100 left out" in said.getvalue(), "more than the renderer reads is packed, or nothing is said of the rest")

build = (ROOT / "xbox/app/build.ps1").read_text(encoding="utf-8")
flow = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
NAME = "longshot_d3d12_pipelines.txt"
for name, text in (("build.ps1", build), ("package.ps1", (ROOT / "xbox/app/test/package.ps1").read_text(encoding="utf-8")),
                   ("d3d_drawlist.cpp", (ROOT / "gpu/d3d12/d3d_drawlist.cpp").read_text(encoding="utf-8")), ("share_pipelines.h", (ROOT / "xbox/app/share_pipelines.h").read_text(encoding="utf-8"))):
    need(NAME in text, f"{name} does not know {NAME}")
step = flow[flow.index("Take in the pipelines players shared"):flow.index("Build the launcher + pack + sign")]
need("continue-on-error: true" in step and "d3d12_pipelines.py gather" in step, "a bad file ends the build, or none is taken in")
need(f"issues/{tool.ISSUE}\"" in (ROOT / "xbox/app/share_pipelines.h").read_text(encoding="utf-8"), "the app and the script name different issues")
need("draw_share_export" in (ROOT / "gpu/d3d12/d3d_drawlist.cpp").read_text(encoding="utf-8"), "d3d_drawlist.cpp missing draw_share_export")
need("api_pipeline_list" in (ROOT / "gpu/d3d12/d3d_api.cpp").read_text(encoding="utf-8"), "d3d_api.cpp missing api_pipeline_list")
need("RX_D3D12_SHARE_DIR" in (ROOT / "xbox/app/launcher.cpp").read_text(encoding="utf-8"), "launcher.cpp missing RX_D3D12_SHARE_DIR")
need("ysp1_count" in (ROOT / "game/crates/longshot-game/src/pipeline_share.rs").read_text(encoding="utf-8"), "pipeline_share.rs missing ysp1_count")
for at in sorted(tool.SOURCES.glob("*.txt")):
    tool.source_read(at)
print("PASS: pipelines go from a console's file through the issue into the package, and nothing else does")

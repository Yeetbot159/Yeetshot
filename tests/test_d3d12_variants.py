"""Direct3D 12: Precompile translates the programs the game draws with, and not the variants it never does.

A program's key has its draw's vertex formats, which the shader list does not say, so Precompile chooses them by what the vertex stage
reads (gpu/d3d12/d3d_prepare_variants.h). Of 12,623 draws players noted, 1,353 were of a variant it never made (attribute 1 packed in a
model that does not read 2), and it made four to six of each model with bones, where play takes one. Checked here:
- what is made for each set of attributes read, run from the source, with prepare_attributes' formats;
- the lists players sent: each noted program's key undone (graphics_key) into its two shaders, which the lists of the Vulkan back end
  name, and its formats; of those draws 99 in 100 at the least are of a variant always made, and every one is of one made once noted;
- in d3d_prepare.cpp: what is noted reaches the choice, and a draw's program that is missing has a finished preparation done again.
No GPU, driver or game file:

python -I -B tests/test_d3d12_variants.py [--cxx g++]
"""
import argparse
import collections
import itertools
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
sys.path.append(str(ROOT / "scripts"))
from srccut import block  # noqa: E402
import d3d12_pipelines  # noqa: E402
import pipeline_states  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def source(name):
    return re.sub(r"//[^\n]*", "", (D3D / name).read_text(encoding="utf-8"))


TEST = r'''
#include "d3d_prepare_variants.h"
#include <cstdio>
#include <cstring>
struct nvn_va_st { uint32_t fmt : 8, offset : 19, stream : 5; };
enum { NVN_FORMAT_RGBA8UI = 0x27, NVN_FORMAT_RGB10A2SN = 0x69 };
constexpr int kPrepareSnorm = d3d::kVariantSnorm;
@ATTRIBUTES@
int main() {   // (each set of 1, 2, 6 and 7 read, then each variant: whether always, and the formats of those four as a key has them)
    for (uint32_t r = 0; r < 16; r++) {
        const uint32_t reads = (r & 3) << 1 | (r >> 2) << 6 | 1u;
        const d3d::PrepareVariants v = d3d::prepare_variants_of(reads);
        if (!v.n || !v.of[0].always) return 1;
        printf("%u", reads);
        for (size_t i = 0; i < v.n; i++) {
            uint32_t vattr[16];
            if (!prepare_attributes(v.of[i].inputs, reads, vattr)) return 2;
            printf(" %d", v.of[i].always);
            for (const int k : {1, 2, 6, 7}) printf(",%u", (reads >> k & 1) ? vattr[k] & 0xff : 0);
        }
        puts("");
    }
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST.replace("@ATTRIBUTES@", block(source("d3d_shader.cpp"), "bool prepare_attributes(int inputs, uint32_t reads, uint32_t vattr[16])")),
                   encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    need(r.returncode == 0, f"a program with no variant that is always made, or one prepare_attributes refuses ({r.returncode})")

INT, PACKED = 2, 0x100   # (what graphics_key takes of the two formats)
made = {}   # (attributes read of 1, 2, 6, 7: {formats: always})
for line in r.stdout.splitlines():
    reads, *of = line.split()
    reads = int(reads)
    one = {}
    for v in of:
        always, *fmt = map(int, v.split(","))
        key = tuple({0: 0, 0x27: INT, 0x69: PACKED}[f] for f in fmt)
        need(key not in one, f"a variant made twice of a program that reads {reads:#x}")
        one[key] = bool(always)
    made[tuple(k for k in (1, 2, 6, 7) if reads >> k & 1)] = one


def always(*reads):
    return {k for k, v in made[reads].items() if v}


need(always() == {(0, 0, 0, 0)} and len(made[()]) == 1, "a program without those attributes has one variant")
need(always(1, 2) == {(0, 0, 0, 0), (PACKED, PACKED, 0, 0)}, "a model without bones is made with floats and packed")
need(always(1) == {(0, 0, 0, 0)} and (PACKED, 0, 0, 0) in made[(1,)], "a lone attribute is made as floats, and packed where a draw had it")
need(always(1, 6, 7) == {(PACKED, 0, INT, INT)}, "a model with bones that reads attribute 1 and not 2 is made packed")
need(all(len(always(*k)) == 1 for k in made if 6 in k), "a model with bones is made once: play takes one")

# ---- what players drew (graphics_key and hash_bytes undone: both only multiply by an odd number and mix in what is known)
MASK = (1 << 64) - 1
BACK = pow(0x100000001B3, -1, 1 << 64)
# (a DXGI format as the key's types that read it: RGB10A2_UINT is the packed one most often; else integers, or those read as floats)
UINT, SINT = {3, 12, 17, 18, 25, 30, 36, 42, 50, 57, 62}, {4, 14, 21, 32, 38, 43, 52, 59, 64}


def types_of(f):
    return (PACKED, INT, 4, 0) if f == 25 else (INT, 4) if f in UINT else (1, 3) if f in SINT else (0,)


pairs, lists = collections.defaultdict(list), ROOT / "assets" / "pipeline_states"
for rec in pipeline_states.merged(lists):
    vs, fs, _, _, _, mesh = struct.unpack_from("<5QI", rec)
    if not pipeline_states.kind(rec) and not mesh:
        pairs[(vs ^ fs * 31) & MASK].append((vs, fs))
draws = collections.Counter()
elements = {}
for at in sorted((lists / "d3d12").glob("*.txt")):
    for s in d3d12_pipelines.source_read(at):
        draws[s[0]] += 1
        elements[s[0]] = s[3]
of_always, of_made, other = 0, 0, collections.Counter()
for program, n in draws.items():
    row = elements[program]
    read = {row[1 + 6 * i]: types_of(row[2 + 6 * i]) for i in range(row[0])}
    end = program   # (with float targets, as nearly all)
    for _ in range(8):
        end = end * BACK & MASK
    for types in itertools.islice(itertools.product(*read.values()), 256):
        had, key = dict(zip(read, types)), end
        for i in range(15, -1, -1):
            key = (key ^ had.get(i, 0) << i) * BACK & MASK
        if key in pairs:
            break
    else:
        continue   # (a mesh program's, an integer target's, or of shaders no list names)
    form = tuple(had.get(k, 0) for k in (1, 2, 6, 7))
    here = made[tuple(k for k in (1, 2, 6, 7) if k in had)]
    of_made += n
    if here.get(form):
        of_always += n
    elif form not in here or any(t for k, t in had.items() if k not in (1, 2, 6, 7)):
        other[form] += n
need(of_made > 10000, f"only {of_made} of the draws players noted are found again: graphics_key is not what this undoes")
need(not other, f"draws of variants Precompile cannot make: {other}")
need(of_always >= 0.99 * of_made, f"{of_made - of_always} of {of_made} draws players noted are of variants not made ahead")

# ---- the source
prepare = source("d3d_prepare.cpp")
need("draws_wanted()" in block(prepare, "PrepareEnd prepare_list(const std::string& path, PrepareFollow& follow, std::vector<PreparedProgram>& made)"),
     "what was noted does not reach the preparation")
need("lacking_of(wanted)" in block(prepare, "bool whole_read(const Whole& want, const std::unordered_set<uint64_t>& wanted, std::vector<PreparedProgram>& out, size_t* kept)"),
     "a preparation that ended whole is never done again for a draw noted since")
print(f"PASS: {of_always} of {of_made} draws players noted are of programs Precompile always makes, the others of ones it makes once noted")

"""Direct3D 12 below shader model 6.6 (a Series S has 6.4): gpu/d3d12/d3d_pointer_table.h turns a shader's accesses through
guest pointers into accesses to a table of storage buffers. Compiles the header and gives it small SPIR-V modules:
- a load, a vector load, a float store and an atomic through addresses: no physical pointer is left in the function, each access
  goes to the table at the address's high word and the byte in its low one, and is marked non-uniform;
- the guest page table's own address (the push block's word and a 32-bit offset) keeps its slot the same in every lane: that access
  alone is not marked, and what is read there, an address of its own, is;
- a module with no pointer comes back word for word;
- a pointer passed on as a value is refused, and the module left as it was.
With spirv-val on the PATH the rewritten module is validated too. No GPU, driver or game file:

python -I -B tests/test_d3d12_pointer_table.py [--cxx g++]
"""
import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include "d3d_pointer_table.h"
#include <cstdio>
int main(int c, char** v) {
    std::vector<uint32_t> w(1 << 16);
    FILE* f = fopen(v[1], "rb");
    if (c < 3 || !f) return 2;
    w.resize(fread(w.data(), 4, w.size(), f));
    fclose(f);
    std::string why;
    const bool ok = d3d::pointers_to_table(w, why);
    f = fopen(v[2], "wb");
    fwrite(w.data(), 4, w.size(), f);
    fclose(f);
    printf("%s", why.c_str());
    return ok ? 0 : 1;
}
"""

# (opcodes)
CAP, EXT, MEMMODEL, ENTRY, MODE, DECORATE, MEMBERDEC = 17, 10, 14, 15, 16, 71, 72
VOID, INT, FLOAT, VEC, STRUCT, PTR, FNTYPE, CONST = 19, 21, 22, 23, 30, 32, 33, 43
FUNC, FEND, LOAD, STORE, CHAIN, CONVERT, ATOMIC_IADD, SELECT, LABEL, RET, TRUE, BOOL = (
    54, 56, 61, 62, 65, 120, 234, 169, 248, 253, 41, 20)
PHYSICAL, STORAGE = 5349, 12


def inst(op, *words):
    return [(len(words) + 1) << 16 | op, *words]


def text(s):
    b = s.encode() + b"\0"
    return list(struct.unpack("<%dI" % ((len(b) + 3) // 4), b.ljust((len(b) + 3) // 4 * 4, b"\0")))


SLOT, BYTE = 77, 0x120


def module(body, pointers=True):
    """A compute module: ids 1 main, 2 void, 3 its type, 4 uint, 5 ulong, 6 float, 7 uvec4, 8.. the pointer types, 20.. constants"""
    w = [0x07230203, 0x00010300, 0, 100, 0]
    w += inst(CAP, 1) + inst(CAP, 11)
    if pointers:
        w += inst(CAP, 5347) + inst(EXT, *text("SPV_KHR_physical_storage_buffer"))
    w += inst(MEMMODEL, 5348 if pointers else 0, 1) + inst(ENTRY, 5, 1, *text("main")) + inst(MODE, 1, 17, 1, 1, 1)
    blocks = {8: 4, 9: 7, 10: 6} if pointers else {}
    for b in blocks:
        w += inst(DECORATE, b, 2) + inst(MEMBERDEC, b, 0, 35, 0)
    w += (inst(VOID, 2) + inst(FNTYPE, 3, 2) + inst(INT, 4, 32, 0) + inst(INT, 5, 64, 0) + inst(FLOAT, 6, 32)
          + inst(VEC, 7, 4, 4) + inst(BOOL, 26))
    for b, t in blocks.items():
        w += inst(STRUCT, b, t) + inst(PTR, b + 3, PHYSICAL, b) + inst(PTR, b + 6, PHYSICAL, t)
    w += inst(CONST, 4, 20, 0) + inst(CONST, 4, 21, 1) + inst(CONST, 5, 22, BYTE, SLOT) + inst(CONST, 6, 23, 0x3F800000)
    w += inst(TRUE, 26, 27)
    return w + inst(FUNC, 2, 1, 0, 3) + inst(LABEL, 30) + body + inst(RET) + inst(FEND)


def parse(w):
    at, out = 5, []
    while at < len(w):
        n = w[at] >> 16
        out.append((w[at] & 0xFFFF, w[at + 1:at + n]))
        at += n
    return out


def need(ok, what):
    if not ok:
        raise SystemExit("d3d_pointer_table.h: " + what)


def at_address(block, first):
    """first: the block's pointer, first + 1: its member's"""
    return inst(CONVERT, block + 3, first, 22) + inst(CHAIN, block + 6, first + 1, first, 20)


GOOD = module(at_address(8, 40) + inst(LOAD, 4, 42, 41, 2, 4)
              + at_address(9, 43) + inst(LOAD, 7, 45, 44, 2, 4)
              + at_address(10, 46) + inst(STORE, 47, 23, 2, 4)
              + at_address(8, 48) + inst(ATOMIC_IADD, 4, 50, 49, 21, 20, 42))
# (a global load as the translator writes it: slot = table + offset, page = [slot], value = [page + offset])
def through_table(base):
    w = module(inst(CHAIN, 52, 60, 51, 20) + inst(LOAD, 5, 61, 60) + inst(113, 5, 62, 21) + inst(128, 5, 63, *base)
               + inst(CONVERT, 11, 64, 63) + inst(CHAIN, 14, 65, 64, 20) + inst(LOAD, 4, 66, 65, 2, 4)
               + inst(113, 5, 67, 66) + inst(128, 5, 68, 22, 67) + inst(CONVERT, 11, 69, 68) + inst(CHAIN, 14, 70, 69, 20)
               + inst(LOAD, 4, 71, 70, 2, 4))
    at = next(i for i in range(5, len(w)) if w[i:i + 5] == inst(FUNC, 2, 1, 0, 3))
    push = inst(STRUCT, 53, 5) + inst(PTR, 54, 9, 53) + inst(PTR, 52, 9, 5) + inst(59, 54, 51, 9)
    first = next(i for i in range(5, len(w)) if w[i:i + 3] == inst(VOID, 2) + inst(FNTYPE, 3, 2)[:1])
    return w[:first] + inst(DECORATE, 53, 2) + inst(MEMBERDEC, 53, 0, 35, 0) + w[first:at] + push + w[at:]


PLAIN = module([], pointers=False)
PASSED_ON = module(at_address(8, 40) + inst(SELECT, 14, 42, 27, 41, 41) + inst(LOAD, 4, 43, 42, 2, 4))

with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / "t.cpp").write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "d3d12"), str(d / "t.cpp"),
                    "-o", str(d / "t.exe")], check=True)

    def rewrite(w):
        (d / "in.spv").write_bytes(struct.pack("<%dI" % len(w), *w))
        r = subprocess.run([str(d / "t.exe"), str(d / "in.spv"), str(d / "out.spv")], capture_output=True, text=True)
        need(r.returncode in (0, 1), "the test program ended with %d" % r.returncode)
        out = (d / "out.spv").read_bytes()
        return r.returncode == 0, list(struct.unpack("<%dI" % (len(out) // 4), out)), r.stdout

    ok, out, why = rewrite(GOOD)
    need(ok, "refused a plain load, store and atomic: " + why)
    ins = parse(out)
    fn = ins[[op for op, _ in ins].index(FUNC):]
    pointer_types = {x[0]: x for op, x in ins if op == PTR}
    need(not any(op == CONVERT for op, _ in fn), "an address is still made a pointer")
    need(not any(op == CHAIN and pointer_types[x[0]][1] == PHYSICAL for op, x in fn), "an access through a physical pointer is left")
    table = [x[0] for op, x in ins if op == DECORATE and x[1:] == [34, 29]]
    need(len(table) == 1 and any(op == DECORATE and x == [table[0], 33, 0] for op, x in ins), "the table is not u0, space 29")
    chains = [x for op, x in fn if op == CHAIN]
    need(len(chains) == 1 + 4 + 1 + 1, "%d accesses, not one for each word" % len(chains))
    marked = {x[0] for op, x in ins if op == DECORATE and x[1:] == [5300]}
    need(all(x[2] == table[0] and x[1] in marked and x[3] in marked for x in chains), "an access outside the table, or not non-uniform")

    # each chain's slot and word, worked out from the constants as the GPU would
    val = {x[1]: x[2] | (x[3] << 32 if len(x) > 3 else 0) for op, x in ins if op == CONST}
    for op, x in fn:
        if op == 113:
            val[x[1]] = val[x[2]] & 0xFFFFFFFF
        elif op == 194:
            val[x[1]] = val[x[2]] >> val[x[3]]
        elif op == 128 and x[2] in val and x[3] in val:
            val[x[1]] = val[x[2]] + val[x[3]]
    got = [(val[x[3]], val[x[5]]) for x in chains]
    want = [(SLOT, BYTE // 4 + k) for k in (0, 0, 1, 2, 3, 0, 0)]
    need(got == want, "the accesses are at %r, not %r" % (got, want))
    results = {x[1] for op, x in fn if op in (LOAD, ATOMIC_IADD, 80, 124)}
    need({42, 45, 50} <= results, "a value the shader uses after it is gone")

    for base, same in (((61, 62), True), ((62, 61), True), ((61, 22), False), ((22, 62), False)):
        ok, out, why = rewrite(through_table(base))
        need(ok, "refused a load through the page table: " + why)
        ins = parse(out)
        fn = ins[[op for op, _ in ins].index(FUNC):]
        table = [x[0] for op, x in ins if op == DECORATE and x[1:] == [34, 29]]
        marked = {x[0] for op, x in ins if op == DECORATE and x[1:] == [5300]}
        chains = [x for op, x in fn if op == CHAIN and x[2] == table[0]]
        need(len(chains) == 2, "%d accesses through the page table, not 2" % len(chains))
        need([x[1] in marked for x in chains] == [not same, True] and [x[3] in marked for x in chains] == [not same, True],
             "the page table's slot marked non-uniform, or an address's not (base %r)" % (base,))
        if same:   # (its slot is the high word of the pushed address)
            high = next(x[2] for op, x in fn if op == 113 and x[1] == chains[0][3])
            need(any(op == 194 and x[1] == high and x[2] == 61 for op, x in fn), "the slot is not the pushed address's")
        if shutil.which("spirv-val"):
            r = subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(d / "out.spv")], capture_output=True, text=True)
            need(r.returncode == 0, "spirv-val: " + r.stdout + r.stderr)

    ok, out, why = rewrite(PLAIN)
    need(ok and out == PLAIN, "changed a module with no pointer")
    ok, out, why = rewrite(PASSED_ON)
    need(not ok and why and out == PASSED_ON, "took a pointer passed on as a value, or changed what it refused")

    if shutil.which("spirv-val"):
        rewrite(GOOD)
        r = subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(d / "out.spv")], capture_output=True, text=True)
        need(r.returncode == 0, "spirv-val: " + r.stdout + r.stderr)
print("guest pointers below shader model 6.6 go through the table, word for word")

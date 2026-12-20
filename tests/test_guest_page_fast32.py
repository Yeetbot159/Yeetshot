"""The guest page table's lookup in 32-bit words (RX_VK_GP_FAST32, guest_page_fast32.h) gives every address the 64-bit
lookup's answer: in a window or not, the same entry, the same byte in the page.

Checked here, against the 64-bit form spirv_emit_context.cpp's table_window emits (each window's offset, compared with its
size, shifted, numbered after the windows before it), written out in C++:
- every window's first and last byte, a byte either side of each, every 4 KB page edge near them, every 4 GB boundary inside
  and around them, addresses below 4 GB, above 1 TB and at the top of the address space, and 2 million random addresses
  (half inside the windows);
- an entry's byte in the table fits 32 bits (the emitter shifts the entry left by 3 in a 32-bit word);
- guest_page_fast32.h's windows are page_table_census.h's (static_assert in the emitter for its own constants).

And the SPIR-V the emitter writes, run: spirv_emit_context.cpp's own table_window, table_window32, guest_lookup, page_load
and psb_load, cut from it as they are, built with this repository's Sirit into a module of three helpers (guest_lookup for a
4-byte and a 16-byte access, page_load of a word), once with RX_VK_GP_FAST32 unset and once with 0. spirv-val checks each
module; a small evaluator here runs the helpers' instructions for each address of the list above (window edges, page
edges, 4 GB boundaries, below 4 GB, above 1 TB, the top of the address space, random ones), over a page table in which one
entry in five maps nothing, and compares each answer with the 64-bit rule's: the device address guest_lookup hands its
access, the miss where none, the word page_load reads, 0 where none. The same cut with the low and high words' composite
extracts swapped must fail it, so the check sees the word extraction.

No Vulkan, GPU or game. python -I -B tests/test_guest_page_fast32.py [--cxx clang++] [--headers <SPIRV-Headers/include>]
[--spirv-val spirv-val] [--source <tree>]
"""
import argparse
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{spirv_headers}", "--spirv-val", "{spirv_val}"]
# (spirv-val: SPIRV-Tools comes with the Linux runner's packages, not on Windows)
RUN_ALL_SKIP = {"windows": "needs spirv-val: checked on Linux"}

ROOT = Path(__file__).resolve().parents[1]
HEADER = "gpu/vk/eden/shader_recompiler/backend/spirv/guest_page_fast32.h"
EMITTER = "gpu/vk/eden/shader_recompiler/backend/spirv/spirv_emit_context.cpp"
CENSUS = "gpu/vk/page_table_census.h"

FIXTURE = r"""
#include "guest_page_fast32.h"
#include "page_table_census.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
using namespace Shader::Backend::SPIRV;
static long checked = 0, inside = 0;
#define CHECK(x, a) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s at %016llx\n", __LINE__, #x, (unsigned long long)(a)); std::exit(1); } } while (0)

struct Ref { bool in; uint64_t index, offset; };
// (spirv_emit_context.cpp table_window, the 64-bit form)
static Ref reference(uint64_t addr) {
    const uint64_t oa = addr - 0x1000000000ull, ob = addr - 0x7e00000000ull, oc = addr - 0x10000000000ull;
    const bool in_a = oa < (8ull << 30), in_b = ob < (8ull << 30), in_c = oc < (4ull << 30);
    const uint64_t pc = (oc >> 12) + (((8ull << 30) + (8ull << 30)) >> 12), pb = (ob >> 12) + ((8ull << 30) >> 12);
    return {in_a || in_b || in_c, in_a ? oa >> 12 : in_b ? pb : pc, addr & 0xfff};
}

static void check(uint64_t addr) {
    const Ref r = reference(addr);
    const Fast32Lookup f = fast32_lookup(static_cast<uint32_t>(addr), static_cast<uint32_t>(addr >> 32));
    CHECK(f.in_window == r.in, addr);
    CHECK(f.offset == r.offset, addr);
    if (r.in) {
        CHECK(f.index == r.index, addr);
        CHECK(r.index < mkwvk::kPageTableEntries, addr);
        CHECK((uint64_t(f.index) << 3) < (1ull << 32), addr);   // (the entry's byte in a 32-bit word)
        CHECK(uint32_t(f.index << 3) == uint64_t(r.index) << 3, addr);
        ++inside;
    }
    ++checked;
}

int main() {
    // (the windows: page_table_census.h's)
    for (int i = 0; i < 3; ++i) {
        CHECK(kGuestPageWindows[i].base == mkwvk::kPageWindows[i].base, i);
        CHECK(kGuestPageWindows[i].bytes == mkwvk::kPageWindows[i].bytes, i);
    }
    std::vector<uint64_t> edges;
    for (const auto& w : kGuestPageWindows) {
        for (uint64_t e : {w.base, w.base + w.bytes}) {
            for (int64_t d = -3 * 4096 - 17; d <= 3 * 4096 + 17; ++d) edges.push_back(e + d);
        }
        for (uint64_t g = w.base - (8ull << 32); g <= w.base + w.bytes + (8ull << 32); g += 1ull << 32) {
            for (int64_t d : {-4097, -4096, -4095, -16, -1, 0, 1, 15, 4095, 4096, 4097}) edges.push_back(g + d);
        }
    }
    for (uint64_t a : {0ull, 1ull, 0xfffull, 0x1000ull, 0xffffffffull, 0x100000000ull, 0x0fffffffffull, 0x7dffffffffull,
                       0xffffffffffull, 0x10100000000ull, 0x20000000000ull, 0x7fffffffffffull, 0x8000000000000000ull,
                       0xfffffffffffff000ull, 0xffffffffffffffffull, 0x1000000000ull | (1ull << 40), 0x7e00000000ull | (1ull << 48),
                       0x10000000000ull | (1ull << 63)})
        edges.push_back(a);
    for (uint64_t a : edges) check(a);
    std::mt19937_64 rng(1234);
    for (int i = 0; i < 1000000; ++i) check(rng());
    for (int i = 0; i < 1000000; ++i) {
        const auto& w = kGuestPageWindows[rng() % 3];
        check(w.base + rng() % w.bytes);
    }
    // (every page of every window's first and last 64 MB, and of the 4 GB edges inside)
    for (const auto& w : kGuestPageWindows) {
        for (uint64_t p = 0; p < (64ull << 20); p += 4096) { check(w.base + p); check(w.base + w.bytes - 4096 + (p & 0xfff) - p); }
        for (uint64_t g = w.base + (1ull << 32); g < w.base + w.bytes; g += 1ull << 32)
            for (uint64_t p = 0; p < (1ull << 24); p += 4096) { check(g - p - 1); check(g + p); }
    }
    std::printf("ok: %ld addresses, %ld inside the windows\n", checked, inside);
    return 0;
}
"""


# (the emitted lookup: the emitter's own lambdas, cut from spirv_emit_context.cpp, in a Sirit module of three helpers)
EMITTED = r"""
#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>
#include <sirit/sirit.h>
#include "guest_page_fast32.h"
using namespace Shader::Backend::SPIRV;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Sirit::Id;
@CONSTANTS@
// (the members of EmitContext the cut lambdas use)
struct Ctx : Sirit::Module {
    Ctx() : Sirit::Module(0x00010400) {}
    Id U1, U64;
    std::array<Id, 5> U32;
    Id rescaling_push_constants;
    u32 guest_pages_member_index{0};
    bool follow_pointers{true}, wants_guest_pages{true};
    int gp_level{3};
    Id Const(u32 value) { return Constant(U32[1], value); }

    std::vector<u32> build() {
        AddCapability(spv::Capability::Shader);
        AddCapability(spv::Capability::Int64);
        AddCapability(spv::Capability::PhysicalStorageBufferAddresses);
        AddExtension("SPV_KHR_physical_storage_buffer");
        SetMemoryModel(spv::AddressingModel::PhysicalStorageBuffer64, spv::MemoryModel::GLSL450);
        U1 = TypeBool();
        U32[1] = TypeInt(32, false);
        U32[2] = TypeVector(U32[1], 2);
        U64 = TypeInt(64, false);
        const Id push_block{TypeStruct(U64)};   // (the push block: the table's device address, member 0)
        Decorate(push_block, spv::Decoration::Block);
        MemberDecorate(push_block, 0, spv::Decoration::Offset, 0U);
        rescaling_push_constants = AddGlobalVariable(TypePointer(spv::StorageClass::PushConstant, push_block),
                                                     spv::StorageClass::PushConstant);
        const Id zero{Const(0U)};
@PSB_LOAD@
@LOOKUPS@
@PAGE_LOAD@;
        std::vector<Id> helpers;
        for (u32 size : {4U, 16U}) {   // (guest_lookup's hit returns the device address it hands the access; ~0 a miss)
            const Id f{OpFunction(U64, spv::FunctionControlMask::DontInline, TypeFunction(U64, U64))};
            const Id addr{OpFunctionParameter(U64)};
            AddLabel();
            guest_lookup(addr, size, [&](Id target) { OpReturnValue(target); });
            OpReturnValue(Constant(U64, u64{~0ull}));
            OpFunctionEnd();
            Name(f, size == 4 ? "guest_lookup4" : "guest_lookup16");
            helpers.push_back(f);
        }
        const Id load{OpFunction(U32[1], spv::FunctionControlMask::DontInline, TypeFunction(U32[1], U64))};
        const Id addr{OpFunctionParameter(U64)};
        AddLabel();
        OpReturnValue(page_load(U32[1], addr));
        OpFunctionEnd();
        Name(load, "page_load");
        const Id void_type{TypeVoid()};
        const Id entry{OpFunction(void_type, spv::FunctionControlMask::MaskNone, TypeFunction(void_type))};
        AddLabel();
        const Id probe{Constant(U64, u64{kGuestPagesBase})};
        for (const Id f : helpers) OpFunctionCall(U64, f, probe);
        OpFunctionCall(U32[1], load, probe);
        OpReturn();
        OpFunctionEnd();
        AddEntryPoint(spv::ExecutionModel::GLCompute, entry, "main", rescaling_push_constants);
        AddExecutionMode(entry, spv::ExecutionMode::LocalSize, 1U, 1U, 1U);
        return Assemble();
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    Ctx ctx;
    const std::vector<u32> code{ctx.build()};
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) return 3;
    const size_t n = std::fwrite(code.data(), 4, code.size(), f);
    std::fclose(f);
    return n == code.size() ? 0 : 4;
}
"""

WORDS_LO = "OpCompositeExtract(U32[1], words, 0U)"
WORDS_HI = "OpCompositeExtract(U32[1], words, 1U)"

# (the 64-bit rule, as the C++ reference above: an address's entry is its page in its window, after the windows before it)
WINDOWS = [(0x1000000000, 8 << 30), (0x7E00000000, 8 << 30), (0x10000000000, 4 << 30)]
ENTRIES = sum(size >> 12 for _, size in WINDOWS)
TABLE = 0x6000_0000_0000   # (the pushed table's device address)
PAGES = 0x7000_0000_0000
MISS = (1 << 64) - 1
M64 = (1 << 64) - 1


def entry_of(addr):
    first = 0
    for base, size in WINDOWS:
        if 0 <= addr - base < size:
            return first + ((addr - base) >> 12)
        first += size >> 12
    return None


def page_of(entry):
    """The table's word for an entry: one in five maps nothing (0), the others a page of their own"""
    return 0 if entry % 5 == 2 else PAGES + entry * 0x3000


def byte_at(addr):
    """Device memory: the table's words at TABLE, a byte made from its address everywhere else"""
    if TABLE <= addr < TABLE + 8 * ENTRIES:
        e, k = divmod(addr - TABLE, 8)
        return (page_of(e) >> (8 * k)) & 0xFF
    return ((addr * 0x9E3779B97F4A7C15) & M64) >> 56


def read(addr, nbytes):
    return sum(byte_at((addr + k) & M64) << (8 * k) for k in range(nbytes))


def expect_lookup(addr, size):
    e, offset = entry_of(addr), addr & 0xFFF
    if e is None or offset > 0x1000 - size or page_of(e) == 0:
        return MISS
    return page_of(e) + offset


def expect_load(addr):
    e = entry_of(addr)
    if e is None or page_of(e) == 0:
        return 0
    return read(page_of(e) + (addr & 0xFFF), 4)


def addresses():
    """Window edges and the bytes and pages around them, page offsets either side of an access's fit, every 4 GB boundary in
    and around each window, below 4 GB, above 1 TB, the top of the address space, a window's address with high bits set, and
    random ones (most inside the windows)"""
    out = set()
    near = (-8193, -4097, -4096, -4095, -4084, -4081, -4080, -17, -16, -4, -1, 0, 1, 3, 4, 12, 15, 16,
            4079, 4080, 4081, 4092, 4093, 4095, 4096, 4097, 8191, 8192)
    for base, size in WINDOWS:
        for edge in (base, base + size):
            out.update(edge + d for d in near)
        for g in range(base - (8 << 32), base + size + (9 << 32), 1 << 32):
            out.update(g + d for d in (-4097, -4096, -1, 0, 1, 4092, 4093, 4095, 4096))
    out.update([0, 1, 0xFFC, 0xFFF, 0x1000, 0xFFFFFFFF, 1 << 32, 0xFFFFFFFFF, 0x7DFFFFFFFF, (1 << 40) - 1,
                (1 << 40) + (4 << 30), 0x10100000000, 0x20000000000, 0x7FFFFFFFFFFF, 1 << 63, (1 << 64) - 4096, (1 << 64) - 1,
                0x1000000000 | (1 << 40), 0x1000000000 | (1 << 35), 0x7E00000000 | (1 << 48), 0x10000000000 | (1 << 63),
                0x10000000000 | (1 << 32)])
    rng = random.Random(1234)
    out.update(rng.getrandbits(64) for _ in range(300))
    for _ in range(900):
        base, size = rng.choice(WINDOWS)
        out.add(base + rng.randrange(size))
    return sorted(a & M64 for a in out)


def opcodes(headers):
    text = (headers / "spirv/unified1/spirv.hpp11").read_text(encoding="utf-8")
    names = {}
    for name, number in re.findall(r"\b(Op\w+) = (\d+),", between(text, "enum class Op : unsigned {", "};")):
        names.setdefault(int(number), name)   # (the first name of a number: the core one before its aliases)
    return names


class Module:
    """A SPIR-V module's helpers, run on the CPU: the instructions the lookup emits, structured branches and returns, loads
    from the push block and through physical storage buffer pointers"""

    def __init__(self, words, names):
        if words[0] != 0x07230203:
            raise SystemExit("not a SPIR-V module")
        self.types, self.values, self.names, self.funcs = {}, {}, {}, {}
        func = label = None
        i = 5
        while i < len(words):
            n, op = words[i] >> 16, names.get(words[i] & 0xFFFF, words[i] & 0xFFFF)
            a = words[i + 1:i + n]
            i += n
            if op == "OpName":
                self.names[a[0]] = struct.pack("<%dI" % (len(a) - 1), *a[1:]).split(b"\0")[0].decode()
            elif op == "OpTypeBool":
                self.types[a[0]] = ("bool",)
            elif op == "OpTypeInt":
                self.types[a[0]] = ("int", a[1])
            elif op == "OpTypeVector":
                self.types[a[0]] = ("vec", self.types[a[1]][1], a[2])
            elif op in ("OpTypeStruct", "OpTypePointer", "OpTypeVoid", "OpTypeFunction"):
                self.types[a[0]] = (op,)
            elif op == "OpConstant":
                self.values[a[1]] = a[2] | (a[3] << 32 if len(a) > 3 else 0)
            elif op in ("OpConstantTrue", "OpConstantFalse"):
                self.values[a[1]] = op == "OpConstantTrue"
            elif op == "OpConstantNull":
                t = self.types[a[0]]
                self.values[a[1]] = False if t[0] == "bool" else (0,) * t[2] if t[0] == "vec" else 0
            elif op == "OpVariable":
                self.values[a[1]] = ("push",)
            elif op == "OpFunction":
                func = {"params": [], "blocks": {}, "entry": None}
                self.funcs[a[1]] = func
            elif op == "OpFunctionParameter":
                func["params"].append(a[1])
            elif op == "OpLabel":
                label = a[0]
                func["blocks"][label] = []
                func["entry"] = func["entry"] or label
            elif op == "OpFunctionEnd":
                func = label = None
            elif func is not None and label is not None:
                func["blocks"][label].append((op, a))

    def function(self, name):
        found = [f for fid, f in self.funcs.items() if self.names.get(fid) == name]
        if len(found) != 1:
            raise SystemExit(f"FAIL: the module has no one function {name}")
        return found[0]

    def uses(self, name, op):
        return any(o == op for block in self.function(name)["blocks"].values() for o, _ in block)

    def run(self, name, args, table):
        f = self.function(name)
        v = dict(self.values)
        v.update(zip(f["params"], args))
        label = f["entry"]
        for _ in range(64):   # (blocks run: the lookup's are a handful)
            for op, a in f["blocks"][label]:
                if op == "OpSelectionMerge":
                    continue
                if op == "OpBranch":
                    label = a[0]
                    break
                if op == "OpBranchConditional":
                    label = a[1] if v[a[0]] else a[2]
                    break
                if op == "OpReturnValue":
                    return v[a[0]]
                if op == "OpCompositeExtract":   # (its indices are literals, not ids)
                    v[a[1]] = v[a[2]][a[3]]
                    continue
                v[a[1]] = self.step(op, self.types[a[0]], [v.get(x, x) for x in a[2:]], table)
            else:
                raise SystemExit(f"FAIL: a block of {name} has no branch or return")
        raise SystemExit(f"FAIL: {name} does not return")

    @staticmethod
    def step(op, t, x, table):
        m = (1 << t[1]) - 1 if t[0] == "int" else None
        if op == "OpAccessChain":   # (member 0 of the push block, or of a block at a device address)
            if x[1:] != [0] and not (x[0] == ("push",) and len(x) == 2):
                raise SystemExit(f"FAIL: an access chain the evaluator does not know: {x}")
            return ("table",) if x[0] == ("push",) else x[0]
        if op == "OpConvertUToPtr":
            return ("device", x[0])
        if op == "OpLoad":
            if x[0] == ("table",):
                return table
            nbytes = t[1] // 8 if t[0] == "int" else t[1] * t[2] // 8
            return read(x[0][1], nbytes)
        if op == "OpBitcast":   # (a scalar's low bits are the vector's first component: SPIR-V's OpBitcast)
            if t[0] == "vec" and isinstance(x[0], int):
                return tuple((x[0] >> (t[1] * k)) & ((1 << t[1]) - 1) for k in range(t[2]))
            if t[0] == "int" and isinstance(x[0], tuple):
                w = t[1] // len(x[0])
                return sum(c << (w * k) for k, c in enumerate(x[0]))
            return x[0] & m
        ops = {
            "OpIAdd": lambda: (x[0] + x[1]) & m, "OpISub": lambda: (x[0] - x[1]) & m,
            "OpShiftLeftLogical": lambda: (x[0] << x[1]) & m, "OpShiftRightLogical": lambda: x[0] >> x[1],
            "OpBitwiseAnd": lambda: x[0] & x[1], "OpBitwiseOr": lambda: x[0] | x[1], "OpUConvert": lambda: x[0] & m,
            "OpIEqual": lambda: x[0] == x[1], "OpINotEqual": lambda: x[0] != x[1], "OpULessThan": lambda: x[0] < x[1],
            "OpULessThanEqual": lambda: x[0] <= x[1], "OpUGreaterThan": lambda: x[0] > x[1],
            "OpUGreaterThanEqual": lambda: x[0] >= x[1], "OpLogicalAnd": lambda: x[0] and x[1],
            "OpLogicalOr": lambda: x[0] or x[1], "OpLogicalNot": lambda: not x[0],
            "OpSelect": lambda: x[1] if x[0] else x[2],
        }
        if op not in ops:
            raise SystemExit(f"FAIL: the evaluator has no {op}")
        return ops[op]()


def wrong_answers(module, addrs):
    """(helper, address, answer, the 64-bit rule's) for each answer that differs"""
    bad = []
    for addr in addrs:
        for name, want in (("guest_lookup4", expect_lookup(addr, 4)), ("guest_lookup16", expect_lookup(addr, 16)),
                           ("page_load", expect_load(addr))):
            got = module.run(name, [addr], TABLE)
            if got != want:
                bad.append((name, addr, got, want))
    return bad


def emitted(a, src, tmp):
    """The emitter's lookup built, validated and run; the number of failures"""
    emitter = (src / EMITTER).read_text(encoding="utf-8")
    lookups = between(emitter, "const auto table_window = [&](Id addr) {", "using DefPtr = Id StorageDefinitions::*;")
    pieces = {
        "@CONSTANTS@": between(emitter, "constexpr unsigned long long kGuestPagesBase = ",
                               "void EmitContext::DefineGlobalMemoryFunctions"),
        "@PSB_LOAD@": between(emitter, "std::map<u32, std::pair<Id, Id>> psb_types;", "const auto psb_member"),
        "@PAGE_LOAD@": block(emitter, "const auto page_load = [&](Id type, Id addr) {"),
    }
    if lookups.count(WORDS_LO) != 1 or lookups.count(WORDS_HI) != 1:
        print("FAIL: table_window32 takes the address's words as", WORDS_LO, "and", WORDS_HI, "no more")
        return 1
    swapped = lookups.replace(WORDS_LO, "@LO@").replace(WORDS_HI, WORDS_LO).replace("@LO@", WORDS_HI)
    sirit = src / "gpu/vk/sirit"
    inc = [f"-I{sirit / 'include'}", f"-I{sirit / 'src'}", f"-I{a.headers}", f"-I{(src / HEADER).parent}"]
    objects = []
    for k, unit in enumerate(sorted((sirit / "src").rglob("*.cpp"))):
        objects.append(tmp / f"sirit{k}.o")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-c", *inc, str(unit), "-o", str(objects[-1])], check=True)
    exes = {}
    for which, text in (("emitted", lookups), ("swapped", swapped)):
        fixture = EMITTED
        for key, piece in dict(pieces, **{"@LOOKUPS@": text}).items():
            fixture = fixture.replace(key, piece)
        cpp = tmp / f"{which}.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        exes[which] = tmp / which
        r = subprocess.run([a.cxx, "-std=c++20", "-O1", *inc, str(cpp), *map(str, objects), "-o", str(exes[which])],
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            return 1
    names = opcodes(a.headers)
    addrs = addresses()
    kinds = {"hit": 0, "unmapped": 0, "outside": 0, "past its page": 0}
    for addr in addrs:
        e = entry_of(addr)
        kinds["outside" if e is None else "unmapped" if page_of(e) == 0 else
              "past its page" if (addr & 0xFFF) > 0x1000 - 16 else "hit"] += 1
    if not all(kinds.values()):
        print("FAIL: the addresses do not cover every case:", kinds)
        return 1
    fails = 0
    for which, value, want_32 in (("emitted", None, True), ("emitted", "0", False), ("swapped", None, True)):
        env = {k: v for k, v in os.environ.items() if k != "RX_VK_GP_FAST32"}
        if value is not None:
            env["RX_VK_GP_FAST32"] = value
        spv = tmp / f"{which}-{value}.spv"
        subprocess.run([str(exes[which]), str(spv)], env=env, check=True)
        what = f"{which}, RX_VK_GP_FAST32={'unset' if value is None else value}"
        r = subprocess.run([a.spirv_val, "--target-env", "vulkan1.3", str(spv)], capture_output=True, text=True)
        if r.returncode:
            print(f"FAIL: spirv-val ({what}):", r.stdout + r.stderr)
            fails += 1
            continue
        data = spv.read_bytes()
        module = Module(list(struct.unpack("<%dI" % (len(data) // 4), data)), names)
        for helper in ("guest_lookup4", "page_load"):   # (the 32-bit form takes the address's words, the 64-bit one none)
            if module.uses(helper, "OpBitcast") != want_32:
                print(f"FAIL: {what}: {helper} is not the {'32' if want_32 else '64'}-bit lookup")
                fails += 1
        bad = wrong_answers(module, addrs)
        if which == "swapped":   # (the check must see the words swapped)
            if bad:
                print(f"ok: {what}: {len(bad)} wrong answers, as it must (e.g. {bad[0][0]} at {bad[0][1]:#x})")
            else:
                print(f"FAIL: {what}: every answer right, so the check does not see the address's words")
                fails += 1
            continue
        for name, addr, got, want in bad[:10]:
            print(f"FAIL: {what}: {name}({addr:#018x}) = {got!r}, the 64-bit rule's {want:#x}")
        fails += bool(bad)
        if not bad:
            print(f"ok: {what}: valid, {len(addrs)} addresses x 3 helpers as the 64-bit rule ({kinds})")
    return fails


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    ap.add_argument("--headers", type=Path, default=Path(os.environ.get("LONGSHOT_SPIRV_HEADERS", "/usr/include")),
                    help="SPIRV-Headers' include folder (spirv/unified1/spirv.hpp11)")
    ap.add_argument("--spirv-val", default="spirv-val")
    ap.add_argument("--source", type=Path, default=ROOT)
    a = ap.parse_args()
    src = a.source
    emitter = (src / EMITTER).read_text(encoding="utf-8")
    fails = []
    for needle, why in [
        ('#include "shader_recompiler/backend/spirv/guest_page_fast32.h"', "the emitter includes the header"),
        ("kGuestPageWindows[0].base == kGuestPagesBase", "the emitter's constants are the header's"),
    ]:
        if needle not in emitter:
            fails.append(why)
    if emitter.count("const Lookup32 l{table_window32(addr)};") != 2:
        fails.append("both the page_load and the guest_lookup paths take the 32-bit lookup")
    switches = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if not re.search(r"^SW\(RX_VK_GP_FAST32,", switches, re.M):
        fails.append("RX_VK_GP_FAST32 is in switches.def")
    if fails:
        for f in fails:
            print("FAIL:", f)
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        cpp = tmp / "t.cpp"
        exe = tmp / "t"
        cpp.write_text(FIXTURE, encoding="utf-8")
        inc = [f"-I{(src / HEADER).parent}", f"-I{(src / CENSUS).parent}"]
        r = subprocess.run([a.cxx, "-std=c++20", "-O2", *inc, str(cpp), "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout + r.stderr, end="")
        if r.returncode:
            return r.returncode
        return 1 if emitted(a, src, tmp) else 0


if __name__ == "__main__":
    sys.exit(main())

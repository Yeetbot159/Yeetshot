// (longshot) Compute-stage warp lowering for the wave16 Direct3D 12 renderer.
//
// A guest compute workgroup is a set of 32-lane warps. The host wave is 16 lanes, so subgroup
// operations cannot be the hardware's. The shader keeps its workgroup size and its WorkgroupId /
// LocalInvocationId; every group operation is lowered to one workgroup-shared u32 array over the
// guest warp's 32 consecutive linear invocations, with workgroup barriers. A LocalInvocationIndex
// input supplies the linear invocation index, and the subgroup builtins (lane id, masks, size) are
// computed from it. The generated subgroup-f32-add election loop of Eden's Direct3D 12 profile is
// disabled separately (profile.no_subgroup_f32_cas), so the only group operations left are the
// guest's own. The whole workgroup participates in the barriers; the guest shaders seen so far
// keep their group operations in warp-uniform control flow.
#include "d3d_fragment_wrap.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace d3d {
namespace {

using Ins = std::vector<uint32_t>;

enum : uint16_t {
    OpUndef = 1,
    OpEntryPoint = 15,
    OpExecutionMode = 16,
    OpTypeVoid = 19,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeArray = 28,
    OpTypePointer = 32,
    OpTypeFunction = 33,
    OpConstantTrue = 41,
    OpConstantFalse = 42,
    OpConstant = 43,
    OpFunction = 54,
    OpFunctionEnd = 56,
    OpVariable = 59,
    OpLoad = 61,
    OpStore = 62,
    OpAccessChain = 65,
    OpDecorate = 71,
    OpCompositeConstruct = 80,
    OpIAdd = 128,
    OpISub = 130,
    OpIEqual = 170,
    OpINotEqual = 171,
    OpULessThan = 176,
    OpShiftRightLogical = 194,
    OpShiftLeftLogical = 196,
    OpBitwiseOr = 197,
    OpBitwiseXor = 198,
    OpBitwiseAnd = 199,
    OpControlBarrier = 224,
    OpSelect = 169,
    OpGroupNonUniformAll = 334,
    OpGroupNonUniformAny = 335,
    OpGroupNonUniformBroadcast = 337,
    OpGroupNonUniformBallot = 339,
    OpGroupNonUniformShuffle = 345,
    OpGroupNonUniformShuffleXor = 346,
};
enum : uint32_t {
    ExecGLCompute = 5,
    DecBuiltIn = 11,
    StorageInput = 1,
    StorageWorkgroup = 4,
    BuiltinLocalInvocationIndex = 29,
    BuiltinSubgroupSize = 36,
    BuiltinSubgroupMaxSize = 37,
    BuiltinNumSubgroups = 38,
    BuiltinNumEnqueuedSubgroups = 39,
    BuiltinSubgroupId = 40,
    BuiltinSubgroupLocalInvocationId = 41,
    BuiltinSubgroupEqMask = 4416,
    BuiltinSubgroupGeMask = 4417,
    BuiltinSubgroupGtMask = 4418,
    BuiltinSubgroupLeMask = 4419,
    BuiltinSubgroupLtMask = 4420,
    ScopeWorkgroup = 2,
    MemorySemantics = 264,
};

uint16_t op_of(const Ins& i) { return static_cast<uint16_t>(i[0] & 0xffffu); }
Ins mk(uint16_t op, std::initializer_list<uint32_t> a) {
    Ins out;
    out.reserve(a.size() + 1);
    out.push_back((static_cast<uint32_t>(a.size() + 1) << 16) | op);
    out.insert(out.end(), a.begin(), a.end());
    return out;
}
Ins mkv(uint16_t op, const std::vector<uint32_t>& a) {
    Ins out;
    out.reserve(a.size() + 1);
    out.push_back((static_cast<uint32_t>(a.size() + 1) << 16) | op);
    out.insert(out.end(), a.begin(), a.end());
    return out;
}

/// The operands after the opword and its word count.
size_t entry_interface_start(const Ins& ii) {
    for (size_t j = 3; j < ii.size(); j++) {
        const uint32_t w = ii[j];
        if ((w & 0xffu) == 0 || ((w >> 8) & 0xffu) == 0 || ((w >> 16) & 0xffu) == 0 || ((w >> 24) & 0xffu) == 0)
            return j + 1;
    }
    return ii.size();
}

} // namespace

bool wrap_compute_warps(std::vector<uint32_t>& spv, const uint32_t wg[3], std::string& why) {
    if (spv.size() < 5 || spv[0] != 0x07230203u) {
        why = "not a SPIR-V module";
        return false;
    }
    const uint64_t total64 = (uint64_t)wg[0] * wg[1] * wg[2];
    if (!wg[0] || !wg[1] || !wg[2] || total64 > 1024) {
        why = "the compute workgroup has no invocations or exceeds 1024 threads";
        return false;
    }
    const uint32_t total = (uint32_t)total64;
    // (a guest workgroup need not be a whole number of 32-lane warps: the last warp may be
    // partly active. Keep the host workgroup size the guest's, so global/local invocations and
    // barriers stay the guest's, and size the shared array to whole warps; the group operations
    // ignore the slots of lanes the workgroup does not have.)
    const uint32_t subgroups = (total + 31u) / 32u;
    const uint32_t padded = subgroups * 32u;
    std::vector<Ins> insts;
    for (size_t at = 5; at < spv.size();) {
        const uint32_t wc = spv[at] >> 16;
        if (!wc || at + wc > spv.size()) {
            why = "malformed SPIR-V instruction";
            return false;
        }
        insts.emplace_back(spv.begin() + at, spv.begin() + at + wc);
        at += wc;
    }
    uint32_t next = spv[3];
    const auto nid = [&] { return next++; };
    const uint32_t minor = (spv[1] >> 8) & 0xff;

    uint32_t u32 = 0, bool_ty = 0, uvec4 = 0, ptr_input_u32 = 0;
    std::unordered_map<uint32_t, uint32_t> builtin_of, const_u32;
    size_t entry_i = insts.size(), first_fn = insts.size(), first_type = insts.size(), first_var = insts.size();
    for (size_t i = 0; i < insts.size(); i++) {
        const Ins& ii = insts[i];
        const uint16_t o = op_of(ii);
        if (o == OpDecorate && ii.size() >= 4 && ii[2] == DecBuiltIn) builtin_of[ii[1]] = ii[3];
        if (o == OpTypeInt && ii.size() >= 4 && ii[2] == 32 && ii[3] == 0) u32 = ii[1];
        if (o == OpConstant && ii.size() >= 4 && u32 && ii[1] == u32) const_u32[ii[2]] = ii[3];
        if (o == OpTypeBool && ii.size() >= 2) bool_ty = ii[1];
        if (o == OpTypeVector && ii.size() >= 4 && ii[2] == u32 && ii[3] == 4) uvec4 = ii[1];
        if (o == OpTypePointer && ii.size() >= 4 && ii[2] == StorageInput && ii[3] == u32) ptr_input_u32 = ii[1];
        if (o == OpEntryPoint && ii.size() >= 4 && ii[1] == ExecGLCompute && entry_i == insts.size()) entry_i = i;
        if (o == OpFunction && first_fn == insts.size()) first_fn = i;
        if (first_fn == insts.size() && o == OpVariable && ii.size() >= 4 && first_var == insts.size()) first_var = i;
        if (first_fn == insts.size() &&
            (o == OpUndef || (o >= OpTypeVoid && o <= OpTypeFunction) || (o >= OpConstantTrue && o <= 46)) &&
            first_type == insts.size())
            first_type = i;
    }
    if (first_fn == insts.size() || first_type == insts.size() || entry_i == insts.size()) {
        why = "the compute shader has no function, type or entry point";
        return false;
    }
    if (first_var == insts.size()) first_var = first_fn;

    bool bad_builtin = false, has_subgroup_builtin = false, has_group_op = false;
    bool need_uvec4 = false;
    for (const auto& [var, b] : builtin_of) {
        (void)var;
        if (b == BuiltinNumEnqueuedSubgroups) bad_builtin = true;
        if ((b >= BuiltinSubgroupSize && b <= BuiltinSubgroupLocalInvocationId) ||
            (b >= BuiltinSubgroupEqMask && b <= BuiltinSubgroupLtMask))
            has_subgroup_builtin = true;
        if (b >= BuiltinSubgroupEqMask && b <= BuiltinSubgroupLtMask) need_uvec4 = true;
    }
    // Every group operation left in the module must be one this pass knows.
    for (const Ins& ii : insts) {
        const uint16_t o = op_of(ii);
        if (o == OpGroupNonUniformBallot) need_uvec4 = true;
        const bool is_group = (o >= 333 && o <= 366) || o == 4431 || o == 5110 || o == 5111 || o == 5296;
        if (!is_group) continue;
        if (o != OpGroupNonUniformAll && o != OpGroupNonUniformAny && o != OpGroupNonUniformBroadcast &&
            o != OpGroupNonUniformBallot && o != OpGroupNonUniformShuffle && o != OpGroupNonUniformShuffleXor) {
            why = "unsupported subgroup operation in a compute stage";
            return false;
        }
        const auto sci = ii.size() >= 4 ? const_u32.find(ii[3]) : const_u32.end();
        if (sci == const_u32.end() || sci->second != 3u) {
            why = "compute subgroup operation has non-subgroup scope";
            return false;
        }
        has_group_op = true;
    }
    if (bad_builtin) {
        why = "unsupported subgroup builtin in a compute stage";
        return false;
    }
    if (!has_group_op && !has_subgroup_builtin) return true;
    if (!u32 || !bool_ty || (need_uvec4 && !uvec4)) {
        why = "the compute shader lacks a type its subgroup lowering needs (u32, bool or uvec4)";
        return false;
    }

    // The linear invocation index: reuse the module's LocalInvocationIndex, or add one.
    uint32_t index_var = 0;
    for (const auto& [var, b] : builtin_of)
        if (b == BuiltinLocalInvocationIndex) index_var = var;
    const bool new_index = index_var == 0;
    if (new_index) index_var = nid();
    const bool new_input_ptr = ptr_input_u32 == 0;
    if (new_input_ptr) ptr_input_u32 = nid();

    const uint32_t c_i[32] = {nid(), nid(), nid(), nid(), nid(), nid(), nid(), nid(),
                              nid(), nid(), nid(), nid(), nid(), nid(), nid(), nid(),
                              nid(), nid(), nid(), nid(), nid(), nid(), nid(), nid(),
                              nid(), nid(), nid(), nid(), nid(), nid(), nid(), nid()};
    const uint32_t c_32 = nid(), c_all = nid(), c_not31 = nid(), c_total = nid(), c_subgroups = nid(), c_padded = nid();
    const uint32_t c_2 = nid(), c_sem = nid();
    const uint32_t ty_array = nid(), ty_ptr_wg_array = nid(), ty_ptr_wg_u32 = nid();
    const uint32_t shared_var = nid();

    std::vector<Ins> new_annotations, new_pre, new_vars;
    if (new_index) new_annotations.push_back(mk(OpDecorate, {index_var, DecBuiltIn, BuiltinLocalInvocationIndex}));
    if (new_input_ptr) new_pre.push_back(mk(OpTypePointer, {ptr_input_u32, StorageInput, u32}));
    // Constants first, then the array and pointer types that name one.
    for (uint32_t i = 0; i < 32; i++) new_pre.push_back(mk(OpConstant, {u32, c_i[i], i}));
    new_pre.push_back(mk(OpConstant, {u32, c_32, 32}));
    new_pre.push_back(mk(OpConstant, {u32, c_all, 0xffffffffu}));
    new_pre.push_back(mk(OpConstant, {u32, c_not31, 0xffffffe0u}));
    new_pre.push_back(mk(OpConstant, {u32, c_total, total}));
    new_pre.push_back(mk(OpConstant, {u32, c_subgroups, subgroups}));
    new_pre.push_back(mk(OpConstant, {u32, c_padded, padded}));
    new_pre.push_back(mk(OpConstant, {u32, c_2, 2u}));
    new_pre.push_back(mk(OpConstant, {u32, c_sem, MemorySemantics}));
    new_pre.push_back(mk(OpTypeArray, {ty_array, u32, c_padded}));
    new_pre.push_back(mk(OpTypePointer, {ty_ptr_wg_array, StorageWorkgroup, ty_array}));
    new_pre.push_back(mk(OpTypePointer, {ty_ptr_wg_u32, StorageWorkgroup, u32}));
    if (new_index) new_vars.push_back(mk(OpVariable, {ptr_input_u32, index_var, StorageInput}));
    new_vars.push_back(mk(OpVariable, {ty_ptr_wg_array, shared_var, StorageWorkgroup}));

    // The entry point's interface gains the new input, and (SPIR-V 1.4+) the shared variable.
    std::vector<uint32_t> entry_ops;
    {
        const Ins& ii = insts[entry_i];
        for (size_t j = 1; j < ii.size(); j++) entry_ops.push_back(ii[j]);
        std::set<uint32_t> in_iface;
        const size_t start = entry_interface_start(ii);
        for (size_t j = start; j < ii.size(); j++) in_iface.insert(ii[j]);
        auto add_iface = [&](uint32_t v) {
            if (in_iface.insert(v).second) entry_ops.push_back(v);
        };
        add_iface(index_var);
        if (minor >= 4) add_iface(shared_var);
    }
    const Ins new_entry = mkv(OpEntryPoint, entry_ops);

    auto emit_load_index = [&](std::vector<Ins>& out) -> uint32_t {
        const uint32_t id = nid();
        out.push_back(mk(OpLoad, {u32, id, index_var}));
        return id;
    };
    auto emit_lane = [&](std::vector<Ins>& out, uint32_t tid) -> uint32_t {
        const uint32_t id = nid();
        out.push_back(mk(OpBitwiseAnd, {u32, id, tid, c_i[31]}));
        return id;
    };
    auto emit_base = [&](std::vector<Ins>& out, uint32_t tid) -> uint32_t {
        const uint32_t id = nid();
        out.push_back(mk(OpBitwiseAnd, {u32, id, tid, c_not31}));
        return id;
    };
    auto emit_barrier = [&](std::vector<Ins>& out) {
        out.push_back(mk(OpControlBarrier, {c_2, c_2, c_sem}));
    };
    auto emit_shared_load = [&](std::vector<Ins>& out, uint32_t addr, uint32_t type, uint32_t result) -> uint32_t {
        const uint32_t ptr = nid();
        out.push_back(mk(OpAccessChain, {ty_ptr_wg_u32, ptr, shared_var, addr}));
        const uint32_t id = result ? result : nid();
        out.push_back(mk(OpLoad, {type, id, ptr}));
        return id;
    };
    auto emit_shared_store = [&](std::vector<Ins>& out, uint32_t addr, uint32_t value) {
        const uint32_t ptr = nid();
        out.push_back(mk(OpAccessChain, {ty_ptr_wg_u32, ptr, shared_var, addr}));
        out.push_back(mk(OpStore, {ptr, value}));
    };
    auto emit_ballot_mask = [&](std::vector<Ins>& out, uint32_t pred, uint32_t tid, uint32_t lane) -> uint32_t {
        const uint32_t sel = nid();
        out.push_back(mk(OpSelect, {u32, sel, pred, c_i[1], c_i[0]}));
        const uint32_t bit = nid();
        out.push_back(mk(OpShiftLeftLogical, {u32, bit, sel, lane}));
        emit_shared_store(out, tid, bit);
        emit_barrier(out);
        const uint32_t base = emit_base(out, tid);
        uint32_t acc = 0;
        for (uint32_t i = 0; i < 32; i++) {
            const uint32_t addr = nid();
            out.push_back(mk(OpIAdd, {u32, addr, base, c_i[i]}));
            uint32_t v = emit_shared_load(out, addr, u32, 0);
            if (total != padded) {
                const uint32_t in_bounds = nid(), safe = nid();
                out.push_back(mk(OpULessThan, {bool_ty, in_bounds, addr, c_total}));
                out.push_back(mk(OpSelect, {u32, safe, in_bounds, v, c_i[0]}));
                v = safe;
            }
            if (!acc) acc = v;
            else {
                const uint32_t nxt = nid();
                out.push_back(mk(OpBitwiseOr, {u32, nxt, acc, v}));
                acc = nxt;
            }
        }
        emit_barrier(out);
        return acc;
    };
    // (the lanes of the current guest warp that the workgroup has: the last warp may be short)
    auto emit_active = [&](std::vector<Ins>& out, uint32_t tid) -> uint32_t {
        const uint32_t base = emit_base(out, tid);
        const uint32_t rem = nid();
        out.push_back(mk(OpISub, {u32, rem, c_total, base}));
        const uint32_t less = nid();
        out.push_back(mk(OpULessThan, {bool_ty, less, rem, c_32}));
        const uint32_t active = nid();
        out.push_back(mk(OpSelect, {u32, active, less, rem, c_32}));
        return active;
    };
    // (one bit per active lane of the warp)
    auto emit_active_mask = [&](std::vector<Ins>& out, uint32_t active) -> uint32_t {
        const uint32_t is32 = nid();
        out.push_back(mk(OpIEqual, {bool_ty, is32, active, c_32}));
        // (shift's count 32 is undefined: take 31 and select all ones for a full warp)
        const uint32_t shamt = nid();
        out.push_back(mk(OpSelect, {u32, shamt, is32, c_i[31], active}));
        const uint32_t sh = nid();
        out.push_back(mk(OpShiftLeftLogical, {u32, sh, c_i[1], shamt}));
        const uint32_t m1 = nid();
        out.push_back(mk(OpISub, {u32, m1, sh, c_i[1]}));
        const uint32_t mask = nid();
        out.push_back(mk(OpSelect, {u32, mask, is32, c_all, m1}));
        return mask;
    };

    std::vector<Ins> out;
    out.reserve(insts.size() + 4096);
    for (size_t i = 0; i < insts.size(); i++) {
        if (i == first_type) out.insert(out.end(), new_annotations.begin(), new_annotations.end());
        if (i == first_var) out.insert(out.end(), new_pre.begin(), new_pre.end());
        if (i == first_fn) out.insert(out.end(), new_vars.begin(), new_vars.end());
        if (i == entry_i) {
            out.push_back(new_entry);
            continue;
        }
        const Ins& ii = insts[i];
        const uint16_t o = op_of(ii);
        if (o == OpLoad && ii.size() >= 3) {
            const auto bi = builtin_of.find(ii[3]);
            if (bi != builtin_of.end()) {
                const uint32_t b = bi->second;
                const uint32_t restype = ii[1], result = ii[2];
                if (b == BuiltinSubgroupLocalInvocationId) {
                    if (restype != u32) { why = "SubgroupLocalInvocationId is not u32"; return false; }
                    const uint32_t tid = emit_load_index(out);
                    // Use the original result id for the final value.
                    out.push_back(mk(OpBitwiseAnd, {u32, result, tid, c_i[31]}));
                    continue;
                }
                if (b == BuiltinSubgroupSize || b == BuiltinSubgroupMaxSize) {
                    if (restype != u32) { why = "SubgroupSize is not u32"; return false; }
                    out.push_back(mk(OpIAdd, {u32, result, c_32, c_i[0]}));
                    continue;
                }
                if (b == BuiltinNumSubgroups) {
                    if (restype != u32) { why = "NumSubgroups is not u32"; return false; }
                    out.push_back(mk(OpIAdd, {u32, result, c_subgroups, c_i[0]}));
                    continue;
                }
                if (b == BuiltinSubgroupId) {
                    if (restype != u32) { why = "SubgroupId is not u32"; return false; }
                    const uint32_t tid = emit_load_index(out);
                    out.push_back(mk(OpShiftRightLogical, {u32, result, tid, c_i[5]}));
                    continue;
                }
                if (b >= BuiltinSubgroupEqMask && b <= BuiltinSubgroupLtMask) {
                    if (restype != uvec4) { why = "subgroup mask is not uvec4"; return false; }
                    const uint32_t tid = emit_load_index(out);
                    const uint32_t lane = emit_lane(out, tid);
                    const uint32_t eq = nid(), lt = nid(), le = nid(), ge = nid(), gt = nid();
                    out.push_back(mk(OpShiftLeftLogical, {u32, eq, c_i[1], lane}));
                    out.push_back(mk(OpIAdd, {u32, lt, eq, c_all}));
                    out.push_back(mk(OpBitwiseOr, {u32, le, eq, lt}));
                    out.push_back(mk(OpBitwiseXor, {u32, ge, lt, c_all}));
                    out.push_back(mk(OpBitwiseXor, {u32, gt, le, c_all}));
                    uint32_t raw = eq;
                    if (b == BuiltinSubgroupEqMask) raw = eq;
                    else if (b == BuiltinSubgroupGeMask) raw = ge;
                    else if (b == BuiltinSubgroupGtMask) raw = gt;
                    else if (b == BuiltinSubgroupLeMask) raw = le;
                    else raw = lt;
                    out.push_back(mk(OpCompositeConstruct, {restype, result, raw, c_i[0], c_i[0], c_i[0]}));
                    continue;
                }
            }
        }
        if (o >= 333 && o <= 366) {
            const uint32_t restype = ii[1], result = ii[2];
            if (o == OpGroupNonUniformBroadcast || o == OpGroupNonUniformShuffle || o == OpGroupNonUniformShuffleXor) {
                if (restype != u32) { why = "only u32 broadcast/shuffle is supported"; return false; }
                const uint32_t value = ii[4], arg = ii[5];
                const uint32_t tid = emit_load_index(out);
                emit_shared_store(out, tid, value);
                emit_barrier(out);
                uint32_t addr;
                const uint32_t arg_m = nid();
                out.push_back(mk(OpBitwiseAnd, {u32, arg_m, arg, c_i[31]}));
                if (o == OpGroupNonUniformShuffleXor) {
                    addr = nid();
                    out.push_back(mk(OpBitwiseXor, {u32, addr, tid, arg_m}));
                } else {
                    const uint32_t base = emit_base(out, tid);
                    addr = nid();
                    out.push_back(mk(OpIAdd, {u32, addr, base, arg_m}));
                }
                // (a short last warp has no lane at addr: read within the padded array, then
                // select the caller's value; the guest cannot rely on an inactive lane's value)
                const uint32_t loaded = nid();
                emit_shared_load(out, addr, restype, loaded);
                const uint32_t valid = nid();
                out.push_back(mk(OpULessThan, {bool_ty, valid, addr, c_total}));
                out.push_back(mk(OpSelect, {restype, result, valid, loaded, value}));
                emit_barrier(out);
                continue;
            }
            const uint32_t tid = emit_load_index(out);
            const uint32_t lane = emit_lane(out, tid);
            const uint32_t active = emit_active(out, tid);
            const uint32_t lanes = emit_active_mask(out, active);
            const uint32_t pred = ii[4];
            const uint32_t raw = emit_ballot_mask(out, pred, tid, lane);
            const uint32_t acc = nid();
            out.push_back(mk(OpBitwiseAnd, {u32, acc, raw, lanes}));
            if (o == OpGroupNonUniformBallot) {
                if (restype != uvec4) { why = "Ballot is not uvec4"; return false; }
                out.push_back(mk(OpCompositeConstruct, {restype, result, acc, c_i[0], c_i[0], c_i[0]}));
            } else if (o == OpGroupNonUniformAny) {
                out.push_back(mk(OpINotEqual, {restype, result, acc, c_i[0]}));
            } else if (o == OpGroupNonUniformAll) {
                // (inactive lanes count as true: only the active lanes' predicates decide)
                const uint32_t not_lanes = nid();
                out.push_back(mk(OpBitwiseXor, {u32, not_lanes, lanes, c_all}));
                const uint32_t all = nid();
                out.push_back(mk(OpBitwiseOr, {u32, all, acc, not_lanes}));
                out.push_back(mk(OpIEqual, {restype, result, all, c_all}));
            } else {
                why = "unsupported subgroup operation";
                return false;
            }
            continue;
        }
        out.push_back(ii);
    }

    spv[3] = next;
    spv.resize(5);
    for (const Ins& ii : out) spv.insert(spv.end(), ii.begin(), ii.end());
    return true;
}

} // namespace d3d

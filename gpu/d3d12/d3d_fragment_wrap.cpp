// (longshot) Production port of gpu/d3d12/tools/fragment_compute_wrap.py.
//
// The Python tool is the reference implementation. Keep the two in step while the wrapper is
// under development; once the D3D12 compiler uses this port the Python copy is only a test aid.
#include "d3d_fragment_wrap.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace d3d {
namespace {

using Ins = std::vector<uint32_t>;
using Ids = std::set<uint32_t>;

// SPIR-V words. The Python tool uses the same numeric names; using literals keeps this file
// independent of the SPIR-V header revision Mesa ships with.
enum : uint16_t {
    OpUndef = 1,
    OpMemoryModel = 14,
    OpEntryPoint = 15,
    OpExecutionMode = 16,
    OpTypeVoid = 19,
    OpTypeBool = 20,
    OpTypeInt = 21,
    OpTypeFloat = 22,
    OpTypeVector = 23,
    OpTypeArray = 28,
    OpTypeRuntimeArray = 29,
    OpTypeStruct = 30,
    OpTypePointer = 32,
    OpTypeFunction = 33,
    OpTypeForwardPointer = 39,
    OpConstantTrue = 41,
    OpConstantFalse = 42,
    OpConstant = 43,
    OpFunction = 54,
    OpFunctionEnd = 56,
    OpFunctionCall = 57,
    OpVariable = 59,
    OpLoad = 61,
    OpStore = 62,
    OpAccessChain = 65,
    OpDecorate = 71,
    OpMemberDecorate = 72,
    OpCompositeConstruct = 80,
    OpCompositeExtract = 81,
    OpImageSampleImplicitLod = 87,
    OpImageSampleExplicitLod = 88,
    OpIAdd = 128,
    OpFSub = 131,
    OpIMul = 132,
    OpFUnordNotEqual = 183,
    OpSelect = 169,
    OpIEqual = 170,
    OpINotEqual = 171,
    OpShiftLeftLogical = 196,
    OpBitwiseOr = 197,
    OpBitwiseXor = 198,
    OpControlBarrier = 224,
    OpLabel = 248,
    OpReturn = 253,
    OpUnreachable = 255,
    OpGroupNonUniformBallot = 339,
    OpGroupNonUniformAll = 334,
    OpGroupNonUniformAny = 335,
    OpGroupNonUniformShuffle = 345,
    OpDemoteToHelperInvocation = 5380,
};
enum : uint32_t {
    DecBlock = 2,
    DecArrayStride = 6,
    DecBuiltIn = 11,
    DecLocation = 30,
    DecBinding = 33,
    DecDescriptorSet = 34,
    DecOffset = 35,
    StorageWorkgroup = 4,
    StorageInput = 1,
    StorageOutput = 3,
    StoragePrivate = 6,
    StorageFunction = 7,
    StorageStorageBuffer = 12,
    ExecGLCompute = 5,
    ExecLocalSize = 17,
    BuiltinFragCoord = 15,
    BuiltinWorkgroupId = 26,
    BuiltinLocalInvocationIndex = 29,
    BuiltinSubgroupLocalInvocationId = 41,
    ImageOperandGrad = 4,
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

} // namespace

bool wrap_fragment_compute(std::vector<uint32_t>& spv, std::string& why) {
    if (spv.size() < 5 || spv[0] != 0x07230203u) {
        why = "not a SPIR-V module";
        return false;
    }
    const std::vector<uint32_t> header(spv.begin(), spv.begin() + 5);
    const uint32_t minor = (header[1] >> 8) & 0xffu;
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
    uint32_t next = header[3];
    auto nid = [&]() { return next++; };

    const size_t entry_i = [&] {
        for (size_t i = 0; i < insts.size(); ++i)
            if (op_of(insts[i]) == OpEntryPoint) return i;
        return insts.size();
    }();
    if (entry_i == insts.size()) {
        why = "no fragment entry point";
        return false;
    }
    const Ins entry = insts[entry_i];
    if (entry.size() < 4 || entry[1] != 4) {
        why = "not a fragment entry point";
        return false;
    }
    const uint32_t frag_main = entry[2];
    std::vector<uint32_t> name;
    for (size_t j = 3; j < entry.size(); ++j) {
        name.push_back(entry[j]);
        if (!entry[j]) break;
    }
    if (name.empty() || name.back() != 0) {
        why = "fragment entry has no name";
        return false;
    }
    const std::vector<uint32_t> original_iface(entry.begin() + 3 + name.size(), entry.end());

    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_type;   // id -> (storage, pointee)
    for (const Ins& i : insts)
        if (op_of(i) == OpTypePointer && i.size() == 4)
            ptr_type[i[1]] = {i[2], i[3]};

    size_t first_fn = insts.size();
    for (size_t i = 0; i < insts.size(); ++i)
        if (op_of(insts[i]) == OpFunction) { first_fn = i; break; }
    if (first_fn == insts.size()) {
        why = "no fragment function";
        return false;
    }
    std::map<uint32_t, Ins> var_by_id;
    for (size_t i = 0; i < first_fn; ++i)
        if (op_of(insts[i]) == OpVariable && insts[i].size() >= 4)
            var_by_id[insts[i][2]] = insts[i];
    std::map<uint32_t, uint32_t> var_location, var_builtin;
    for (const Ins& i : insts) {
        if (op_of(i) == OpDecorate && i.size() >= 4) {
            if (i[2] == DecLocation) var_location[i[1]] = i[3];
            if (i[2] == DecBuiltIn) var_builtin[i[1]] = i[3];
        }
    }

    std::set<uint32_t> io_set;
    std::vector<uint32_t> inputs, outputs, io_list;
    for (uint32_t v : original_iface) {
        auto it = var_by_id.find(v);
        if (it == var_by_id.end() || it->second.size() < 4) continue;
        auto pt = ptr_type.find(it->second[1]);
        if (pt == ptr_type.end()) continue;
        if (pt->second.first != StorageInput && pt->second.first != StorageOutput) continue;
        io_set.insert(v);
        io_list.push_back(v);
        (pt->second.first == StorageInput ? inputs : outputs).push_back(v);
    }
    if (outputs.size() != 1) {
        why = "only one fragment output is supported";
        return false;
    }
    const uint32_t out_var = outputs[0];
    if (ptr_type[var_by_id[out_var][1]].second == 0) {
        why = "fragment output has no type";
        return false;
    }
    const uint32_t float_type = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeFloat && i.size() == 3 && i[2] == 32) return i[1];
        return 0u;
    }();
    const uint32_t uint = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeInt && i.size() == 4 && i[2] == 32 && i[3] == 0) return i[1];
        return 0u;
    }();
    bool new_uint = uint == 0;
    const uint32_t uint_id = new_uint ? nid() : uint;
    const uint32_t vec4 = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeVector && i.size() == 4 && i[2] == float_type && i[3] == 4) return i[1];
        return 0u;
    }();
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vec_types;
    for (const Ins& i : insts)
        if (op_of(i) == OpTypeVector && i.size() == 4) vec_types[i[1]] = {i[2], i[3]};
    if (!float_type || !vec4) {
        why = "fragment module has no float vec4";
        return false;
    }
    if (ptr_type[var_by_id[out_var][1]].second != vec4) {
        why = "only a vec4 fragment output is supported";
        return false;
    }

    struct InputPlan {
        uint32_t var;
        int kind;       // 0 attr, 1 FragCoord, 2 lane
        uint32_t slot;
    };
    std::vector<InputPlan> input_plan;
    for (uint32_t v : inputs) {
        const Ins& var = var_by_id[v];
        const auto pt = ptr_type[var[1]];
        const uint32_t ty = pt.second;
        const auto bi = var_builtin.find(v);
        const auto lo = var_location.find(v);
        if (bi != var_builtin.end() && bi->second == BuiltinFragCoord) {
            if (ty != vec4) { why = "FragCoord is not vec4"; return false; }
            input_plan.push_back({v, 1, 8});
        } else if (bi != var_builtin.end() &&
                   (bi->second == BuiltinLocalInvocationIndex || bi->second == BuiltinSubgroupLocalInvocationId)) {
            if (ty != uint_id) { why = "lane builtin is not uint"; return false; }
            input_plan.push_back({v, 2, 0});
        } else if (lo != var_location.end()) {
            if (ty != vec4) { why = "only vec4 fragment attributes are supported"; return false; }
            if (lo->second >= 8) { why = "fragment attribute location 8 or above is outside the compute record"; return false; }
            input_plan.push_back({v, 0, lo->second});
        } else {
            why = "unsupported fragment input";
            return false;
        }
    }

    // Function range and group operations.
    size_t fn_start = insts.size(), fn_end = 0;
    for (size_t i = 0; i < insts.size(); ++i)
        if (op_of(insts[i]) == OpFunction && insts[i].size() >= 3 && insts[i][2] == frag_main) {
            fn_start = i; break;
        }
    if (fn_start == insts.size()) { why = "fragment entry function is missing"; return false; }
    for (size_t i = fn_start; i < insts.size(); ++i)
        if (op_of(insts[i]) == OpFunctionEnd) { fn_end = i; break; }
    std::vector<size_t> group_ops, implicit_ops;
    const auto is_group_op = [](uint16_t o) {
        return (o >= OpGroupNonUniformAll && o <= 366) || o == 4431 || o == 5110 || o == 5111 || o == 5296;
    };
    for (size_t i = 0; i < insts.size(); i++)
        if (is_group_op(op_of(insts[i])) && (i < fn_start || i >= fn_end)) {
            why = "subgroup operation outside the fragment entry";
            return false;
        }
    for (size_t i = fn_start; i < fn_end; ++i) {
        const uint16_t o = op_of(insts[i]);
        if (o == OpGroupNonUniformBallot || o == OpGroupNonUniformShuffle || o == OpGroupNonUniformAll ||
            o == OpGroupNonUniformAny)
            group_ops.push_back(i);
        else if (is_group_op(o)) {
            why = "unsupported subgroup operation";
            return false;
        }
        if (op_of(insts[i]) == OpImageSampleImplicitLod) implicit_ops.push_back(i);
    }
    bool ballot = false, any_all = false, uint_shared = false, float_shared = false;
    std::set<uint32_t> shuffle_types;
    for (size_t i : group_ops) {
        const Ins& ins = insts[i];
        if (op_of(ins) == OpGroupNonUniformBallot) {
            ballot = true;
            if (vec_types[ins[1]] != std::make_pair(uint_id, uint32_t(4))) {
                why = "ballot result is not a vector of four uint";
                return false;
            }
        } else if (op_of(ins) == OpGroupNonUniformShuffle) {
            shuffle_types.insert(ins[1]);
        } else {
            any_all = true;
        }
    }
    for (uint32_t t : shuffle_types) {
        if (t == uint_id) uint_shared = true;
        else if (t == float_type) float_shared = true;
        else { why = "only uint and float shuffles are supported"; return false; }
    }
    if (ballot || any_all) uint_shared = true;

    const Ids type_ids = [&] {
        Ids s;
        for (const Ins& i : insts)
            if (op_of(i) >= OpTypeVoid && op_of(i) <= OpTypeForwardPointer) s.insert(i[1]);
        return s;
    }();
    auto value_type_of = [&](uint32_t value, size_t before) -> uint32_t {
        for (size_t k = before; k-- > 0;) {
            const Ins& i = insts[k];
            if (i.size() > 2 && i[2] == value && type_ids.count(i[1]) &&
                !(op_of(i) >= OpTypeVoid && op_of(i) <= OpTypeForwardPointer))
                return i[1];
        }
        return 0;
    };
    uint32_t coord_type = 0;
    for (size_t i : implicit_ops) {
        const Ins& ins = insts[i];
        if (ins.size() != 5) { why = "implicit sample with extra operands is unsupported"; return false; }
        const uint32_t t = value_type_of(ins[4], i);
        if (!t || !vec_types.count(t) || vec_types[t].first != float_type) {
            why = "implicit sample coordinate is not a float vector";
            return false;
        }
        if (!coord_type) coord_type = t;
        else if (coord_type != t) { why = "implicit samples use different coordinate types"; return false; }
    }

    std::vector<size_t> demote_ops;
    for (size_t i = fn_start; i < fn_end; ++i)
        if (op_of(insts[i]) == OpDemoteToHelperInvocation) demote_ops.push_back(i);
    const bool has_demote = !demote_ops.empty();
    const bool has_active_mask = ballot || any_all;
    const bool active_var_needed = has_active_mask || has_demote;
    const uint32_t bool_type = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeBool && i.size() == 2) return i[1];
        return 0u;
    }();
    const bool new_bool = active_var_needed && bool_type == 0;
    const uint32_t bool_id = active_var_needed ? (new_bool ? nid() : bool_type) : 0;
    uint32_t bool_true = 0, bool_false = 0;
    uint32_t discard_ptr = 0, discard_var = 0;
    uint32_t valid_rt = 0, valid_block = 0, valid_block_ptr = 0, valid_var = 0, uint_sb_ptr = 0;
    if (has_demote) {
        bool_true = nid(); bool_false = nid();
        discard_ptr = nid(); discard_var = nid();
        valid_rt = nid(); valid_block = nid(); valid_block_ptr = nid(); valid_var = nid();
        uint_sb_ptr = nid();
    }
    uint32_t active_ptr = 0, active_var = 0, float_zero = 0, active_local = 0, active_value = 0, valid_final = 0;
    if (active_var_needed) {
        active_ptr = nid(); active_var = nid(); float_zero = nid();
    }
    if (has_active_mask) active_local = nid();
    if (has_demote) {
        active_value = nid(); valid_final = nid();
    }

    const bool need_barrier = !group_ops.empty() || !implicit_ops.empty();
    const uint32_t uint_zero = nid();
    std::vector<uint32_t> uint_consts;
    uint_consts.reserve(32);
    uint_consts.push_back(uint_zero);
    for (int i = 1; i < 32; ++i) uint_consts.push_back(nid());
    const uint32_t uint_one = uint_consts[1];
    const uint32_t uint_32 = nid();
    const uint32_t uint_sem = need_barrier ? nid() : 0;
    const uint32_t lane_id = need_barrier ? nid() : 0;

    // Private pointer types for every fragment Input/Output pointer the shader accesses.
    std::map<uint32_t, uint32_t> priv_by_pointee, priv_map;
    for (const auto& [orig, scp] : ptr_type) {
        if (scp.first != StorageInput && scp.first != StorageOutput) continue;
        if (!priv_by_pointee.count(scp.second)) priv_by_pointee[scp.second] = nid();
        priv_map[orig] = priv_by_pointee[scp.second];
    }
    if (!priv_by_pointee.count(vec4)) { why = "fragment module has no private vec4 pointer"; return false; }
    if (std::any_of(input_plan.begin(), input_plan.end(), [&](const InputPlan& p) { return p.kind == 2; }) &&
        !priv_by_pointee.count(uint_id)) {
        why = "lane builtin has no private uint pointer";
        return false;
    }
    uint32_t uarr = 0, uarr_ptr = 0, uint_wg_ptr = 0, uint_shared_var = 0;
    uint32_t farr = 0, farr_ptr = 0, float_wg_ptr = 0, float_shared_var = 0;
    uint32_t coord_arr = 0, coord_arr_ptr = 0, coord_wg_ptr = 0, coord_shared_var = 0;
    if (uint_shared) { uarr = nid(); uarr_ptr = nid(); uint_wg_ptr = nid(); uint_shared_var = nid(); }
    if (float_shared) { farr = nid(); farr_ptr = nid(); float_wg_ptr = nid(); float_shared_var = nid(); }
    if (!implicit_ops.empty()) { coord_arr = nid(); coord_arr_ptr = nid(); coord_wg_ptr = nid(); coord_shared_var = nid(); }

    const uint32_t row8 = nid(), records_rt = nid(), records_block = nid(), records_block_ptr = nid();
    const uint32_t rtarr = nid(), block = nid(), block_ptr = nid();
    const uint32_t v4_sb_ptr = nid(), uint_in_ptr = nid();
    const uint32_t records_var = nid(), outputs_var = nid(), local_index = nid();
    const uint32_t uvec3 = nid(), uvec3_ptr = nid();
    const uint32_t group_id = nid(), group_val = nid(), group_x = nid(), group_base = nid(), record_idx = nid();
    const uint32_t compute_fn = nid(), entry_label = nid(), idx_val = nid(), call_result = nid();
    const uint32_t out_val = nid(), out_ptr = nid();
    uint32_t discarded_val = 0, valid_val = 0, valid_ptr = 0;
    if (has_demote) { discarded_val = nid(); valid_val = nid(); valid_ptr = nid(); }

    std::vector<Ins> new_types, new_annotations, new_globals;
    if (new_uint) new_types.push_back(mk(OpTypeInt, {uint_id, 32, 0}));
    if (new_bool) new_types.push_back(mk(OpTypeBool, {bool_id}));
    new_types.push_back(mk(OpTypeVector, {uvec3, uint_id, 3}));
    new_types.push_back(mk(OpTypePointer, {uvec3_ptr, StorageInput, uvec3}));
    if (active_var_needed) {
        new_types.push_back(mk(OpConstant, {float_type, float_zero, 0}));
        new_types.push_back(mk(OpTypePointer, {active_ptr, StoragePrivate, bool_id}));
    }
    for (uint32_t i = 0; i < 32; ++i)
        new_types.push_back(mk(OpConstant, {uint_id, uint_consts[i], i}));
    new_types.push_back(mk(OpConstant, {uint_id, uint_32, 32}));
    if (need_barrier) new_types.push_back(mk(OpConstant, {uint_id, uint_sem, 264}));
    if (has_demote) {
        new_types.push_back(mk(OpConstantTrue, {bool_id, bool_true}));
        new_types.push_back(mk(OpConstantFalse, {bool_id, bool_false}));
        new_types.push_back(mk(OpTypePointer, {discard_ptr, StoragePrivate, bool_id}));
        new_types.push_back(mk(OpTypeRuntimeArray, {valid_rt, uint_id}));
        new_types.push_back(mk(OpTypeStruct, {valid_block, valid_rt}));
        new_types.push_back(mk(OpTypePointer, {valid_block_ptr, StorageStorageBuffer, valid_block}));
        new_types.push_back(mk(OpTypePointer, {uint_sb_ptr, StorageStorageBuffer, uint_id}));
    }
    if (uint_shared)
        new_types.push_back(mk(OpTypeArray, {uarr, uint_id, uint_32}));
    if (uint_shared) {
        new_types.push_back(mk(OpTypePointer, {uarr_ptr, StorageWorkgroup, uarr}));
        new_types.push_back(mk(OpTypePointer, {uint_wg_ptr, StorageWorkgroup, uint_id}));
    }
    if (float_shared)
        new_types.push_back(mk(OpTypeArray, {farr, float_type, uint_32}));
    if (float_shared) {
        new_types.push_back(mk(OpTypePointer, {farr_ptr, StorageWorkgroup, farr}));
        new_types.push_back(mk(OpTypePointer, {float_wg_ptr, StorageWorkgroup, float_type}));
    }
    if (!implicit_ops.empty())
        new_types.push_back(mk(OpTypeArray, {coord_arr, coord_type, uint_32}));
    if (!implicit_ops.empty()) {
        new_types.push_back(mk(OpTypePointer, {coord_arr_ptr, StorageWorkgroup, coord_arr}));
        new_types.push_back(mk(OpTypePointer, {coord_wg_ptr, StorageWorkgroup, coord_type}));
    }
    new_types.push_back(mk(OpTypeArray, {row8, vec4, uint_consts[10]}));
    new_types.push_back(mk(OpTypeRuntimeArray, {records_rt, row8}));
    new_types.push_back(mk(OpTypeStruct, {records_block, records_rt}));
    new_types.push_back(mk(OpTypePointer, {records_block_ptr, StorageStorageBuffer, records_block}));
    new_types.push_back(mk(OpTypeRuntimeArray, {rtarr, vec4}));
    new_types.push_back(mk(OpTypeStruct, {block, rtarr}));
    new_types.push_back(mk(OpTypePointer, {block_ptr, StorageStorageBuffer, block}));
    new_types.push_back(mk(OpTypePointer, {v4_sb_ptr, StorageStorageBuffer, vec4}));
    new_types.push_back(mk(OpTypePointer, {uint_in_ptr, StorageInput, uint_id}));
    for (const auto& [pointee, priv] : priv_by_pointee)
        new_types.push_back(mk(OpTypePointer, {priv, StoragePrivate, pointee}));

    new_annotations.push_back(mk(OpDecorate, {row8, DecArrayStride, 16}));
    new_annotations.push_back(mk(OpDecorate, {records_rt, DecArrayStride, 160}));
    new_annotations.push_back(mk(OpDecorate, {records_block, DecBlock}));
    new_annotations.push_back(mk(OpMemberDecorate, {records_block, 0, DecOffset, 0}));
    new_annotations.push_back(mk(OpDecorate, {rtarr, DecArrayStride, 16}));
    new_annotations.push_back(mk(OpDecorate, {block, DecBlock}));
    new_annotations.push_back(mk(OpMemberDecorate, {block, 0, DecOffset, 0}));
    new_annotations.push_back(mk(OpDecorate, {records_var, DecDescriptorSet, 3}));
    new_annotations.push_back(mk(OpDecorate, {records_var, DecBinding, 0}));
    new_annotations.push_back(mk(OpDecorate, {outputs_var, DecDescriptorSet, 3}));
    new_annotations.push_back(mk(OpDecorate, {outputs_var, DecBinding, 1}));
    new_annotations.push_back(mk(OpDecorate, {local_index, DecBuiltIn, BuiltinLocalInvocationIndex}));
    new_annotations.push_back(mk(OpDecorate, {group_id, DecBuiltIn, BuiltinWorkgroupId}));
    if (has_demote) {
        new_annotations.push_back(mk(OpDecorate, {valid_rt, DecArrayStride, 4}));
        new_annotations.push_back(mk(OpDecorate, {valid_block, DecBlock}));
        new_annotations.push_back(mk(OpMemberDecorate, {valid_block, 0, DecOffset, 0}));
        new_annotations.push_back(mk(OpDecorate, {valid_var, DecDescriptorSet, 3}));
        new_annotations.push_back(mk(OpDecorate, {valid_var, DecBinding, 2}));
    }
    new_globals.push_back(mk(OpVariable, {records_block_ptr, records_var, StorageStorageBuffer}));
    new_globals.push_back(mk(OpVariable, {block_ptr, outputs_var, StorageStorageBuffer}));
    new_globals.push_back(mk(OpVariable, {uint_in_ptr, local_index, StorageInput}));
    new_globals.push_back(mk(OpVariable, {uvec3_ptr, group_id, StorageInput}));
    if (uint_shared) new_globals.push_back(mk(OpVariable, {uarr_ptr, uint_shared_var, StorageWorkgroup}));
    if (float_shared) new_globals.push_back(mk(OpVariable, {farr_ptr, float_shared_var, StorageWorkgroup}));
    if (!implicit_ops.empty())
        new_globals.push_back(mk(OpVariable, {coord_arr_ptr, coord_shared_var, StorageWorkgroup}));
    if (has_demote) {
        new_globals.push_back(mk(OpVariable, {discard_ptr, discard_var, StoragePrivate, bool_false}));
        new_globals.push_back(mk(OpVariable, {valid_block_ptr, valid_var, StorageStorageBuffer}));
    }
    if (active_var_needed) new_globals.push_back(mk(OpVariable, {active_ptr, active_var, StoragePrivate}));

    // Lane insertion after the entry block's function variables.
    size_t label_i = fn_end;
    for (size_t i = fn_start; i < fn_end; ++i)
        if (op_of(insts[i]) == OpLabel) { label_i = i; break; }
    size_t lane_insert = label_i + 1;
    while (lane_insert < fn_end && op_of(insts[lane_insert]) == OpVariable &&
           insts[lane_insert].size() > 3 && insts[lane_insert][3] == StorageFunction)
        ++lane_insert;

    auto make_mask = [&](std::vector<Ins>& out, uint32_t pred, bool invert) -> uint32_t {
        const uint32_t bit = nid(), sel = nid(), active_sel = nid(), slot = nid();
        out.push_back(mk(OpShiftLeftLogical, {uint_id, bit, uint_one, lane_id}));
        if (invert) out.push_back(mk(OpSelect, {uint_id, sel, pred, uint_zero, bit}));
        else out.push_back(mk(OpSelect, {uint_id, sel, pred, bit, uint_zero}));
        out.push_back(mk(OpSelect, {uint_id, active_sel, active_local, sel, uint_zero}));
        out.push_back(mk(OpAccessChain, {uint_wg_ptr, slot, uint_shared_var, lane_id}));
        out.push_back(mk(OpStore, {slot, active_sel}));
        out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
        uint32_t acc = 0;
        for (uint32_t i = 0; i < 32; ++i) {
            const uint32_t ptr = nid(), val = nid();
            out.push_back(mk(OpAccessChain, {uint_wg_ptr, ptr, uint_shared_var, uint_consts[i]}));
            out.push_back(mk(OpLoad, {uint_id, val, ptr}));
            if (!acc) acc = val;
            else {
                const uint32_t nxt = nid();
                out.push_back(mk(OpBitwiseOr, {uint_id, nxt, acc, val}));
                acc = nxt;
            }
        }
        out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
        return acc;
    };
    auto lower_ballot = [&](const Ins& ins) {
        std::vector<Ins> out;
        const uint32_t res_type = ins[1], res_id = ins[2];
        const uint32_t acc = make_mask(out, ins[4], false);
        out.push_back(mk(OpCompositeConstruct, {res_type, res_id, acc, uint_zero, uint_zero, uint_zero}));
        return out;
    };
    auto lower_any = [&](const Ins& ins) {
        std::vector<Ins> out;
        const uint32_t res_type = ins[1], res_id = ins[2];
        const uint32_t acc = make_mask(out, ins[4], false);
        out.push_back(mk(OpINotEqual, {res_type, res_id, acc, uint_zero}));
        return out;
    };
    auto lower_all = [&](const Ins& ins) {
        std::vector<Ins> out;
        const uint32_t res_type = ins[1], res_id = ins[2];
        const uint32_t acc = make_mask(out, ins[4], true);
        out.push_back(mk(OpIEqual, {res_type, res_id, acc, uint_zero}));
        return out;
    };
    auto lower_shuffle = [&](const Ins& ins) {
        std::vector<Ins> out;
        const uint32_t res_type = ins[1], res_id = ins[2], value = ins[4], index = ins[5];
        const uint32_t var = res_type == uint_id ? uint_shared_var : float_shared_var;
        const uint32_t elem_ptr = res_type == uint_id ? uint_wg_ptr : float_wg_ptr;
        const uint32_t ptr = nid(), src_ptr = nid();
        out.push_back(mk(OpAccessChain, {elem_ptr, ptr, var, lane_id}));
        out.push_back(mk(OpStore, {ptr, value}));
        out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
        out.push_back(mk(OpAccessChain, {elem_ptr, src_ptr, var, index}));
        out.push_back(mk(OpLoad, {res_type, res_id, src_ptr}));
        out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
        return out;
    };
    auto lower_implicit = [&](const Ins& ins) {
        std::vector<Ins> out;
        const uint32_t res_type = ins[1], res_id = ins[2], image = ins[3], coord = ins[4];
        const uint32_t nbx = nid(), nby = nid(), stp = nid(), xp = nid(), yp = nid();
        const uint32_t xv = nid(), yv = nid(), dx = nid(), dy = nid();
        out.push_back(mk(OpBitwiseXor, {uint_id, nbx, lane_id, uint_consts[1]}));
        out.push_back(mk(OpBitwiseXor, {uint_id, nby, lane_id, uint_consts[2]}));
        out.push_back(mk(OpAccessChain, {coord_wg_ptr, stp, coord_shared_var, lane_id}));
        out.push_back(mk(OpStore, {stp, coord}));
        out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
        out.push_back(mk(OpAccessChain, {coord_wg_ptr, xp, coord_shared_var, nbx}));
        out.push_back(mk(OpLoad, {coord_type, xv, xp}));
        out.push_back(mk(OpAccessChain, {coord_wg_ptr, yp, coord_shared_var, nby}));
        out.push_back(mk(OpLoad, {coord_type, yv, yp}));
        out.push_back(mk(OpFSub, {coord_type, dx, xv, coord}));
        out.push_back(mk(OpFSub, {coord_type, dy, yv, coord}));
        out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
        out.push_back(mk(OpImageSampleExplicitLod, {res_type, res_id, image, coord, ImageOperandGrad, dx, dy}));
        return out;
    };

    std::vector<Ins> lowered;
    for (size_t idx = 0; idx < insts.size(); ++idx) {
        if (need_barrier && idx == lane_insert)
            lowered.push_back(mk(OpLoad, {uint_id, lane_id, local_index}));
        if (has_active_mask && idx == lane_insert)
            lowered.push_back(mk(OpLoad, {bool_id, active_local, active_var}));
        const uint16_t o = op_of(insts[idx]);
        if (o == OpDemoteToHelperInvocation)
            lowered.push_back(mk(OpStore, {discard_var, bool_true}));
        else if (o == OpImageSampleImplicitLod) {
            auto seq = lower_implicit(insts[idx]);
            lowered.insert(lowered.end(), seq.begin(), seq.end());
        } else if (o == OpGroupNonUniformBallot) {
            auto seq = lower_ballot(insts[idx]);
            lowered.insert(lowered.end(), seq.begin(), seq.end());
        } else if (o == OpGroupNonUniformAny) {
            auto seq = lower_any(insts[idx]);
            lowered.insert(lowered.end(), seq.begin(), seq.end());
        } else if (o == OpGroupNonUniformAll) {
            auto seq = lower_all(insts[idx]);
            lowered.insert(lowered.end(), seq.begin(), seq.end());
        } else if (o == OpGroupNonUniformShuffle) {
            auto seq = lower_shuffle(insts[idx]);
            lowered.insert(lowered.end(), seq.begin(), seq.end());
        } else {
            lowered.push_back(insts[idx]);
        }
    }

    std::vector<Ins> new_insts;
    for (const Ins& original : lowered) {
        Ins ins = original;
        const uint16_t o = op_of(ins);
        if (o == OpEntryPoint || o == OpExecutionMode) continue;
        if ((o == OpDecorate || o == OpMemberDecorate) && ins.size() > 1 && io_set.count(ins[1])) continue;
        if (o == OpAccessChain && ins.size() > 1 && priv_map.count(ins[1])) ins[1] = priv_map[ins[1]];
        if (o == OpVariable && ins.size() > 3 && io_set.count(ins[2])) {
            ins[1] = priv_map[ins[1]];
            ins[3] = StoragePrivate;
        }
        new_insts.push_back(std::move(ins));
    }
    const size_t first_fn_i = [&] {
        for (size_t i = 0; i < new_insts.size(); ++i)
            if (op_of(new_insts[i]) == OpFunction) return i;
        return new_insts.size();
    }();
    if (first_fn_i == new_insts.size()) { why = "wrapper lost the functions"; return false; }

    std::vector<uint32_t> new_iface;
    if (minor < 4) {
        new_iface.push_back(local_index);
        new_iface.push_back(group_id);
    } else {
        std::set<uint32_t> seen;
        auto add = [&](uint32_t v) {
            if (seen.insert(v).second) new_iface.push_back(v);
        };
        add(local_index);
        add(group_id);
        for (uint32_t v : original_iface) add(v);
        add(records_var); add(outputs_var);
        if (uint_shared) add(uint_shared_var);
        if (float_shared) add(float_shared_var);
        if (!implicit_ops.empty()) add(coord_shared_var);
        if (has_demote) { add(discard_var); add(valid_var); }
        if (active_var_needed) add(active_var);
    }
    std::vector<uint32_t> entry_args;
    entry_args.push_back(ExecGLCompute);
    entry_args.push_back(compute_fn);
    entry_args.insert(entry_args.end(), name.begin(), name.end());
    entry_args.insert(entry_args.end(), new_iface.begin(), new_iface.end());
    const Ins new_entry = mkv(OpEntryPoint, entry_args);
    const Ins new_mode = mk(OpExecutionMode, {compute_fn, ExecLocalSize, 32, 1, 1});

    std::vector<Ins> other, type_consts, global_vars;
    for (size_t i = 0; i < first_fn_i; ++i) {
        const uint16_t o = op_of(new_insts[i]);
        if (o == OpUndef || (o >= OpTypeVoid && o <= 53)) type_consts.push_back(new_insts[i]);
        else if (o == OpVariable) global_vars.push_back(new_insts[i]);
        else other.push_back(new_insts[i]);
    }
    size_t mem_model = other.size();
    for (size_t i = 0; i < other.size(); ++i)
        if (op_of(other[i]) == OpMemoryModel) { mem_model = i; break; }
    if (mem_model == other.size()) { why = "fragment module has no memory model"; return false; }

    std::vector<Ins> out;
    out.insert(out.end(), other.begin(), other.begin() + mem_model + 1);
    out.push_back(new_entry);
    out.push_back(new_mode);
    out.insert(out.end(), other.begin() + mem_model + 1, other.end());
    out.insert(out.end(), new_annotations.begin(), new_annotations.end());
    out.insert(out.end(), type_consts.begin(), type_consts.end());
    out.insert(out.end(), new_types.begin(), new_types.end());
    out.insert(out.end(), new_globals.begin(), new_globals.end());
    out.insert(out.end(), global_vars.begin(), global_vars.end());
    out.insert(out.end(), new_insts.begin() + first_fn_i, new_insts.end());

    // New compute entry.
    const uint32_t void_type = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeVoid && i.size() == 2) return i[1];
        return 0u;
    }();
    const uint32_t frag_fn_type = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpFunction && i.size() >= 5 && i[2] == frag_main) return i[4];
        return 0u;
    }();
    if (!void_type || !frag_fn_type) { why = "cannot find the fragment function type"; return false; }
    out.push_back(mk(OpFunction, {void_type, compute_fn, 0, frag_fn_type}));
    out.push_back(mk(OpLabel, {entry_label}));
    out.push_back(mk(OpLoad, {uint_id, idx_val, local_index}));
    out.push_back(mk(OpLoad, {uvec3, group_val, group_id}));
    out.push_back(mk(OpCompositeExtract, {uint_id, group_x, group_val, 0}));
    out.push_back(mk(OpIMul, {uint_id, group_base, group_x, uint_32}));
    out.push_back(mk(OpIAdd, {uint_id, record_idx, group_base, idx_val}));
    for (const InputPlan& p : input_plan) {
        if (p.kind == 2) {
            out.push_back(mk(OpStore, {p.var, idx_val}));
        } else {
            const uint32_t ptr = nid(), val = nid();
            out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[p.slot]}));
            out.push_back(mk(OpLoad, {vec4, val, ptr}));
            out.push_back(mk(OpStore, {p.var, val}));
        }
    }
    if (active_var_needed) {
        const uint32_t ptr = nid(), vec = nid(), comp = nid(), active = nid();
        out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[9]}));
        out.push_back(mk(OpLoad, {vec4, vec, ptr}));
        out.push_back(mk(OpCompositeExtract, {float_type, comp, vec, 0}));
        out.push_back(mk(OpFUnordNotEqual, {bool_id, active, comp, float_zero}));
        out.push_back(mk(OpStore, {active_var, active}));
    }
    out.push_back(mk(OpFunctionCall, {void_type, call_result, frag_main}));
    out.push_back(mk(OpLoad, {vec4, out_val, out_var}));
    out.push_back(mk(OpAccessChain, {v4_sb_ptr, out_ptr, outputs_var, uint_zero, record_idx}));
    out.push_back(mk(OpStore, {out_ptr, out_val}));
    if (has_demote) {
        out.push_back(mk(OpLoad, {bool_id, discarded_val, discard_var}));
        out.push_back(mk(OpLoad, {bool_id, active_value, active_var}));
        out.push_back(mk(OpSelect, {uint_id, valid_val, active_value, uint_one, uint_zero}));
        out.push_back(mk(OpSelect, {uint_id, valid_final, discarded_val, uint_zero, valid_val}));
        out.push_back(mk(OpAccessChain, {uint_sb_ptr, valid_ptr, valid_var, uint_zero, record_idx}));
        out.push_back(mk(OpStore, {valid_ptr, valid_final}));
    }
    out.push_back(mk(OpReturn, {}));
    out.push_back(mk(OpFunctionEnd, {}));

    std::vector<uint32_t> result;
    result.reserve(5 + 64);
    result.insert(result.end(), header.begin(), header.end());
    result[3] = next;
    for (const Ins& i : out) result.insert(result.end(), i.begin(), i.end());
    spv = std::move(result);
    return true;
}

uint32_t bind_fragment_buffers(std::vector<uint32_t>& spv, uint32_t uav_base) {
    std::set<uint32_t> targets;
    std::map<uint32_t, std::vector<size_t>> set_positions, binding_positions;
    for (size_t at = 5; at < spv.size();) {
        const uint32_t wc = spv[at] >> 16;
        if (!wc || at + wc > spv.size()) break;
        const uint32_t op = spv[at] & 0xffffu;
        if (op == OpDecorate && wc >= 4) {
            const uint32_t target = spv[at + 1], decoration = spv[at + 2];
            if (decoration == DecDescriptorSet && spv[at + 3] == 3) {
                targets.insert(target);
                set_positions[target].push_back(at + 3);
            } else if (decoration == DecBinding) {
                binding_positions[target].push_back(at + 3);
            }
        }
        at += wc;
    }
    uint32_t moved = 0;
    for (uint32_t target : targets) {
        auto set = set_positions.find(target);
        if (set == set_positions.end() || binding_positions.find(target) == binding_positions.end()) continue;
        for (size_t pos : set->second) spv[pos] = 2;   // kClassSpace[kUav]
        for (size_t pos : binding_positions[target]) spv[pos] += uav_base;
        ++moved;
    }
    return moved;
}

} // namespace d3d

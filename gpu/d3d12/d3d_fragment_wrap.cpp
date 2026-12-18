// (longshot) Production port of gpu/d3d12/tools/fragment_compute_wrap.py.
//
// The Python tool is the reference implementation. Keep the two in step while the wrapper is
// under development; once the D3D12 compiler uses this port the Python copy is only a test aid.
#include "d3d_fragment_wrap.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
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
    OpTypeImage = 25,
    OpTypeSampledImage = 27,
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
    OpVectorShuffle = 79,
    OpCompositeConstruct = 80,
    OpCompositeExtract = 81,
    OpImageSampleImplicitLod = 87,
    OpImageSampleExplicitLod = 88,
    OpImageSampleDrefImplicitLod = 89,
    OpImageSampleDrefExplicitLod = 90,
    OpIAdd = 128,
    OpFSub = 131,
    OpIMul = 132,
    OpFUnordNotEqual = 183,
    OpUMod = 137,
    OpSelect = 169,
    OpIEqual = 170,
    OpINotEqual = 171,
    OpShiftLeftLogical = 196,
    OpBitwiseOr = 197,
    OpBitwiseXor = 198,
    OpControlBarrier = 224,
    OpPhi = 245,
    OpLoopMerge = 246,
    OpSelectionMerge = 247,
    OpLabel = 248,
    OpBranch = 249,
    OpBranchConditional = 250,
    OpSwitch = 251,
    OpKill = 252,
    OpReturn = 253,
    OpReturnValue = 254,
    OpUnreachable = 255,
    OpTerminateInvocation = 4416,
    OpGroupNonUniformBallot = 339,
    OpGroupNonUniformAll = 334,
    OpGroupNonUniformAny = 335,
    OpGroupNonUniformBallotFindLSB = 343,
    OpGroupNonUniformBroadcast = 337,
    OpGroupNonUniformShuffle = 345,
    OpGroupNonUniformShuffleXor = 346,
    OpGroupNonUniformRotateKHR = 4421,
    OpGroupNonUniformQuadAllKHR = 6028,
    OpGroupNonUniformQuadAnyKHR = 6029,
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
    BuiltinFrontFacing = 17,
    BuiltinWorkgroupId = 26,
    BuiltinLocalInvocationIndex = 29,
    BuiltinSubgroupSize = 36,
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

/// A group operation lowered to workgroup memory and a barrier is safe only when every lane
/// of the guest warp reaches it. The entry runs for every lane; another block does only when
/// it is not in a loop and every path from the entry to an exit of the fragment goes through
/// it. (All lanes then reach the block once: loops before it may diverge in their trip counts
/// but a barrier there waits for every lane, and a block no path skips is reached by all.)
bool group_ops_converge(const std::vector<Ins>& insts, size_t fn_start, size_t fn_end,
                        const std::vector<size_t>& group_ops, std::string& why) {
    struct Label {
        size_t at;
        uint32_t id;
    };
    struct Block {
        size_t start = 0, end = 0;
        uint32_t label = 0;
        std::vector<size_t> succ;
        size_t loop_merge = SIZE_MAX, loop_cont = SIZE_MAX;
        bool exit = false;
    };
    std::vector<Label> labels;
    for (size_t i = fn_start; i < fn_end; ++i)
        if (op_of(insts[i]) == OpLabel && insts[i].size() >= 2) labels.push_back({i, insts[i][1]});
    if (labels.empty()) {
        why = "group operation in a fragment without blocks";
        return false;
    }
    std::map<uint32_t, size_t> label_block;
    for (size_t k = 0; k < labels.size(); ++k) label_block[labels[k].id] = k;
    std::vector<Block> blocks;
    blocks.reserve(labels.size());
    for (size_t k = 0; k < labels.size(); ++k) {
        Block b;
        b.start = labels[k].at;
        b.end = k + 1 < labels.size() ? labels[k + 1].at - 1 : fn_end - 1;
        b.label = labels[k].id;
        if (b.end < b.start) {
            why = "malformed fragment block";
            return false;
        }
        for (size_t i = b.start + 1; i <= b.end; ++i) {
            const Ins& ins = insts[i];
            if (op_of(ins) == OpLoopMerge && ins.size() >= 3) {
                const auto mi = label_block.find(ins[1]);
                const auto ci = label_block.find(ins[2]);
                if (mi == label_block.end() || ci == label_block.end()) {
                    why = "unresolved loop merge target in a fragment with group operations";
                    return false;
                }
                b.loop_merge = mi->second;
                b.loop_cont = ci->second;
            }
        }
        const Ins& term = insts[b.end];
        const uint16_t o = op_of(term);
        const auto add = [&](uint32_t id) -> bool {
            const auto it = label_block.find(id);
            if (it == label_block.end()) return false;
            b.succ.push_back(it->second);
            return true;
        };
        if (o == OpBranch) {
            if (term.size() < 2 || !add(term[1])) {
                why = "unresolved branch target in a fragment with group operations";
                return false;
            }
        } else if (o == OpBranchConditional) {
            if (term.size() < 4 || !add(term[2]) || !add(term[3])) {
                why = "unresolved branch target in a fragment with group operations";
                return false;
            }
        } else if (o == OpSwitch) {
            if (term.size() < 3 || !add(term[2])) {
                why = "unresolved switch target in a fragment with group operations";
                return false;
            }
            // (the operands after the default are literal/target pairs; a literal can look
            // like a label id, so a word that names a block is taken as an edge: extra edges
            // only make the convergence test more conservative)
            for (size_t j = 3; j < term.size(); ++j)
                if (label_block.count(term[j])) b.succ.push_back(label_block[term[j]]);
        } else if (o == OpReturn || o == OpReturnValue || o == OpKill || o == OpUnreachable ||
                   o == OpTerminateInvocation) {
            b.exit = true;
        } else {
            why = "fragment block with group operations does not end in a terminator this gate knows";
            return false;
        }
        blocks.push_back(std::move(b));
    }
    std::vector<size_t> exits;
    for (size_t k = 0; k < blocks.size(); ++k)
        if (blocks[k].exit) exits.push_back(k);
    if (exits.empty()) {
        why = "group operations in a fragment with no exit";
        return false;
    }
    const auto reach = [&](size_t from, size_t banned) {
        std::vector<char> seen(blocks.size(), 0);
        std::vector<size_t> stack{from};
        while (!stack.empty()) {
            const size_t u = stack.back();
            stack.pop_back();
            if (seen[u] || u == banned) continue;
            seen[u] = 1;
            for (size_t v : blocks[u].succ)
                if (!seen[v] && v != banned) stack.push_back(v);
        }
        return seen;
    };
    const size_t entry = 0;
    const auto has_cycle = [&](size_t bi) {
        for (size_t s : blocks[bi].succ)
            if (s == bi) return true;
        std::vector<char> seen(blocks.size(), 0);
        std::vector<size_t> stack;
        for (size_t s : blocks[bi].succ)
            if (s != bi) stack.push_back(s);
        while (!stack.empty()) {
            const size_t u = stack.back();
            stack.pop_back();
            if (u == bi) return true;
            if (seen[u]) continue;
            seen[u] = 1;
            for (size_t v : blocks[u].succ)
                if (!seen[v]) stack.push_back(v);
        }
        return false;
    };
    std::vector<char> in_cycle(blocks.size(), 0);
    for (size_t b = 0; b < blocks.size(); ++b) in_cycle[b] = has_cycle(b) ? 1 : 0;
    const auto reach_from_entry = reach(entry, blocks.size());
    std::vector<char> can_exit(blocks.size(), 0);
    for (size_t b = 0; b < blocks.size(); ++b) {
        if (!reach_from_entry[b]) continue;
        const auto rb = reach(b, blocks.size());
        for (size_t e : exits)
            if (rb[e]) {
                can_exit[b] = 1;
                break;
            }
    }

    // Precompute reachability and postdominance for reachable blocks.
    std::vector<std::vector<char>> reach_all(blocks.size());
    std::vector<std::vector<char>> postdom(blocks.size(), std::vector<char>(blocks.size(), 0));
    for (size_t x = 0; x < blocks.size(); ++x) {
        if (!reach_from_entry[x]) continue;
        reach_all[x] = reach(x, blocks.size());
        for (size_t y = 0; y < blocks.size(); ++y) {
            if (!reach_from_entry[y]) continue;
            const auto without = reach(x, y);
            bool pd = true;
            for (size_t e : exits)
                if (without[e]) {
                    pd = false;
                    break;
                }
            postdom[x][y] = pd ? 1 : 0;
        }
    }

    // Natural loops for reachable loop headers.
    struct NaturalLoop {
        size_t header = 0;
        size_t merge = 0;
        std::vector<size_t> nodes;
        std::vector<char> in_loop;
    };
    std::vector<NaturalLoop> loops;
    std::vector<char> in_any_natural_loop(blocks.size(), 0);
    for (size_t h = 0; h < blocks.size(); ++h) {
        if (!reach_from_entry[h] || !can_exit[h] || blocks[h].loop_merge >= blocks.size()) continue;
        const auto no_h = reach(entry, h);
        NaturalLoop nl;
        nl.header = h;
        nl.merge = blocks[h].loop_merge;
        nl.in_loop.assign(blocks.size(), 0);
        for (size_t b = 0; b < blocks.size(); ++b) {
            if (!reach_from_entry[b] || no_h[b]) continue;
            if (b == h || reach_all[b][h]) {
                nl.nodes.push_back(b);
                nl.in_loop[b] = 1;
                in_any_natural_loop[b] = 1;
            }
        }
        loops.push_back(std::move(nl));
    }

    const auto is_const_op = [](uint16_t o) {
        return o == OpUndef || o == OpConstantTrue || o == OpConstantFalse || o == OpConstant || o == 44 || o == 46;
    };
    std::set<uint32_t> const_ids, init_const_ids;
    for (size_t k = 0; k < insts.size(); ++k) {
        const uint16_t o = op_of(insts[k]);
        if (is_const_op(o) && insts[k].size() >= 3) {
            const_ids.insert(insts[k][2]);
            if (o != OpUndef) init_const_ids.insert(insts[k][2]);
        }
    }

    // Candidate constant-initialized StoragePrivate scalar variables used solely via direct OpLoad/OpStore in frag_main.
    size_t first_fn_at = insts.size();
    for (size_t k = 0; k < insts.size(); ++k) {
        if (op_of(insts[k]) == OpFunction) {
            first_fn_at = k;
            break;
        }
    }
    std::set<uint32_t> candidate_priv;
    for (size_t k = 0; k < first_fn_at; ++k) {
        const Ins& ins = insts[k];
        if (op_of(ins) == OpVariable && ins.size() >= 5 && ins[3] == StoragePrivate && init_const_ids.count(ins[4]))
            candidate_priv.insert(ins[2]);
    }
    std::map<uint32_t, std::vector<std::pair<size_t, uint32_t>>> priv_stores;
    std::vector<size_t> block_of_inst(insts.size(), blocks.size());
    for (size_t b = 0; b < blocks.size(); ++b) {
        for (size_t k = blocks[b].start + 1; k <= blocks[b].end; ++k) block_of_inst[k] = b;
    }
    for (size_t k = first_fn_at; k < insts.size(); ++k) {
        const Ins& ins = insts[k];
        const uint16_t o = op_of(ins);
        const bool in_frag = k >= fn_start && k < fn_end;
        if (!in_frag) {
            for (size_t j = 1; j < ins.size(); ++j) candidate_priv.erase(ins[j]);
            continue;
        }
        if (o == OpLoad && ins.size() >= 4 && candidate_priv.count(ins[3])) {
            for (size_t j = 1; j < ins.size(); ++j)
                if (j != 3) candidate_priv.erase(ins[j]);
        } else if (o == OpStore && ins.size() >= 3 && candidate_priv.count(ins[1])) {
            const size_t sb = block_of_inst[k];
            if (sb < blocks.size()) priv_stores[ins[1]].push_back({sb, ins[2]});
            for (size_t j = 2; j < ins.size(); ++j) candidate_priv.erase(ins[j]);
        } else {
            for (size_t j = 1; j < ins.size(); ++j) candidate_priv.erase(ins[j]);
        }
    }

    const auto is_tracked_value_op = [](uint16_t o) {
        return o == OpUndef || o == OpConstantTrue || o == OpConstantFalse || o == OpConstant || o == 44 || o == 46 ||
               o == OpPhi || o == OpGroupNonUniformAll || o == OpGroupNonUniformAny ||
               o == OpGroupNonUniformBroadcast || o == 338 || o == OpGroupNonUniformBallot ||
               o == OpCompositeExtract || o == OpVectorShuffle || o == OpCompositeConstruct || o == 83 ||
               (o >= 109 && o <= 115) || o == 124 || o == 126 || o == OpIAdd || o == 130 || o == OpIMul ||
               (o >= 164 && o <= 179) || (o >= 194 && o <= 203);
    };
    std::map<uint32_t, size_t> def_of;
    std::map<uint32_t, size_t> def_block;
    for (size_t k = 0; k < insts.size(); ++k) {
        const uint16_t o = op_of(insts[k]);
        if (is_const_op(o) && insts[k].size() >= 3) def_of[insts[k][2]] = k;
    }
    for (size_t b = 0; b < blocks.size(); ++b) {
        for (size_t k = blocks[b].start + 1; k <= blocks[b].end; ++k) {
            const Ins& ins = insts[k];
            const uint16_t o = op_of(ins);
            if (ins.size() >= 3 && (is_tracked_value_op(o) || (o == OpLoad && ins.size() >= 4 && candidate_priv.count(ins[3])))) {
                def_of[ins[2]] = k;
                def_block[ins[2]] = b;
            }
        }
    }

    // Coupled greatest-fixed-point analysis: block_uni, loop_uni, priv_uni, val_uni.
    std::vector<char> block_uni(blocks.size(), 0);
    for (size_t b = 0; b < blocks.size(); ++b)
        if (reach_from_entry[b] && can_exit[b]) block_uni[b] = 1;
    std::vector<char> loop_uni(loops.size(), 1);
    std::map<uint32_t, bool> priv_uni, val_uni;
    for (uint32_t pv : candidate_priv) priv_uni[pv] = true;
    for (const auto& [id, _] : def_of) val_uni[id] = true;

    const auto is_val_uni = [&](uint32_t id) -> bool {
        const auto it = val_uni.find(id);
        return it != val_uni.end() && it->second;
    };

    bool changed = true;
    while (changed) {
        changed = false;
        // 1. Private scalar uniformity.
        for (uint32_t pv : candidate_priv) {
            if (!priv_uni[pv]) continue;
            for (const auto& [sb, sval] : priv_stores[pv]) {
                if (reach_from_entry[sb] && (!block_uni[sb] || !is_val_uni(sval))) {
                    priv_uni[pv] = false;
                    changed = true;
                    break;
                }
            }
        }
        // 2. Value uniformity.
        for (const auto& [id, di] : def_of) {
            if (!val_uni[id]) continue;
            const Ins& ins = insts[di];
            const uint16_t o = op_of(ins);
            bool ok = true;
            if (is_const_op(o)) {
                ok = true;
            } else if (o == OpLoad) {
                const auto bi = def_block.find(id);
                ok = bi != def_block.end() && block_uni[bi->second] && ins.size() >= 4 && priv_uni[ins[3]];
            } else if (o == OpGroupNonUniformAll || o == OpGroupNonUniformAny || o == OpGroupNonUniformBallot || o == 338) {
                const auto bi = def_block.find(id);
                ok = bi != def_block.end() && block_uni[bi->second];
            } else if (o == OpGroupNonUniformBroadcast) {
                const auto bi = def_block.find(id);
                ok = bi != def_block.end() && block_uni[bi->second] && ins.size() >= 6 && is_val_uni(ins[5]);
            } else if (o == OpPhi) {
                const auto bi = def_block.find(id);
                ok = bi != def_block.end() && block_uni[bi->second];
                for (size_t k = 3; ok && k + 1 < ins.size(); k += 2) {
                    const auto pi = label_block.find(ins[k + 1]);
                    if (pi == label_block.end()) {
                        ok = false;
                        break;
                    }
                    const size_t pred = pi->second;
                    if (reach_from_entry[pred]) ok = block_uni[pred] && is_val_uni(ins[k]);
                }
            } else if (o == OpCompositeExtract) {
                ok = ins.size() >= 4 && is_val_uni(ins[3]);
            } else if (o == OpVectorShuffle) {
                ok = ins.size() >= 5 && is_val_uni(ins[3]) && is_val_uni(ins[4]);
            } else {
                ok = ins.size() >= 4;
                for (size_t k = 3; ok && k < ins.size(); ++k) ok = is_val_uni(ins[k]);
            }
            if (!ok) {
                val_uni[id] = false;
                changed = true;
            }
        }
        // 3. Natural loop trip uniformity.
        for (size_t li = 0; li < loops.size(); ++li) {
            if (!loop_uni[li]) continue;
            const NaturalLoop& L = loops[li];
            if (!block_uni[L.header]) {
                loop_uni[li] = 0;
            } else {
                for (size_t x : L.nodes) {
                    const Ins& term = insts[blocks[x].end];
                    const uint16_t o = op_of(term);
                    if (o != OpBranchConditional && o != OpSwitch) continue;
                    const bool cond_uni = o == OpBranchConditional && term.size() >= 4 && is_val_uni(term[1]);
                    if (cond_uni) continue;
                    bool any_early_exit = false, any_can_cont = false;
                    for (size_t s : blocks[x].succ) {
                        const auto rs_no_h = reach(s, L.header);
                        bool early = rs_no_h[L.merge];
                        for (size_t e : exits)
                            if (rs_no_h[e]) {
                                early = true;
                                break;
                            }
                        if (early) any_early_exit = true;
                        if (reach_all[s][L.header]) any_can_cont = true;
                    }
                    if (any_early_exit && any_can_cont) {
                        loop_uni[li] = 0;
                        break;
                    }
                }
            }
            if (!loop_uni[li]) {
                changed = true;
                for (size_t b : L.nodes)
                    if (block_uni[b]) block_uni[b] = 0;
            }
        }
        // 4. Control dependence on non-uniform branches.
        for (size_t x = 0; x < blocks.size(); ++x) {
            if (!reach_from_entry[x]) continue;
            const Ins& term = insts[blocks[x].end];
            const uint16_t o = op_of(term);
            if (o != OpBranchConditional && o != OpSwitch) continue;
            const bool cond_uni = o == OpBranchConditional && term.size() >= 4 && is_val_uni(term[1]);
            if (cond_uni) continue;
            for (size_t y = 0; y < blocks.size(); ++y) {
                if (y == x || !reach_from_entry[y] || !block_uni[y] || postdom[x][y]) continue;
                bool cd = false;
                for (size_t s : blocks[x].succ)
                    if (postdom[s][y]) {
                        cd = true;
                        break;
                    }
                if (cd) {
                    block_uni[y] = 0;
                    changed = true;
                }
            }
        }
    }

    for (size_t gi : group_ops) {
        size_t bi = blocks.size();
        for (size_t k = 0; k < blocks.size(); ++k)
            if (gi >= blocks[k].start && gi <= blocks[k].end) {
                bi = k;
                break;
            }
        if (bi == blocks.size()) {
            why = "group operation outside the fragment's blocks";
            return false;
        }
        if (!reach_from_entry[bi]) {
            why = "subgroup operation in unreachable code";
            return false;
        }
        if (!can_exit[bi]) {
            why = "subgroup operation in block that cannot exit";
            return false;
        }
        if (in_cycle[bi] && !in_any_natural_loop[bi]) {
            why = "subgroup operation inside an irreducible loop";
            return false;
        }
        if (!block_uni[bi]) {
            why = in_cycle[bi] ? "subgroup operation inside a non-uniform loop (block " + std::to_string(bi) + ")"
                                : "subgroup operation that not every lane reaches (block " + std::to_string(bi) + ")";
            return false;
        }
    }
    return true;
}

} // namespace

bool wrap_fragment_compute(std::vector<uint32_t>& spv, std::string& why, bool allow_divergent) {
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
    const uint32_t bool_found = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeBool && i.size() == 2) return i[1];
        return 0u;
    }();
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vec_types;
    for (const Ins& i : insts)
        if (op_of(i) == OpTypeVector && i.size() == 4) vec_types[i[1]] = {i[2], i[3]};
    // (the gradient type of an implicit sample has one fewer component than its coordinate when
    // the image is arrayed: the layer index has no derivative)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> image_types;   // id -> (dim, arrayed)
    std::map<uint32_t, uint32_t> sampled_image_types;               // id -> image type
    for (const Ins& i : insts) {
        if (op_of(i) == OpTypeImage && i.size() >= 8) image_types[i[1]] = {i[3], i[5]};
        if (op_of(i) == OpTypeSampledImage && i.size() >= 3) sampled_image_types[i[1]] = i[2];
    }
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
    // The fragment's SPIR-V input locations are the game's attribute locations: sparse, and not the
    // semantic indices the stream-output capture writes. Capture writes TEXCOORD0, 1, ... in order;
    // pack the location inputs in the same order, so record slot k is TEXCOORD k.
    std::map<uint32_t, uint32_t> attr_rank;
    {
        std::vector<std::pair<uint32_t, uint32_t>> attrs;   // (location, variable)
        for (uint32_t v : inputs) {
            const auto bi = var_builtin.find(v);
            if (bi != var_builtin.end() &&
                (bi->second == BuiltinFragCoord || bi->second == BuiltinFrontFacing ||
                 bi->second == BuiltinLocalInvocationIndex || bi->second == BuiltinSubgroupLocalInvocationId))
                continue;
            const auto lo = var_location.find(v);
            if (lo != var_location.end()) attrs.push_back({lo->second, v});
        }
        std::sort(attrs.begin(), attrs.end());
        for (uint32_t i = 0; i < (uint32_t)attrs.size(); i++) attr_rank[attrs[i].second] = i;
    }
    for (uint32_t v : inputs) {
        const Ins& var = var_by_id[v];
        const auto pt = ptr_type[var[1]];
        const uint32_t ty = pt.second;
        const auto bi = var_builtin.find(v);
        const auto lo = var_location.find(v);
        if (bi != var_builtin.end() && bi->second == BuiltinFragCoord) {
            if (ty != vec4) { why = "FragCoord is not vec4"; return false; }
            input_plan.push_back({v, 1, 18});
        } else if (bi != var_builtin.end() && bi->second == BuiltinFrontFacing) {
            if (ty != bool_found || !bool_found) { why = "FrontFacing is not bool"; return false; }
            input_plan.push_back({v, 3, 19});
        } else if (bi != var_builtin.end() &&
                   (bi->second == BuiltinLocalInvocationIndex || bi->second == BuiltinSubgroupLocalInvocationId)) {
            if (ty != uint_id) { why = "lane builtin is not uint"; return false; }
            input_plan.push_back({v, 2, 0});
        } else if (lo != var_location.end()) {
            if (ty != vec4) { why = "only vec4 fragment attributes are supported"; return false; }
            const auto rank = attr_rank.find(v);
            if (rank == attr_rank.end()) { why = "fragment attribute has no packed slot"; return false; }
            if (rank->second >= 18) {
                why = "fragment attribute location " + std::to_string(lo->second) + " is outside the compute record";
                return false;
            }
            input_plan.push_back({v, 0, rank->second});
        } else {
            why = "unsupported fragment input";
            if (bi != var_builtin.end()) why += " (builtin " + std::to_string(bi->second) + ")";
            else if (lo != var_location.end()) why += " (location " + std::to_string(lo->second) + ")";
            else why += " (no location or builtin)";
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
    const bool allow_divergent_group = allow_divergent || std::getenv("RX_D3D12_ALLOW_DIVERGENT_GROUP") != nullptr;
    for (size_t i = fn_start; i < fn_end; ++i) {
        const uint16_t o = op_of(insts[i]);
        if (o == OpGroupNonUniformBallot || o == OpGroupNonUniformShuffle || o == OpGroupNonUniformBroadcast ||
            o == OpGroupNonUniformShuffleXor || o == OpGroupNonUniformAll || o == OpGroupNonUniformAny)
            group_ops.push_back(i);
        else if (is_group_op(o)) {
            why = "unsupported subgroup operation (" + std::to_string(o) + ")";
            return false;
        }
        if (op_of(insts[i]) == OpImageSampleImplicitLod || op_of(insts[i]) == OpImageSampleDrefImplicitLod)
            implicit_ops.push_back(i);
    }
    // (the lowered group operations use a workgroup barrier: every lane of the guest warp
    // must reach them. A block outside the entry is allowed only when it is guaranteed to run
    // once for every lane; see group_ops_converge.)
    if (!allow_divergent_group && !group_ops.empty() && !group_ops_converge(insts, fn_start, fn_end, group_ops, why))
        return false;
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
        } else if (op_of(ins) == OpGroupNonUniformShuffle || op_of(ins) == OpGroupNonUniformBroadcast ||
                   op_of(ins) == OpGroupNonUniformShuffleXor) {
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
    std::set<uint32_t> coord_types;
    for (size_t i : implicit_ops) {
        const Ins& ins = insts[i];
        const bool dref = op_of(ins) == OpImageSampleDrefImplicitLod;
        if (ins.size() != (dref ? 6u : 5u)) { why = "implicit sample with extra operands is unsupported"; return false; }
        const uint32_t t = value_type_of(ins[4], i);
        if (!t || !vec_types.count(t) || vec_types[t].first != float_type) {
            why = "implicit sample coordinate is not a float vector";
            return false;
        }
        coord_types.insert(t);
    }

    std::vector<size_t> demote_ops;
    for (size_t i = fn_start; i < fn_end; ++i) {
        const uint16_t o = op_of(insts[i]);
        if (o == OpKill || o == OpTerminateInvocation) {
            why = "fragment uses OpKill/OpTerminateInvocation";
            return false;
        }
        if (o == OpDemoteToHelperInvocation) demote_ops.push_back(i);
    }
    const bool has_demote = !demote_ops.empty();
    const bool has_active_mask = ballot || any_all;
    // The compute entry checks the record's active lane before running the guest fragment at all;
    // the bool and float-zero constants below are therefore always needed.
    const bool active_var_needed = true;
    const uint32_t bool_type = [&] {
        for (const Ins& i : insts)
            if (op_of(i) == OpTypeBool && i.size() == 2) return i[1];
        return 0u;
    }();
    const bool new_bool = active_var_needed && bool_type == 0;
    const uint32_t bool_id = active_var_needed ? (new_bool ? nid() : bool_type) : 0;
    uint32_t bool_true = 0, bool_false = 0, float_one = 0;
    uint32_t discard_ptr = 0, discard_var = 0;
    uint32_t valid_rt = 0, valid_block = 0, valid_block_ptr = 0, valid_var = 0, uint_sb_ptr = 0, float_sb_ptr = 0;
    if (has_demote) {
        bool_true = nid(); bool_false = nid(); float_one = nid();
        discard_ptr = nid(); discard_var = nid();
        valid_rt = nid(); valid_block = nid(); valid_block_ptr = nid(); valid_var = nid();
        uint_sb_ptr = nid(); float_sb_ptr = nid();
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
    struct CoordShared {
        uint32_t type = 0, arr = 0, arr_ptr = 0, wg_ptr = 0, var = 0;
    };
    std::map<uint32_t, CoordShared> coord_shared;
    if (uint_shared) { uarr = nid(); uarr_ptr = nid(); uint_wg_ptr = nid(); uint_shared_var = nid(); }
    if (float_shared) { farr = nid(); farr_ptr = nid(); float_wg_ptr = nid(); float_shared_var = nid(); }
    for (uint32_t t : coord_types) {
        CoordShared cs;
        cs.type = t;
        cs.arr = nid();
        cs.arr_ptr = nid();
        cs.wg_ptr = nid();
        cs.var = nid();
        coord_shared.emplace(t, cs);
    }

    const uint32_t row8 = nid(), records_rt = nid(), records_block = nid(), records_block_ptr = nid();
    const uint32_t rtarr = nid(), block = nid(), block_ptr = nid();
    const uint32_t v4_sb_ptr = nid(), uint_in_ptr = nid();
    const uint32_t records_var = nid(), outputs_var = nid(), local_index = nid();
    const uint32_t subgroup_size_var = implicit_ops.empty() ? 0u : nid();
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
        new_types.push_back(mk(OpConstant, {float_type, float_one, 0x3f800000u}));
        new_types.push_back(mk(OpTypePointer, {discard_ptr, StoragePrivate, bool_id}));
        new_types.push_back(mk(OpTypeRuntimeArray, {valid_rt, uint_id}));
        new_types.push_back(mk(OpTypeStruct, {valid_block, valid_rt}));
        new_types.push_back(mk(OpTypePointer, {valid_block_ptr, StorageStorageBuffer, valid_block}));
        new_types.push_back(mk(OpTypePointer, {uint_sb_ptr, StorageStorageBuffer, uint_id}));
        new_types.push_back(mk(OpTypePointer, {float_sb_ptr, StorageStorageBuffer, float_type}));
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
    for (const auto& [t, cs] : coord_shared) {
        new_types.push_back(mk(OpTypeArray, {cs.arr, t, uint_32}));
        new_types.push_back(mk(OpTypePointer, {cs.arr_ptr, StorageWorkgroup, cs.arr}));
        new_types.push_back(mk(OpTypePointer, {cs.wg_ptr, StorageWorkgroup, t}));
    }
    // (arrayed image Grad operands exclude the layer: use a vector of one fewer component)
    std::map<size_t, bool> implicit_arrayed;
    std::map<size_t, uint32_t> implicit_grad_type;
    const auto find_vec_type = [&](uint32_t scalar, uint32_t count) -> uint32_t {
        for (const auto& [id, vt] : vec_types)
            if (vt.first == scalar && vt.second == count) return id;
        return 0;
    };
    for (size_t i : implicit_ops) {
        const Ins& ins = insts[i];
        bool arrayed = false;
        uint32_t it = value_type_of(ins[3], i);
        if (it) {
            const auto si = sampled_image_types.find(it);
            if (si != sampled_image_types.end()) it = si->second;
            const auto ii = image_types.find(it);
            if (ii != image_types.end()) arrayed = ii->second.second != 0;
        }
        implicit_arrayed[i] = arrayed;
        const uint32_t ct = value_type_of(ins[4], i);
        uint32_t gt = ct;
        const auto vt = vec_types.find(ct);
        if (arrayed && vt != vec_types.end() && vt->second.second > 1) {
            const uint32_t n = vt->second.second - 1;
            gt = find_vec_type(vt->second.first, n);
            if (!gt) {
                gt = nid();
                vec_types[gt] = {vt->second.first, n};
                new_types.push_back(mk(OpTypeVector, {gt, vt->second.first, n}));
            }
        }
        implicit_grad_type[i] = gt;
    }
    new_types.push_back(mk(OpTypeArray, {row8, vec4, uint_consts[20]}));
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
    new_annotations.push_back(mk(OpDecorate, {records_rt, DecArrayStride, 320}));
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
    if (subgroup_size_var)
        new_annotations.push_back(mk(OpDecorate, {subgroup_size_var, DecBuiltIn, BuiltinSubgroupSize}));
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
    if (subgroup_size_var)
        new_globals.push_back(mk(OpVariable, {uint_in_ptr, subgroup_size_var, StorageInput}));
    if (uint_shared) new_globals.push_back(mk(OpVariable, {uarr_ptr, uint_shared_var, StorageWorkgroup}));
    if (float_shared) new_globals.push_back(mk(OpVariable, {farr_ptr, float_shared_var, StorageWorkgroup}));
    for (const auto& [t, cs] : coord_shared)
        new_globals.push_back(mk(OpVariable, {cs.arr_ptr, cs.var, StorageWorkgroup}));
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

    const bool no_group_barrier = std::getenv("RX_D3D12_WRAP_GROUP_NO_BARRIER") != nullptr;
    const auto group_barrier = [&](std::vector<Ins>& out) {
        if (!no_group_barrier)
            out.push_back(mk(OpControlBarrier, {uint_consts[2], uint_consts[2], uint_sem}));
    };
    auto make_mask = [&](std::vector<Ins>& out, uint32_t pred, bool invert) -> uint32_t {
        const uint32_t bit = nid(), sel = nid(), slot = nid();
        uint32_t active_sel = nid();
        out.push_back(mk(OpShiftLeftLogical, {uint_id, bit, uint_one, lane_id}));
        if (invert) out.push_back(mk(OpSelect, {uint_id, sel, pred, uint_zero, bit}));
        else out.push_back(mk(OpSelect, {uint_id, sel, pred, bit, uint_zero}));
        out.push_back(mk(OpSelect, {uint_id, active_sel, active_local, sel, uint_zero}));
        if (has_demote) {
            const uint32_t disc = nid(), live = nid();
            out.push_back(mk(OpLoad, {bool_id, disc, discard_var}));
            out.push_back(mk(OpSelect, {uint_id, live, disc, uint_zero, active_sel}));
            active_sel = live;
        }
        out.push_back(mk(OpAccessChain, {uint_wg_ptr, slot, uint_shared_var, lane_id}));
        out.push_back(mk(OpStore, {slot, active_sel}));
        group_barrier(out);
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
        group_barrier(out);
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
        group_barrier(out);
        out.push_back(mk(OpAccessChain, {elem_ptr, src_ptr, var, index}));
        out.push_back(mk(OpLoad, {res_type, res_id, src_ptr}));
        group_barrier(out);
        return out;
    };
    auto lower_shuffle_xor = [&](const Ins& ins) {
        std::vector<Ins> out;
        const uint32_t res_type = ins[1], res_id = ins[2], value = ins[4], mask = ins[5];
        const uint32_t var = res_type == uint_id ? uint_shared_var : float_shared_var;
        const uint32_t elem_ptr = res_type == uint_id ? uint_wg_ptr : float_wg_ptr;
        const uint32_t ptr = nid(), src_ptr = nid(), index = nid();
        out.push_back(mk(OpAccessChain, {elem_ptr, ptr, var, lane_id}));
        out.push_back(mk(OpStore, {ptr, value}));
        group_barrier(out);
        out.push_back(mk(OpBitwiseXor, {uint_id, index, lane_id, mask}));
        out.push_back(mk(OpAccessChain, {elem_ptr, src_ptr, var, index}));
        out.push_back(mk(OpLoad, {res_type, res_id, src_ptr}));
        group_barrier(out);
        return out;
    };
    auto lower_implicit = [&](const Ins& ins, const CoordShared& cs, bool arrayed, uint32_t grad_type) {
        std::vector<Ins> out;
        const bool dref = op_of(ins) == OpImageSampleDrefImplicitLod;
        const uint32_t res_type = ins[1], res_id = ins[2], image = ins[3], coord = ins[4];
        const uint32_t dref_value = dref ? ins[5] : 0u;
        const uint32_t dx = nid(), dy = nid(), sx = nid(), sy = nid(), size = nid(), host = nid(), nx = nid(), ny = nid();
        const auto emit = [&](uint32_t gx, uint32_t gy) {
            if (dref)
                out.push_back(mk(OpImageSampleDrefExplicitLod,
                                 {res_type, res_id, image, coord, dref_value, ImageOperandGrad, gx, gy}));
            else
                out.push_back(mk(OpImageSampleExplicitLod, {res_type, res_id, image, coord, ImageOperandGrad, gx, gy}));
        };
        if (std::getenv("RX_D3D12_WRAP_LOD0")) {
            out.push_back(mk(OpFSub, {cs.type, dx, coord, coord}));
            out.push_back(mk(OpFSub, {cs.type, dy, coord, coord}));
        } else {
            // Quad neighbours stay within a host wave (the 8x4 tile's 2x2 quads never cross
            // the 16-lane half boundary), so a host subgroup read gives the derivative
            // without a workgroup barrier and stays valid inside divergent branches.
            out.push_back(mk(OpLoad, {uint_id, size, subgroup_size_var}));
            out.push_back(mk(OpUMod, {uint_id, host, lane_id, size}));
            out.push_back(mk(OpBitwiseXor, {uint_id, nx, host, uint_consts[1]}));
            out.push_back(mk(OpBitwiseXor, {uint_id, ny, host, uint_consts[2]}));
            out.push_back(mk(OpGroupNonUniformShuffle, {cs.type, sx, uint_consts[3], coord, nx}));
            out.push_back(mk(OpGroupNonUniformShuffle, {cs.type, sy, uint_consts[3], coord, ny}));
            out.push_back(mk(OpFSub, {cs.type, dx, sx, coord}));
            out.push_back(mk(OpFSub, {cs.type, dy, sy, coord}));
        }
        uint32_t gx = dx, gy = dy;
        if (arrayed && grad_type && grad_type != cs.type) {
            const uint32_t n = vec_types[cs.type].second;
            const auto drop_layer = [&](uint32_t src) {
                const uint32_t id = nid();
                std::vector<uint32_t> args{grad_type, id, src, src};
                for (uint32_t k = 0; k + 1 < n; ++k) args.push_back(k);
                out.push_back(mkv(OpVectorShuffle, args));
                return id;
            };
            gx = drop_layer(dx);
            gy = drop_layer(dy);
        }
        emit(gx, gy);
        return out;
    };

    std::vector<Ins> lowered;
    const bool zero_group = std::getenv("RX_D3D12_WRAP_ZERO_GROUP") != nullptr;
    const bool identity_group = std::getenv("RX_D3D12_WRAP_GROUP_IDENTITY") != nullptr;
    for (size_t idx = 0; idx < insts.size(); ++idx) {
        if (need_barrier && idx == lane_insert)
            lowered.push_back(mk(OpLoad, {uint_id, lane_id, local_index}));
        if (has_active_mask && idx == lane_insert)
            lowered.push_back(mk(OpLoad, {bool_id, active_local, active_var}));
        const uint16_t o = op_of(insts[idx]);
        if (o == OpDemoteToHelperInvocation)
            lowered.push_back(mk(OpStore, {discard_var, bool_true}));
        else if (zero_group &&
                 (o == OpGroupNonUniformBallot || o == OpGroupNonUniformAny || o == OpGroupNonUniformAll ||
                  o == OpGroupNonUniformShuffle || o == OpGroupNonUniformBroadcast || o == OpGroupNonUniformShuffleXor))
            lowered.push_back(mk(46, {insts[idx][1], insts[idx][2]}));   // (OpConstantNull, diagnostic)
        else if (identity_group &&
                 (o == OpGroupNonUniformShuffle || o == OpGroupNonUniformBroadcast || o == OpGroupNonUniformShuffleXor))
            lowered.push_back(mk(83, {insts[idx][1], insts[idx][2], insts[idx][4]}));   // (OpCopyObject, diagnostic)
        else if (o == OpImageSampleImplicitLod || o == OpImageSampleDrefImplicitLod) {
            const uint32_t t = value_type_of(insts[idx][4], idx);
            const auto ci = coord_shared.find(t);
            if (ci == coord_shared.end()) { why = "implicit sample coordinate type is missing"; return false; }
            auto seq = lower_implicit(insts[idx], ci->second, implicit_arrayed[idx], implicit_grad_type[idx]);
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
        } else if (o == OpGroupNonUniformShuffle || o == OpGroupNonUniformBroadcast) {
            auto seq = lower_shuffle(insts[idx]);
            lowered.insert(lowered.end(), seq.begin(), seq.end());
        } else if (o == OpGroupNonUniformShuffleXor) {
            auto seq = lower_shuffle_xor(insts[idx]);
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
        if (subgroup_size_var) new_iface.push_back(subgroup_size_var);
    } else {
        std::set<uint32_t> seen;
        auto add = [&](uint32_t v) {
            if (seen.insert(v).second) new_iface.push_back(v);
        };
        add(local_index);
        add(group_id);
        if (subgroup_size_var) add(subgroup_size_var);
        for (uint32_t v : original_iface) add(v);
        add(records_var); add(outputs_var);
        if (uint_shared) add(uint_shared_var);
        if (float_shared) add(float_shared_var);
        for (const auto& [t, cs] : coord_shared) add(cs.var);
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
    if (!implicit_ops.empty()) {
        bool have_group = false, have_shuffle = false;
        for (const Ins& i : other)
            if (op_of(i) == 17 && i.size() >= 2) {   // OpCapability
                if (i[1] == 61) have_group = true;
                if (i[1] == 65) have_shuffle = true;
            }
        if (!have_group) other.insert(other.begin(), mk(17, {61}));
        if (!have_shuffle) other.insert(other.begin(), mk(17, {65}));
    }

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
    // Without barriers, inactive lanes may exit individually (slot 19.x). With barriers
    // (subgroup or implicit-LOD lowering), all 32 lanes of an empty tile exit together
    // using the workgroup-uniform tile-active flag written by the rasteriser in slot 19.z.
    const bool early_out = true;
    const uint32_t guard_comp = need_barrier ? 2u : 0u;
    const uint32_t wrap_done_label = early_out ? nid() : 0;
    if (early_out) {
        const uint32_t ptr = nid(), vec = nid(), comp = nid(), active = nid();
        const uint32_t body_label = nid();
        out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[19]}));
        out.push_back(mk(OpLoad, {vec4, vec, ptr}));
        out.push_back(mk(OpCompositeExtract, {float_type, comp, vec, guard_comp}));
        out.push_back(mk(OpFUnordNotEqual, {bool_id, active, comp, float_zero}));
        out.push_back(mk(OpSelectionMerge, {wrap_done_label, 0}));
        out.push_back(mk(OpBranchConditional, {active, body_label, wrap_done_label}));
        out.push_back(mk(OpLabel, {body_label}));
        // The body continuation is emitted below; remember the merge target for the end.
    }
    for (const InputPlan& p : input_plan) {
        if (p.kind == 2) {
            out.push_back(mk(OpStore, {p.var, idx_val}));
        } else if (p.kind == 3) {
            const uint32_t ptr = nid(), vec = nid(), comp = nid(), front = nid();
            out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[p.slot]}));
            out.push_back(mk(OpLoad, {vec4, vec, ptr}));
            out.push_back(mk(OpCompositeExtract, {float_type, comp, vec, 1}));
            out.push_back(mk(OpFUnordNotEqual, {bool_id, front, comp, float_zero}));
            out.push_back(mk(OpStore, {p.var, front}));
        } else {
            const uint32_t ptr = nid(), val = nid();
            out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[p.slot]}));
            out.push_back(mk(OpLoad, {vec4, val, ptr}));
            out.push_back(mk(OpStore, {p.var, val}));
        }
    }
    if (active_var_needed) {
        const uint32_t ptr = nid(), vec = nid(), comp = nid(), active = nid();
        out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[19]}));
        out.push_back(mk(OpLoad, {vec4, vec, ptr}));
        out.push_back(mk(OpCompositeExtract, {float_type, comp, vec, 0}));
        out.push_back(mk(OpFUnordNotEqual, {bool_id, active, comp, float_zero}));
        out.push_back(mk(OpStore, {active_var, active}));
    }
    out.push_back(mk(OpFunctionCall, {void_type, call_result, frag_main}));
    out.push_back(mk(OpLoad, {vec4, out_val, out_var}));
    out.push_back(mk(OpAccessChain, {v4_sb_ptr, out_ptr, outputs_var, uint_zero, record_idx}));
    if (const char* debug = std::getenv("RX_D3D12_WRAP_DEBUG_RECORD")) {
        const uint32_t slot = (uint32_t)std::strtoul(debug, nullptr, 0);
        const uint32_t ptr = nid(), val = nid();
        out.push_back(mk(OpAccessChain, {v4_sb_ptr, ptr, records_var, uint_zero, record_idx, uint_consts[slot < 20 ? slot : 0]}));
        out.push_back(mk(OpLoad, {vec4, val, ptr}));
        out.push_back(mk(OpStore, {out_ptr, val}));
    } else {
        out.push_back(mk(OpStore, {out_ptr, out_val}));
    }
    if (has_demote) {
        out.push_back(mk(OpLoad, {bool_id, discarded_val, discard_var}));
        out.push_back(mk(OpLoad, {bool_id, active_value, active_var}));
        out.push_back(mk(OpSelect, {uint_id, valid_val, active_value, uint_one, uint_zero}));
        out.push_back(mk(OpSelect, {uint_id, valid_final, discarded_val, uint_zero, valid_val}));
        out.push_back(mk(OpAccessChain, {uint_sb_ptr, valid_ptr, valid_var, uint_zero, record_idx}));
        out.push_back(mk(OpStore, {valid_ptr, valid_final}));
        const uint32_t keep_a = nid(), keep_f = nid(), rec19x_ptr = nid();
        out.push_back(mk(OpSelect, {float_type, keep_a, active_value, float_one, float_zero}));
        out.push_back(mk(OpSelect, {float_type, keep_f, discarded_val, float_zero, keep_a}));
        out.push_back(mk(OpAccessChain, {float_sb_ptr, rec19x_ptr, records_var, uint_zero, record_idx, uint_consts[19], uint_zero}));
        out.push_back(mk(OpStore, {rec19x_ptr, keep_f}));
    }
    out.push_back(mk(OpReturn, {}));
    if (early_out) {
        out.push_back(mk(OpLabel, {wrap_done_label}));
        out.push_back(mk(OpReturn, {}));
    }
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

namespace {

struct SpvInst {
    uint16_t op = 0;
    const uint32_t* ops = nullptr;
    uint32_t nops = 0;
};

struct SpvSafeAnalyzer {
    std::map<uint32_t, SpvInst> def_inst;
    std::map<uint32_t, uint32_t> consts;
    std::map<uint32_t, bool> bool_consts;
    std::map<uint32_t, uint32_t> var_sc;
    std::map<uint32_t, uint32_t> builtins;
    std::map<uint32_t, uint32_t> ptr_base;
    std::set<uint32_t> ext_glsl;
    std::set<uint32_t> written_vars;
    bool has_psb_write = false;
    std::map<uint32_t, std::vector<SpvInst>> uses;
    std::map<uint32_t, int8_t> uni_cache;
    std::set<uint32_t> sg_id_vars;

    static bool is_pure_value_op(uint16_t op) {
        if (op == OpCompositeConstruct) return true;
        if (op >= 109 && op <= 124) return true;
        if (op >= 126 && op <= 145) return true;
        if (op >= 154 && op <= 191) return true;
        if (op >= 194 && op <= 206) return true;
        return false;
    }

    static bool is_no_result_op(uint16_t op) {
        if (op >= 5 && op <= 10) return true;
        if (op >= 14 && op <= 17) return true;
        if (op >= 19 && op <= 39) return true;
        if (op >= 54 && op <= 56) return true;
        if (op >= 62 && op <= 64) return true;
        if (op >= 71 && op <= 75) return true;
        if (op >= 224 && op <= 226) return true;
        if (op >= 246 && op <= 255) return true;
        return op == OpKill || op == OpTerminateInvocation || op == OpDemoteToHelperInvocation;
    }

    bool eval_const(uint32_t x, uint32_t& out, int depth = 0) const {
        if (depth > 12) return false;
        if (auto it = consts.find(x); it != consts.end()) {
            out = it->second;
            return true;
        }
        auto dit = def_inst.find(x);
        if (dit == def_inst.end()) return false;
        const SpvInst& ins = dit->second;
        if (ins.op == 200 && ins.nops >= 3) {   // OpNot
            uint32_t a = 0;
            if (!eval_const(ins.ops[2], a, depth + 1)) return false;
            out = ~a;
            return true;
        }
        if (ins.nops >= 4 && (ins.op == 199 || ins.op == 197 || ins.op == 198 || ins.op == 128 ||
                              ins.op == 130 || ins.op == 194 || ins.op == 196)) {
            uint32_t a = 0, b = 0;
            if (!eval_const(ins.ops[2], a, depth + 1) || !eval_const(ins.ops[3], b, depth + 1)) return false;
            switch (ins.op) {
            case 199: out = a & b; return true;
            case 197: out = a | b; return true;
            case 198: out = a ^ b; return true;
            case 128: out = a + b; return true;
            case 130: out = a - b; return true;
            case 194: out = a >> (b & 31u); return true;
            case 196: out = a << (b & 31u); return true;
            }
        }
        return false;
    }

    bool is_uniform(uint32_t x, int depth = 0) {
        if (auto it = uni_cache.find(x); it != uni_cache.end()) return it->second != 0;
        if (depth > 40) return false;
        if (consts.count(x) || bool_consts.count(x)) return true;
        if (auto vit = var_sc.find(x); vit != var_sc.end()) {
            return vit->second == 2 || vit->second == 9 || vit->second == 12;
        }
        auto dit = def_inst.find(x);
        if (dit == def_inst.end()) return false;
        uni_cache[x] = 0;
        const SpvInst& ins = dit->second;
        bool res = false;
        if (ins.op == OpLoad && ins.nops >= 3) {
            const uint32_t ptr = ins.ops[2];
            const uint32_t base = ptr_base.count(ptr) ? ptr_base[ptr] : ptr;
            const auto vit = var_sc.find(base);
            const uint32_t sc = vit != var_sc.end() ? vit->second : ~0u;
            if (sc == 2 || sc == 9) {
                res = is_uniform(ptr, depth + 1);
            } else if (sc == 12 && !written_vars.count(base) && !has_psb_write) {
                res = is_uniform(ptr, depth + 1);
            }
        } else if ((ins.op == OpAccessChain || ins.op == 66) && ins.nops >= 3) {
            res = true;
            for (uint32_t k = 2; k < ins.nops; ++k)
                if (!is_uniform(ins.ops[k], depth + 1)) { res = false; break; }
        } else if (ins.op == OpCompositeExtract && ins.nops >= 3) {
            res = is_uniform(ins.ops[2], depth + 1);
        } else if (ins.op == 82 && ins.nops >= 4) {   // OpCompositeInsert
            res = is_uniform(ins.ops[2], depth + 1) && is_uniform(ins.ops[3], depth + 1);
        } else if (ins.op == OpVectorShuffle && ins.nops >= 4) {
            res = is_uniform(ins.ops[2], depth + 1) && is_uniform(ins.ops[3], depth + 1);
        } else if (is_pure_value_op(ins.op) && ins.nops >= 3) {
            res = true;
            for (uint32_t k = 2; k < ins.nops; ++k)
                if (!is_uniform(ins.ops[k], depth + 1)) { res = false; break; }
        } else if (ins.op == 12 && ins.nops >= 4 && ext_glsl.count(ins.ops[2]) &&
                   ins.ops[3] >= 1 && ins.ops[3] <= 66) {
            res = true;
            for (uint32_t k = 4; k < ins.nops; ++k)
                if (!is_uniform(ins.ops[k], depth + 1)) { res = false; break; }
        }
        uni_cache[x] = res ? 1 : 0;
        return res;
    }

    bool is_sg_load(uint32_t x) const {
        auto it = def_inst.find(x);
        return it != def_inst.end() && it->second.op == OpLoad && it->second.nops >= 3 &&
               sg_id_vars.count(it->second.ops[2]) != 0;
    }

    bool is_zero(uint32_t x, int depth = 0) const {
        if (depth > 8) return false;
        uint32_t c = 0;
        if (eval_const(x, c) && c == 0) return true;
        auto it = def_inst.find(x);
        if (it == def_inst.end()) return false;
        const SpvInst& ins = it->second;
        if (ins.op == 199 && ins.nops >= 4) return is_zero(ins.ops[2], depth + 1) || is_zero(ins.ops[3], depth + 1);
        if (ins.op == 197 && ins.nops >= 4) return is_zero(ins.ops[2], depth + 1) && is_zero(ins.ops[3], depth + 1);
        return false;
    }

    bool is_subgroup_const3(uint32_t x) const {
        uint32_t c = 0;
        return eval_const(x, c) && c == 3u;
    }

    bool is_ballot_true(uint32_t x) const {
        auto it = def_inst.find(x);
        if (it == def_inst.end() || it->second.op != OpGroupNonUniformBallot || it->second.nops < 4) return false;
        if (!is_subgroup_const3(it->second.ops[2])) return false;
        auto bit = bool_consts.find(it->second.ops[3]);
        return bit != bool_consts.end() && bit->second;
    }

    bool is_ballot_true_w0(uint32_t x) const {
        auto it = def_inst.find(x);
        if (it == def_inst.end() || it->second.op != OpCompositeExtract || it->second.nops != 4) return false;
        return it->second.ops[3] == 0u && is_ballot_true(it->second.ops[2]);
    }

    bool is_first_active_lane(uint32_t x, int depth = 0) const {
        if (depth > 10) return false;
        auto it = def_inst.find(x);
        if (it == def_inst.end()) return false;
        const SpvInst& ins = it->second;
        if (ins.op == 197 && ins.nops >= 4) {
            if (is_zero(ins.ops[2])) return is_first_active_lane(ins.ops[3], depth + 1);
            if (is_zero(ins.ops[3])) return is_first_active_lane(ins.ops[2], depth + 1);
            return false;
        }
        if (ins.op == 199 && ins.nops >= 4) {
            uint32_t c = 0;
            if (eval_const(ins.ops[2], c) && (c & 31u) == 31u) return is_first_active_lane(ins.ops[3], depth + 1);
            if (eval_const(ins.ops[3], c) && (c & 31u) == 31u) return is_first_active_lane(ins.ops[2], depth + 1);
            return false;
        }
        if (ins.op == 12 && ins.nops >= 5 && ext_glsl.count(ins.ops[2]) && ins.ops[3] == 75u) {   // FindUMsb
            auto ait = def_inst.find(ins.ops[4]);
            if (ait == def_inst.end() || ait->second.op != 199 || ait->second.nops < 4) return false;
            const uint32_t u = ait->second.ops[2], v = ait->second.ops[3];
            auto matches_neg = [&](uint32_t w, uint32_t neg) {
                auto nit = def_inst.find(neg);
                return nit != def_inst.end() && nit->second.op == 126 && nit->second.nops >= 3 &&
                       nit->second.ops[2] == w && is_ballot_true_w0(w);
            };
            return matches_neg(u, v) || matches_neg(v, u);
        }
        if (ins.op == OpGroupNonUniformBallotFindLSB && ins.nops >= 4) {
            return is_subgroup_const3(ins.ops[2]) && is_ballot_true(ins.ops[3]);
        }
        return false;
    }

    bool is_quad_base(uint32_t x) const {
        auto it = def_inst.find(x);
        if (it == def_inst.end() || it->second.op != 199 || it->second.nops < 4) return false;
        const uint32_t a = it->second.ops[2], b = it->second.ops[3];
        uint32_t c = 0;
        if (is_sg_load(a) && eval_const(b, c) && (c & 3u) == 0u && (c & 12u) == 12u) return true;
        if (is_sg_load(b) && eval_const(a, c) && (c & 3u) == 0u && (c & 12u) == 12u) return true;
        return false;
    }

    bool is_0_to_3(uint32_t x) const {
        uint32_t c = 0;
        if (eval_const(x, c) && c <= 3u) return true;
        auto it = def_inst.find(x);
        if (it == def_inst.end() || it->second.op != 199 || it->second.nops < 4) return false;
        return (eval_const(it->second.ops[2], c) && (c & ~3u) == 0u) ||
               (eval_const(it->second.ops[3], c) && (c & ~3u) == 0u);
    }

    bool is_quad_lane_idx(uint32_t x) const {
        if (is_quad_base(x)) return true;
        auto it = def_inst.find(x);
        if (it == def_inst.end() || it->second.op != 197 || it->second.nops < 4) return false;
        return (is_quad_base(it->second.ops[2]) && is_0_to_3(it->second.ops[3])) ||
               (is_quad_base(it->second.ops[3]) && is_0_to_3(it->second.ops[2]));
    }

    bool quad_base_uses_safe(uint32_t qb_id) const {
        auto uit = uses.find(qb_id);
        if (uit == uses.end()) return true;
        for (const SpvInst& u : uit->second) {
            if (u.op != 197 || u.nops < 4) return false;
            const uint32_t other = (u.ops[2] == qb_id) ? u.ops[3] : u.ops[2];
            if (!is_0_to_3(other)) return false;
            auto u2it = uses.find(u.ops[1]);
            if (u2it == uses.end()) continue;
            for (const SpvInst& u2 : u2it->second) {
                if (u2.op == OpGroupNonUniformShuffle && u2.nops >= 5 && u2.ops[4] == u.ops[1]) continue;
                if (u2.op == 179 && u2.nops >= 4) {   // OpSLessThanEqual guard into OpSelect
                    auto sgit = uses.find(u2.ops[1]);
                    if (sgit == uses.end()) return false;
                    for (const SpvInst& sg : sgit->second) {
                        if (sg.op != OpSelect || sg.nops < 5 || sg.ops[2] != u2.ops[1]) return false;
                    }
                    continue;
                }
                return false;
            }
        }
        return true;
    }

    bool ballot_uses_safe(uint32_t ballot_id) const {
        auto uit = uses.find(ballot_id);
        if (uit == uses.end()) return true;
        for (const SpvInst& u : uit->second) {
            if (u.op == OpGroupNonUniformBallotFindLSB && u.nops >= 4 && u.ops[3] == ballot_id) continue;
            if (u.op == OpCompositeExtract && u.nops == 4 && u.ops[2] == ballot_id && u.ops[3] == 0u) {
                auto w0it = uses.find(u.ops[1]);
                if (w0it == uses.end()) continue;
                for (const SpvInst& w : w0it->second) {
                    if (w.op == 126 && w.nops >= 3 && w.ops[2] == u.ops[1]) {   // OpSNegate
                        auto nit = uses.find(w.ops[1]);
                        if (nit != uses.end()) {
                            for (const SpvInst& n : nit->second) {
                                if (n.op != 199) return false;
                            }
                        }
                        continue;
                    }
                    if (w.op == 199 && w.nops >= 4) {   // w0 & (-w0) -> FindUMsb
                        auto ait = uses.find(w.ops[1]);
                        if (ait == uses.end()) continue;
                        for (const SpvInst& a : ait->second) {
                            if (a.op != 12 || a.nops < 5 || !ext_glsl.count(a.ops[2]) || a.ops[3] != 75u) return false;
                        }
                        continue;
                    }
                    return false;
                }
                continue;
            }
            return false;
        }
        return true;
    }
};

} // namespace

bool fragment_wave16_safe(const std::vector<uint32_t>& spv) {
    if (spv.size() < 5 || spv[0] != 0x07230203u) return false;
    SpvSafeAnalyzer a;
    std::vector<SpvInst> all;
    all.reserve(spv.size() / 3);
    std::set<uint32_t> int32_types;
    uint32_t entry = 0;
    uint32_t exec_model = ~0u;
    for (size_t i = 5; i < spv.size();) {
        const uint32_t wc = spv[i] >> 16;
        if (!wc || i + wc > spv.size()) return false;
        const uint16_t op = static_cast<uint16_t>(spv[i] & 0xffffu);
        const uint32_t* ops = spv.data() + i + 1;
        const uint32_t nops = wc - 1;
        all.push_back({op, ops, nops});
        if (op == 11 && nops >= 2) {   // OpExtInstImport
            const std::string name(reinterpret_cast<const char*>(ops + 1), (nops - 1) * 4);
            if (name.find("GLSL.std.450") != std::string::npos) a.ext_glsl.insert(ops[0]);
        } else if (op == OpEntryPoint && nops >= 2 && (ops[0] == 4u || ops[0] == 0u)) {
            entry = ops[1];
            exec_model = ops[0];
        } else if (op == OpTypeInt && nops >= 3 && ops[1] == 32u) {
            int32_types.insert(ops[0]);
        } else if (op == OpConstantTrue && nops >= 2) {
            a.bool_consts[ops[1]] = true;
        } else if (op == OpConstantFalse && nops >= 2) {
            a.bool_consts[ops[1]] = false;
        } else if (op == OpConstant && nops == 3 && int32_types.count(ops[0])) {
            a.consts[ops[1]] = ops[2];
        } else if (op == OpVariable && nops >= 3) {
            a.var_sc[ops[1]] = ops[2];
        } else if (op == OpDecorate && nops >= 3 && ops[1] == DecBuiltIn) {
            a.builtins[ops[0]] = ops[2];
        } else if (op == OpMemberDecorate && nops >= 4 && ops[2] == DecBuiltIn) {
            const uint32_t bi = ops[3];
            if ((bi >= 36u && bi <= 41u) || (bi >= 4416u && bi <= 4420u)) return false;
        }
        i += wc;
    }
    if (!entry) return false;

    std::map<uint32_t, std::vector<SpvInst>> fn_insts;
    uint32_t cur_fn = 0;
    for (const SpvInst& ins : all) {
        if (ins.op == OpFunction && ins.nops >= 2) {
            cur_fn = ins.ops[1];
            fn_insts[cur_fn];
        } else if (ins.op == OpFunctionEnd) {
            cur_fn = 0;
        } else if (cur_fn) {
            fn_insts[cur_fn].push_back(ins);
        }
    }

    std::set<uint32_t> reach;
    std::vector<uint32_t> stack = {entry};
    while (!stack.empty()) {
        const uint32_t f = stack.back();
        stack.pop_back();
        if (!reach.insert(f).second) continue;
        auto it = fn_insts.find(f);
        if (it == fn_insts.end()) continue;
        for (const SpvInst& ins : it->second) {
            if (ins.op == OpFunctionCall && ins.nops >= 3) stack.push_back(ins.ops[2]);
        }
    }

    std::vector<SpvInst> rinsts;
    for (uint32_t f : reach) {
        auto it = fn_insts.find(f);
        if (it == fn_insts.end()) continue;
        for (const SpvInst& ins : it->second) {
            rinsts.push_back(ins);
            if (!SpvSafeAnalyzer::is_no_result_op(ins.op) && ins.nops >= 2) {
                a.def_inst[ins.ops[1]] = ins;
            }
            if ((ins.op == OpAccessChain || ins.op == 66) && ins.nops >= 3) {
                const auto pit = a.ptr_base.find(ins.ops[2]);
                a.ptr_base[ins.ops[1]] = pit != a.ptr_base.end() ? pit->second : ins.ops[2];
            } else if (ins.op == OpStore && ins.nops >= 1) {
                const auto pit = a.ptr_base.find(ins.ops[0]);
                const uint32_t b = pit != a.ptr_base.end() ? pit->second : ins.ops[0];
                const auto vit = a.var_sc.find(b);
                const uint32_t sc = vit != a.var_sc.end() ? vit->second : ~0u;
                if (sc == 2 || sc == 12) a.written_vars.insert(b);
                else if (sc == 5349 || vit == a.var_sc.end()) a.has_psb_write = true;
            } else if (ins.op >= 227 && ins.op <= 241 && ins.nops >= 3) {
                const auto pit = a.ptr_base.find(ins.ops[2]);
                const uint32_t b = pit != a.ptr_base.end() ? pit->second : ins.ops[2];
                a.written_vars.insert(b);
                if (!a.var_sc.count(b)) a.has_psb_write = true;
            }
        }
    }

    for (const auto& [vid, bi] : a.builtins) {
        if (bi == BuiltinSubgroupLocalInvocationId) a.sg_id_vars.insert(vid);
    }

    for (const SpvInst& ins : rinsts) {
        uint32_t st = SpvSafeAnalyzer::is_no_result_op(ins.op) ? 0u : 2u;
        uint32_t end = ins.nops;
        if (ins.op == OpCompositeExtract) end = std::min(end, 3u);
        else if (ins.op == 82 || ins.op == OpVectorShuffle) end = std::min(end, 4u);
        else if (ins.op == 12) st = 4u;
        for (uint32_t k = st; k < end; ++k) {
            if (ins.op == OpPhi && ((k - 2u) & 1u) == 1u) continue;
            a.uses[ins.ops[k]].push_back(ins);
        }
    }

    for (const auto& [vid, bi] : a.builtins) {
        if (((bi >= 36u && bi <= 40u) || (bi >= 4416u && bi <= 4420u)) && a.uses.count(vid)) return false;
    }

    for (const SpvInst& ins : rinsts) {
        if (ins.op == OpGroupNonUniformBallot) {
            if (ins.nops < 4 || !a.is_subgroup_const3(ins.ops[2])) return false;
            auto bit = a.bool_consts.find(ins.ops[3]);
            if (bit == a.bool_consts.end() || !bit->second) return false;
            if (!a.ballot_uses_safe(ins.ops[1])) return false;
        } else if (ins.op == OpGroupNonUniformAll || ins.op == OpGroupNonUniformAny) {
            if (ins.nops < 4 || !a.is_subgroup_const3(ins.ops[2])) return false;
            if (!a.bool_consts.count(ins.ops[3]) && !a.is_uniform(ins.ops[3])) return false;
        } else if (ins.op == OpGroupNonUniformShuffleXor) {
            if (exec_model != 4u) return false;   // (2x2 pixel quads exist in Fragment only)
            if (ins.nops < 5 || !a.is_subgroup_const3(ins.ops[2])) return false;
            uint32_t cm = 0;
            if (!a.eval_const(ins.ops[4], cm) || cm > 3u) return false;
        } else if (ins.op == OpGroupNonUniformShuffle) {
            if (ins.nops < 5 || !a.is_subgroup_const3(ins.ops[2])) return false;
            if (exec_model == 4u && a.is_quad_lane_idx(ins.ops[4])) continue;
            if (a.is_uniform(ins.ops[3]) && a.is_first_active_lane(ins.ops[4])) continue;
            return false;
        } else if (ins.op == OpGroupNonUniformBallotFindLSB) {
            if (ins.nops < 4 || !a.is_ballot_true(ins.ops[3])) return false;
        } else if ((ins.op >= 330 && ins.op <= 370) || ins.op == OpGroupNonUniformRotateKHR ||
                   ins.op == OpGroupNonUniformQuadAllKHR || ins.op == OpGroupNonUniformQuadAnyKHR) {
            return false;
        } else if (ins.op == OpLoad && ins.nops >= 3 && a.sg_id_vars.count(ins.ops[2])) {
            auto uit = a.uses.find(ins.ops[1]);
            if (uit == a.uses.end()) continue;
            for (const SpvInst& u : uit->second) {
                if (u.op != 199 || u.nops < 4) return false;
                const uint32_t other = (u.ops[2] == ins.ops[1]) ? u.ops[3] : u.ops[2];
                uint32_t c = 0;
                if (!a.eval_const(other, c)) return false;
                if (c == 0u || (exec_model == 4u && (c & ~3u) == 0u)) continue;
                if (exec_model == 4u && (c & 3u) == 0u && (c & 12u) == 12u) {
                    if (!a.quad_base_uses_safe(u.ops[1])) return false;
                    continue;
                }
                return false;
            }
        }
    }
    return true;
}

} // namespace d3d

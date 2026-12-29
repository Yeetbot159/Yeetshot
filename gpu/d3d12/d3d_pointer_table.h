// Guest pointers below shader model 6.6 (a Series S has 6.4). A translated shader follows a guest pointer as a SPIR-V physical
// address: the view heap's slot in its high word, the byte in the view in its low one. spirv_to_dxil makes ResourceDescriptorHeap
// of that, which shader model 6.6 brought: below it the shader is not valid. Here each such access becomes one to a table of
// storage buffers, indexed by the slot (the root signature's last table: the whole view heap), which 6.0 has.
// The slot of an address in the guest page table itself (the push block's address and a 32-bit offset) is the same in every lane:
// it is not marked non-uniform, so that the GPU's compiler makes no loop over the lanes' slots for it, half of a global load's.
// Pure (SPIR-V words alone): tests/test_d3d12_pointer_table.py
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

namespace d3d {

constexpr uint32_t kPointerSpace = 29;           // (the table's register space: u0 on)
constexpr uint32_t kPointerViews = 1000000;      // (its length: the most views a heap of tier 3 has to hold)

/// The module's accesses through physical addresses rewritten; one with none is left as it is. False (why): a form of access
/// this does not know, the module as it was
inline bool pointers_to_table(std::vector<uint32_t>& w, std::string& why) {
    enum : uint32_t {
        OpExtension = 10, OpEntryPoint = 15, OpCapability = 17, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
        OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpConstant = 43, OpFunction = 54,
        OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66,
        OpDecorate = 71, OpMemberDecorate = 72, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpCopyObject = 83,
        OpUConvert = 113, OpConvertPtrToU = 117, OpConvertUToPtr = 120, OpBitcast = 124, OpIAdd = 128, OpSelect = 169,
        OpShiftRightLogical = 194, OpAtomicLoad = 227, OpAtomicStore = 228, OpAtomicXor = 242, OpPhi = 245,
        ScStorageBuffer = 12, ScPhysical = 5349, DecBlock = 2, DecArrayStride = 6, DecBinding = 33, DecSet = 34, DecOffset = 35,
        ScPushConstant = 9, DecNonUniform = 5300, CapShaderNonUniform = 5301, CapStorageBufferNonUniform = 5308,
    };
    if (w.size() < 5 || w[0] != 0x07230203) return why = "not SPIR-V", false;
    struct Type {
        uint32_t op, a, b;   // (integer and float: width, sign; vector: component, count; struct: first member, members;
    };                       //  pointer: class, pointee)
    std::unordered_map<uint32_t, Type> types;
    uint32_t t_uint = 0, t_ulong = 0, t_vec[5]{};
    size_t caps_end = 5, annotations = 0, functions = 0;
    bool used = false;
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > w.size()) return why = "SPIR-V cut short", false;
        const uint32_t* a = &w[i + 1];
        if (op == OpCapability) caps_end = i + n;
        if (!annotations && (op == OpDecorate || op == OpMemberDecorate || (op >= 19 && op <= 39))) annotations = i;
        if (op == OpFunction && !functions) functions = i;
        if (op == OpTypeInt && n == 4) {
            types[a[0]] = {op, a[1], a[2]};
            if (a[1] == 32 && !a[2]) t_uint = a[0];
            if (a[1] == 64 && !a[2]) t_ulong = a[0];
        }
        if (op == OpTypeFloat && n >= 3) types[a[0]] = {op, a[1], 0};
        if (op == OpTypeVector && n == 4) {
            types[a[0]] = {op, a[1], a[2]};
            if (t_uint && a[1] == t_uint && a[2] <= 4) t_vec[a[2]] = a[0];
        }
        if (op == OpTypeStruct && n >= 3) types[a[0]] = {op, a[1], n - 2};
        if (op == OpTypePointer && n == 4) types[a[0]] = {op, a[1], a[2]};
        if (op == OpConvertUToPtr) used = true;
        i += n;
    }
    if (!used) return true;
    if (!t_uint || !t_ulong || !annotations || !functions) return why = "a pointer in a module without 32 and 64-bit integers", false;

    uint32_t bound = w[3];
    const auto put = [](std::vector<uint32_t>& v, uint32_t op, std::initializer_list<uint32_t> args) {
        v.push_back(((uint32_t)args.size() + 1) << 16 | op);
        v.insert(v.end(), args.begin(), args.end());
    };
    std::vector<uint32_t> caps, notes, decls, body;
    put(caps, OpCapability, {CapShaderNonUniform});
    put(caps, OpCapability, {CapStorageBufferNonUniform});
    if (w[1] < 0x00010500) put(caps, OpExtension, {0x5F565053, 0x5F545845, 0x63736564, 0x74706972, 0x695F726F, 0x7865646E, 0x00676E69});
    const uint32_t t_words = bound++, t_block = bound++, t_table = bound++, t_table_ptr = bound++, t_word_ptr = bound++;
    const uint32_t c_count = bound++, c_zero = bound++, c_two = bound++, c_32 = bound++, table = bound++;
    put(decls, OpConstant, {t_uint, c_count, kPointerViews});
    put(decls, OpConstant, {t_uint, c_zero, 0});
    put(decls, OpConstant, {t_uint, c_two, 2});
    put(decls, OpConstant, {t_uint, c_32, 32});
    put(decls, OpTypeRuntimeArray, {t_words, t_uint});
    put(decls, OpTypeStruct, {t_block, t_words});
    put(decls, OpTypeArray, {t_table, t_block, c_count});
    put(decls, OpTypePointer, {t_table_ptr, ScStorageBuffer, t_table});
    put(decls, OpTypePointer, {t_word_ptr, ScStorageBuffer, t_uint});
    put(decls, OpVariable, {t_table_ptr, table, ScStorageBuffer});
    put(notes, OpDecorate, {t_words, DecArrayStride, 4});
    put(notes, OpDecorate, {t_block, DecBlock});
    put(notes, OpMemberDecorate, {t_block, 0, DecOffset, 0});
    put(notes, OpDecorate, {table, DecSet, kPointerSpace});
    put(notes, OpDecorate, {table, DecBinding, 0});
    uint32_t c_word[4] = {c_zero, 0, 0, 0};   // (the offsets of a value's words)

    struct Place {
        uint32_t slot, word;   // (ids: the view, and the 32-bit word in it)
        uint32_t type;         // what is there: a struct's first member once an access chain took it
        bool block;
        bool uniform;          // (the slot is the same in every lane)
    };
    std::unordered_map<uint32_t, Place> places;
    // (ids: the pointers into the push block; the 64-bit words read there; a 32-bit value made 64-bit; one of those words plus one
    //  of these, by the word. The push block's addresses are a slot and no byte in it: such a sum does not reach the slot's word)
    std::unordered_map<uint32_t, uint32_t> in_push, pushed, wide, sums;
    const auto words_of = [&](uint32_t t) -> uint32_t {   // (0: not a value of whole words)
        auto it = types.find(t);
        if (it == types.end()) return 0;
        uint32_t count = 1;
        if (it->second.op == OpTypeVector) {
            count = it->second.b;
            it = types.find(it->second.a);
            if (it == types.end()) return 0;
        }
        if (it->second.op != OpTypeInt && it->second.op != OpTypeFloat) return 0;
        const uint32_t n = it->second.a % 32 ? 0 : it->second.a / 32 * count;
        return n <= 4 ? n : 0;
    };
    const auto vec = [&](uint32_t n) {
        if (!t_vec[n]) t_vec[n] = bound++, put(decls, OpTypeVector, {t_vec[n], t_uint, n});
        return t_vec[n];
    };
    const auto word_at = [&](const Place& p, uint32_t k, uint32_t id = 0) {   // (a pointer to its k-th word)
        uint32_t at = p.word;
        if (k) {
            if (!c_word[k]) c_word[k] = bound++, put(decls, OpConstant, {t_uint, c_word[k], k});
            at = bound++;
            put(body, OpIAdd, {t_uint, at, p.word, c_word[k]});
        }
        if (!id) id = bound++;
        put(body, OpAccessChain, {t_word_ptr, id, table, p.slot, c_zero, at});
        if (!p.uniform) put(notes, OpDecorate, {id, DecNonUniform});
        return id;
    };

    for (size_t i = functions; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        const uint32_t* a = &w[i + 1];
        const size_t at = i;
        i += n;
        const auto type_is = [&](uint32_t t, uint32_t o, uint32_t v) {
            const auto it = types.find(t);
            return it != types.end() && it->second.op == o && it->second.a == v;
        };
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && n >= 4 && type_is(a[0], OpTypePointer, ScPushConstant))
            in_push[a[1]] = 1;
        if (op == OpLoad && n >= 4 && a[0] == t_ulong && in_push.count(a[2])) pushed[a[1]] = 1;
        if (op == OpUConvert && n == 4 && a[0] == t_ulong) wide[a[1]] = 1;
        if (op == OpIAdd && n == 5 && a[0] == t_ulong)
            for (uint32_t k = 0; k < 2; k++)
                if (pushed.count(a[2 + k]) && wide.count(a[3 - k])) sums[a[1]] = a[2 + k];
        if (op == OpConvertUToPtr && n == 4) {
            const auto p = types.find(a[0]);
            if (p == types.end() || p->second.op != OpTypePointer || p->second.a != ScPhysical)
                return why = "an address made a pointer of another kind", false;
            const auto to = types.find(p->second.b);
            const bool block = to != types.end() && to->second.op == OpTypeStruct;
            if (block && to->second.b != 1) return why = "a pointer to a block of more than one member", false;
            const uint32_t low = bound++, word = bound++, high = bound++, slot = bound++;
            put(body, OpUConvert, {t_uint, low, a[2]});
            put(body, OpShiftRightLogical, {t_uint, word, low, c_two});
            const auto sum = sums.find(a[2]);
            const bool uniform = sum != sums.end();
            put(body, OpShiftRightLogical, {t_ulong, high, uniform ? sum->second : a[2], c_32});
            put(body, OpUConvert, {t_uint, slot, high});
            if (!uniform) put(notes, OpDecorate, {slot, DecNonUniform});
            places[a[1]] = {slot, word, block ? to->second.a : p->second.b, block, uniform};
            continue;
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && n >= 4 && places.count(a[2])) {
            const Place p = places[a[2]];
            if (n != 5 || !p.block) return why = "an access chain into more than a pointer's block", false;
            places[a[1]] = {p.slot, p.word, p.type, false, p.uniform};
            continue;
        }
        if (op == OpLoad && n >= 4 && places.count(a[2])) {
            const Place p = places[a[2]];
            const uint32_t count = p.block ? 0 : words_of(p.type);
            if (!count) return why = "a load through a pointer of a type that is not 1 to 4 whole words", false;
            if (count == 1 && p.type == t_uint) {
                const uint32_t from = word_at(p, 0);
                put(body, OpLoad, {t_uint, a[1], from});
                continue;
            }
            uint32_t got[4];
            for (uint32_t k = 0; k < count; k++) {
                const uint32_t from = word_at(p, k);
                got[k] = bound++;
                put(body, OpLoad, {t_uint, got[k], from});
            }
            if (count == 1) {
                put(body, OpBitcast, {p.type, a[1], got[0]});
                continue;
            }
            const uint32_t t = vec(count), all = p.type == t ? a[1] : bound++;
            body.push_back((3 + count) << 16 | OpCompositeConstruct);
            body.insert(body.end(), {t, all});
            body.insert(body.end(), got, got + count);
            if (all != a[1]) put(body, OpBitcast, {p.type, a[1], all});
            continue;
        }
        if (op == OpStore && n >= 3 && places.count(a[0])) {
            const Place p = places[a[0]];
            const uint32_t count = p.block ? 0 : words_of(p.type);
            if (!count) return why = "a store through a pointer of a type that is not 1 to 4 whole words", false;
            uint32_t value = a[1];
            const uint32_t t = count == 1 ? t_uint : vec(count);
            if (p.type != t) value = bound++, put(body, OpBitcast, {t, value, a[1]});
            for (uint32_t k = 0; k < count; k++) {
                uint32_t one = value;
                if (count > 1) one = bound++, put(body, OpCompositeExtract, {t_uint, one, value, k});
                const uint32_t to = word_at(p, k);
                put(body, OpStore, {to, one});
            }
            continue;
        }
        const size_t copied = body.size();
        if (op >= OpAtomicLoad && op <= OpAtomicXor && n >= 4) {
            const uint32_t arg = op == OpAtomicStore ? 0 : 2;
            if (const auto it = places.find(a[arg]); it != places.end()) {
                if (it->second.block || it->second.type != t_uint) return why = "an atomic through a pointer to other than a 32-bit word", false;
                const uint32_t to = word_at(it->second, 0);
                const size_t start = body.size();
                body.insert(body.end(), w.begin() + (std::ptrdiff_t)at, w.begin() + (std::ptrdiff_t)i);
                body[start + 1 + arg] = to;
                continue;
            }
        }
        if (op == OpPhi || op == OpSelect || op == OpCopyObject || op == OpFunctionCall || op == OpConvertPtrToU || op == OpBitcast ||
            op == OpStore)
            for (uint32_t k = 0; k + 1 < n; k++)
                if (places.count(a[k])) return why = "a pointer passed on as a value", false;
        body.insert(body.begin() + (std::ptrdiff_t)copied, w.begin() + (std::ptrdiff_t)at, w.begin() + (std::ptrdiff_t)i);
    }

    // (the module again: the extension after every capability, the entry point naming the table where 1.4 asks for it)
    std::vector<uint32_t> out(w.begin(), w.begin() + (std::ptrdiff_t)caps_end);
    out.insert(out.end(), caps.begin(), caps.end());
    for (size_t i = caps_end; i < functions;) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (i == annotations) out.insert(out.end(), notes.begin(), notes.end());
        const size_t start = out.size();
        out.insert(out.end(), w.begin() + (std::ptrdiff_t)i, w.begin() + (std::ptrdiff_t)(i + n));
        if (op == OpEntryPoint && w[1] >= 0x00010400) out.push_back(table), out[start] += 1u << 16;
        i += n;
    }
    out.insert(out.end(), decls.begin(), decls.end());
    out.insert(out.end(), body.begin(), body.end());
    out[3] = bound;
    w.swap(out);
    return true;
}

}  // namespace d3d

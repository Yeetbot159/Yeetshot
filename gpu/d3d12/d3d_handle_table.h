// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) Which texture each element of a stage's texture descriptor names, for a draw's tables (d3d_draw.cpp stage_tables). What the
// Vulkan back end does (gpu/vk/vk_shader.cpp stage_handles and handle_table_live, gpu/vk/vk_draw.cpp handle_is_storage_pointer) and
// this one did not. No Direct3D here: tests/test_d3d12_handle_table.py runs it.
#pragma once

#include "shader_recompiler/shader_info.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>

namespace d3d {

/// The elements of a handle table that are the game's, of `count`. A table's array has 64 elements, the game's light table as many
/// records as the picture needs (3 in Kokiri Forest, about 20 in Castle Town by day). Those behind are leftovers of earlier pictures,
/// whose handles name slots given to other textures since: each was looked up, moved to its sampled state and uploaded again for every
/// lit draw. One that named the picture drawn into had it moved there and back around the draw, and one that named the depth buffer in
/// use had it bound read-only, so that the draw wrote no depth.
/// Taken only from a table that says it is one: records of one size from byte 16, the handle inside record k, word 0 the number of
/// records, word 2 the capacity, which is the storage buffer's size in whole records. Anything else: every element, as before.
/// off0, off1: the offsets elements 0 and 1 read their handles at; size: the storage buffer's; n, cap: its words 0 and 2
inline uint32_t handle_table_live(uint32_t count, uint32_t off0, uint32_t off1, uint64_t size, uint32_t n, uint32_t cap) {
    if (off1 <= off0) return count;
    const uint64_t record = off1 - off0;
    if (record < 4 || off0 < 16 || off0 - 16 >= record) return count;   // (the handle is not a word of record 0)
    if (!cap || size < 16 || (size - 16) / record != cap || n > cap) return count;   // (not that header, or not that buffer)
    return std::min(count, n);
}

/// The handles of a handle program's `count` elements, computed from element 0 on: those behind the table's own count are 0, no
/// texture. cbuf(index, offset): a word of the stage's constant banks; read(address, out, bytes): the game's memory as this place in
/// the stream sees it, zeros where nothing is mapped. The constant words and the buffers' addresses are the same for every element:
/// read once. all: RX_VK_HANDLE_TABLE_COUNT=0, every element. Returns how many are the game's
template <class Cbuf, class Read>
uint32_t table_handles(const Shader::Info& info, uint32_t program, uint32_t count, uint32_t* out, bool all, Cbuf&& cbuf, Read&& read) {
    std::fill(out, out + count, 0u);
    if (program >= info.handle_programs.size()) return 0;
    struct Word { uint32_t index, offset, value; };
    std::array<Word, 16> words;
    size_t num_words = 0;
    const auto bank = [&](uint32_t index, uint32_t offset) -> uint32_t {
        for (size_t w = 0; w < num_words; w++)
            if (words[w].index == index && words[w].offset == offset) return words[w].value;
        const uint32_t value = cbuf(index, offset);
        if (num_words < words.size()) words[num_words++] = {index, offset, value};
        return value;
    };
    const auto base = [&](uint32_t binding) -> uint64_t {
        if (binding >= info.storage_buffers_descriptors.size()) return 0;
        const auto& d = info.storage_buffers_descriptors[binding];
        return bank(d.cbuf_index, d.cbuf_offset) | (uint64_t)bank(d.cbuf_index, d.cbuf_offset + 4) << 32;
    };
    const auto storage = [&](uint32_t binding, uint32_t offset) -> uint32_t {
        uint32_t v = 0;
        if (const uint64_t at = base(binding)) read(at + offset, &v, 4);
        return v;
    };
    const auto& code = info.handle_programs[program];
    const uint32_t live = [&]() -> uint32_t {
        if (count < 2 || all) return count;
        // (the layout: the program run with each storage read's offset for its word, so that no memory is read. One read a run, elements
        // 0, 1, 2 and the last on one line: a masked or clamped index names live records from elements behind the count)
        uint32_t table = ~0U, reads = 0;
        const auto offset_of = [&](uint32_t k) -> std::optional<uint32_t> {
            reads = 0;
            const auto off = Shader::EvaluateHandleProgram(code, bank, [&](uint32_t binding, uint32_t offset) -> uint32_t {
                table = binding, ++reads;
                return offset;
            }, k);
            return reads == 1 ? off : std::nullopt;
        };
        const auto first = offset_of(0), second = offset_of(1);
        if (!first || !second || *second <= *first) return count;
        const uint32_t off0 = *first, step = *second - off0;
        for (const uint32_t k : {2U, count - 1}) {
            if (k < 2 || k >= count) continue;
            const auto off = offset_of(k);
            if (!off || *off != off0 + k * step) return count;
        }
        if (table >= info.storage_buffers_descriptors.size() || off0 < 16 || off0 - 16 >= step) return count;
        const uint64_t at = base(table);
        if (!at || (at & 15)) return count;   // (the offsets are from the address rounded down to 16)
        const auto& d = info.storage_buffers_descriptors[table];
        uint32_t header[3]{};   // (in one read: of memory not mapped all three are 0, and a capacity of 0 is no table)
        read(at, header, sizeof header);
        return handle_table_live(count, off0, *second, bank(d.cbuf_index, d.cbuf_offset + 8), header[0], header[2]);
    }();
    for (uint32_t k = 0; k < live; k++) out[k] = Shader::EvaluateHandleProgram(code, bank, storage, k).value_or(0U);
    return live;
}

/// Whether texture k of a fragment stage has its handle word where a storage buffer of the same program keeps its address: no handle.
/// The game's water samples each light's texture with a handle read per pixel from the light buffer, and what the translation can't
/// compute falls back to the first constant word on its way, that buffer's address, whose low bits name some unrelated texture that
/// changes as the buffer does
inline bool handle_is_storage_pointer(const Shader::Info& info, const Shader::TextureDescriptor& d, uint32_t k) {
    if (d.handle_program != ~0U) return false;
    if (d.handle_is_pointer_word) return true;
    const uint32_t at = d.cbuf_offset + (k << d.size_shift);
    for (const auto& sb : info.storage_buffers_descriptors) {
        if (sb.cbuf_index != d.cbuf_index) continue;
        for (uint32_t j = 0; j < sb.count; j++) {
            const uint32_t a = sb.cbuf_offset + j * 16;
            if (at >= a && at < a + 8) return true;
        }
    }
    return false;
}

}  // namespace d3d

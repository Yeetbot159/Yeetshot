// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// (longshot) The guest page table's lookup in 32-bit words (spirv_emit_context.cpp table_window, page_load, guest_lookup).
// The table has three windows of guest addresses (page_table_census.h kPageWindows); an address's entry is its 4 KB page,
// numbered after the windows before it. The 64-bit form subtracts each window's base, compares each offset with its size and
// shifts it: on GCN and Intel each of those is two or more instructions, and v_lshrrev_b64 is slow on GCN. Every window starts
// on a multiple of its own size, a power of two of at least 4 GB, so an address's high word alone says whether it is in one
// ((hi & mask) == base_hi), and its entry is ((hi + delta) << 20) | (lo >> 12), the page in the low word (20 bits) below it.
// The page offset is the low word's low 12 bits. spirv_emit_context.cpp emits exactly fast32_lookup's operations, in its
// order; tests/test_guest_page_fast32.py checks it against the 64-bit form at every window's edges and pages.
#include <cstdint>

namespace Shader::Backend::SPIRV {

struct GuestPageWindow {
    uint64_t base, bytes;
};
// (spirv_emit_context.cpp kGuestPagesBase .. kGuestPagesBytes3; page_table_census.h kPageWindows, checked equal by
// tests/test_page_table_census.py)
inline constexpr GuestPageWindow kGuestPageWindows[3] = {
    {0x1000000000ull, 8ull << 30}, {0x7e00000000ull, 8ull << 30}, {0x10000000000ull, 4ull << 30}};

struct GuestPageWindow32 {
    uint32_t mask, base_hi, delta;   // (in: (hi & mask) == base_hi; entry: ((hi + delta) << 20) | (lo >> 12), mod 2^32)
};

constexpr bool fast32_window_ok(const GuestPageWindow& w) {
    return w.bytes >= (1ull << 32) && (w.bytes & (w.bytes - 1)) == 0 && w.base % w.bytes == 0 && (w.base >> 32) < (1ull << 32);
}

constexpr GuestPageWindow32 fast32_window(int i) {
    uint64_t first = 0;   // (the window's first entry: the entries of the windows before it)
    for (int k = 0; k < i; ++k) first += kGuestPageWindows[k].bytes >> 12;
    const GuestPageWindow& w = kGuestPageWindows[i];
    return {static_cast<uint32_t>(~((w.bytes >> 32) - 1)), static_cast<uint32_t>(w.base >> 32),
            static_cast<uint32_t>((first >> 20) - (w.base >> 32))};
}

inline constexpr GuestPageWindow32 kGuestPageWindows32[3] = {fast32_window(0), fast32_window(1), fast32_window(2)};

static_assert(fast32_window_ok(kGuestPageWindows[0]) && fast32_window_ok(kGuestPageWindows[1]) &&
                  fast32_window_ok(kGuestPageWindows[2]),
              "a window the 32-bit lookup cannot take: not 4 GB-aligned to its own power-of-two size");
static_assert(((kGuestPageWindows[0].bytes >> 12) % (1u << 20)) == 0 && ((kGuestPageWindows[1].bytes >> 12) % (1u << 20)) == 0,
              "a window's first entry is not a multiple of 2^20");

struct Fast32Lookup {
    bool in_window;
    uint32_t index;    // (the entry; meaningful where in_window)
    uint32_t offset;   // (the byte in the page)
};

// (the emitted sequence: three window tests on hi, delta chosen by them (the last window's where none holds), one add, shift
// and or)
constexpr Fast32Lookup fast32_lookup(uint32_t lo, uint32_t hi) {
    const GuestPageWindow32* w = kGuestPageWindows32;
    const bool in_a = (hi & w[0].mask) == w[0].base_hi;
    const bool in_b = (hi & w[1].mask) == w[1].base_hi;
    const bool in_c = (hi & w[2].mask) == w[2].base_hi;
    const uint32_t delta = in_a ? w[0].delta : in_b ? w[1].delta : w[2].delta;
    const uint32_t index = ((hi + delta) << 20) | (lo >> 12);
    return {in_a || in_b || in_c, index, lo & 0xfffu};
}

} // namespace Shader::Backend::SPIRV

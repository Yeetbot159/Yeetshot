// (xbox) The game module's page marks: a byte for each 4 KB page of the game's 512 GB window (128 MB), and a bit for each (16 MB)
// (builder/rt/a64_rt.c a64_dirty, a64_gpu_pages). All zeros at the start, and the game writes a few MB of them. Windows gives a
// DLL's zeros memory as they are touched; a module this app loads itself has all of them at once, counted against the console's
// 5 GB. Where they are is in the table the module's runtime reads (builder/rt/a64.h A64Module), found here by its shape, so that a
// game already built need not be built again. No Windows here: xbox/app/test/test_app.cpp runs it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace longshot_xbox {

struct PageMarks {
    uint8_t *dirty = nullptr, *gpu_pages = nullptr;   // null: not found, and nothing is to be done
    size_t dirty_bytes = 0, gpu_bytes = 0;
};

/// The marks of the module mapped at `image`. Only what a section has in the file is looked at, and neither code (read as it runs)
/// nor what is thrown away after the load. More than one table that fits: none, as either could be another thing
inline PageMarks find_page_marks(uint8_t* image, size_t size) {
    const auto u16 = [&](size_t at) { uint16_t v; std::memcpy(&v, image + at, 2); return v; };
    const auto u32 = [&](size_t at) { uint32_t v; std::memcpy(&v, image + at, 4); return v; };
    const auto u64 = [](const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; };
    constexpr size_t kTable = 88;   // (sizeof(A64Module), ABI 2)
    constexpr uint64_t kPages = 0x8000000;   // (A64_DIRTY_PAGES)
    PageMarks out;
    if (size < 0x400) return out;
    const size_t pe = u32(0x3C);
    if (pe > size - 0x200 || u32(pe) != 0x4550) return out;
    const size_t sections = u16(pe + 6), table = pe + 24 + u16(pe + 20);
    if (table > size || sections * 40 > size - table) return out;
    const uint64_t base = (uint64_t)(uintptr_t)image;
    const auto inside = [&](uint64_t p, uint64_t n) { return p >= base && p - base <= size && n <= size - (p - base); };
    const uint64_t head = 2 | (uint64_t)kTable << 32;   // (abi, size)
    for (size_t s = 0; s < sections; s++) {
        const size_t h = table + s * 40;
        const uint32_t virt = u32(h + 8), at = u32(h + 12), raw = u32(h + 16), kind = u32(h + 36);
        if (kind & 0x22000020) continue;   // (code, runs, discarded)
        const size_t n = virt && virt < raw ? virt : raw;
        if (at > size || n > size - at) continue;
        for (size_t i = (8 - (at & 7)) & 7; i + kTable <= n; i += 8) {
            const uint8_t* p = image + at + i;
            if (u64(p) != head || u64(p + 80) != kPages) continue;
            const uint64_t lookup = u64(p + 8), icall = u64(p + 16), dirty = u64(p + 24), gpu = u64(p + 32);
            if (!inside(lookup, 1) || !inside(icall, 1) || !inside(dirty, kPages) || !inside(gpu, kPages / 8)) continue;
            if (dirty < gpu + kPages / 8 && gpu < dirty + kPages) continue;
            if (out.dirty) return {};
            out = {image + (dirty - base), image + (gpu - base), (size_t)kPages, (size_t)(kPages / 8)};
        }
    }
    return out;
}

}  // namespace longshot_xbox

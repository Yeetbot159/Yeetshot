// (longshot) What a DXIL container says its shader needs of the device (its SFI0 part), in words for the log: a device without one
// of them refuses the pipeline with E_INVALIDARG and no reason. No Direct3D here: tests/test_d3d12_narrow_types.py runs it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace d3d {

enum : uint64_t {
    kNeedsDoubles = 0x1,
    kNeedsTypedLoads = 0x800,     // a typed UAV read in more than the 32-bit formats
    kNeedsWaves = 0x4000,
    kNeedsInt64 = 0x8000,
    kNeedsNative16 = 0x40000,     // 16-bit types in arithmetic or in a buffer (8-bit ones too: Mesa widens them to 16)
};

/// The container's feature flags, 0 when it has no such part or is none
inline uint64_t dxil_features(const void* data, size_t size) {
    const uint8_t* const c = (const uint8_t*)data;
    if (!c || size < 32 || std::memcmp(c, "DXBC", 4)) return 0;
    uint32_t parts;
    std::memcpy(&parts, c + 28, 4);
    for (uint32_t i = 0; i < parts && 32 + 4 * ((size_t)i + 1) <= size; i++) {
        uint32_t at;
        std::memcpy(&at, c + 32 + 4 * (size_t)i, 4);
        if ((uint64_t)at + 16 > size || std::memcmp(c + at, "SFI0", 4)) continue;
        uint64_t flags;
        std::memcpy(&flags, c + at + 8, 8);
        return flags;
    }
    return 0;
}

/// The flags' names, a comma between; "nothing special" for none
inline std::string dxil_feature_names(uint64_t flags) {
    static const struct {
        uint64_t bit;
        const char* name;
    } names[] = {{kNeedsDoubles, "doubles"}, {0x4, "UAVs at every stage"}, {0x8, "64 UAVs"}, {0x10, "minimum precision"},
                 {0x20, "double extensions"}, {0x40, "shader extensions"}, {0x100, "tiled resources"}, {0x200, "stencil reference"},
                 {0x400, "inner coverage"}, {kNeedsTypedLoads, "typed loads of more formats"}, {0x1000, "rasterizer ordered views"},
                 {0x2000, "viewport or layer index from any stage"}, {kNeedsWaves, "wave operations"}, {kNeedsInt64, "64-bit integers"},
                 {0x10000, "view instancing"}, {0x20000, "barycentrics"}, {kNeedsNative16, "native 16-bit operations"}};
    std::string out;
    for (const auto& n : names) {
        if (!(flags & n.bit)) continue;
        if (!out.empty()) out += ", ";
        out += n.name;
        flags &= ~n.bit;
    }
    if (flags &= ~(uint64_t)0x2) {   // (0x2: raw buffers in compute shaders, every device's here)
        char b[32];
        size_t n = sizeof b;
        do b[--n] = "0123456789abcdef"[flags & 15], flags >>= 4;
        while (flags);
        out += (out.empty() ? "others 0x" : ", others 0x") + std::string(b + n, sizeof b - n);
    }
    return out.empty() ? "nothing special" : out;
}

}  // namespace d3d

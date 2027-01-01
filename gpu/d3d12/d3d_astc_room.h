// (longshot) The room of the GPU's ASTC decoder (d3d_draw.cpp astc_decode): its buffer in VRAM holds the blocks of the layers it decodes at once. A console
// counts that buffer against the app's 5 GB for as long as it runs, where the game's ASTC textures come one at a time and are mostly small: it begins
// at 4 MB there, and grows for a texture whose one layer is larger. A PC has all of it from the start, as before. Rules only, no Direct3D:
// tests/test_d3d12_astc_room.py runs them.
#pragma once
#include <algorithm>
#include <cstdint>

namespace d3d {

constexpr uint64_t kAstcRunBytes = 32ull << 20;      // (the most blocks astc_decode takes at once)
constexpr uint64_t kAstcConsoleBytes = 4ull << 20;   // (what the buffer begins with where the memory has a limit)

/// The buffer's size at first, and the most of a run of layers that one layer does not make larger
constexpr uint64_t astc_room_first(bool limited) { return limited ? kAstcConsoleBytes : kAstcRunBytes; }

/// How many layers of `chain` bytes each, `stride` apart, go in a run: as many as the first room holds, one at least
constexpr uint32_t astc_layers_a_run(uint64_t chain, uint64_t stride, uint32_t layers, bool limited) {
    const uint64_t room = std::max(astc_room_first(limited), chain);
    return (uint32_t)std::clamp<uint64_t>((room - chain) / std::max<uint64_t>(stride, 1) + 1, 1, std::max(layers, 1u));
}

/// The size the buffer has to have for a run of `bytes`, with `have` now: `have` where that is enough, else the run's in whole MB
constexpr uint64_t astc_room_for(uint64_t have, uint64_t bytes) {
    return bytes <= have ? have : std::min(kAstcRunBytes, (bytes + (1u << 20) - 1) >> 20 << 20);
}

}  // namespace d3d

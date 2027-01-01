// (longshot) A texture-to-buffer copy's way into the game's memory (d3d_texture.cpp copy_t2b): the GPU copies the region into a
// buffer the CPU reads, each row at Direct3D's pitch, and once it is past that the retire thread writes the rows where the game
// asked for them, as the Vulkan back end's vkCmdCopyImageToBuffer lays them out. Needs no Direct3D: tests/test_d3d12_texels_back.py
// runs this file.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace d3d {

struct TexelRows {
    uint64_t dst = 0;         // the game's buffer (a GPU address)
    uint64_t row = 0;         // from one row's start to the next's there: the game's stride, or the rows one after another
    uint64_t packed = 0;      // a row's bytes as the game has it
    uint64_t pitch = 0;       // a row's bytes in the buffer the GPU wrote
    uint64_t image = 0;       // from one image's start to the next's in it (its offset is aligned more than a row's)
    uint32_t rows = 0, images = 0;      // (rows of texels or of blocks; layers, or a volume's slices)
    uint32_t narrow = 0, wide = 0;      // (a 3-component format, held with 4: a texel's bytes as the game has it, and as held; else 0)

    uint64_t held() const { return image * images; }
    /// The game's bytes from the first row's start to the last one's end
    uint64_t span() const { return rows && images ? row * ((uint64_t)rows * images - 1) + packed : 0; }
};

/// The rows at `from` to the game: write(address, bytes, size). What lies between two rows of a stride is not the copy's and stays
template <class Write>
void texels_back(const TexelRows& r, const uint8_t* from, Write&& write) {
    constexpr size_t kPiece = 1 << 20;   // (rows that follow each other go together, some 1 MB at a time)
    const bool together = r.row == r.packed;
    std::vector<uint8_t> piece;
    piece.reserve((size_t)(together ? (r.span() < kPiece ? r.span() : kPiece + r.packed) : r.packed));
    uint64_t at = r.dst;
    const uint64_t n = (uint64_t)r.rows * r.images;
    for (uint64_t y = 0; y < n; y++) {
        const uint8_t* src = from + y / r.rows * r.image + y % r.rows * r.pitch;
        const size_t had = piece.size();
        piece.resize(had + (size_t)r.packed);
        if (r.narrow) {
            for (uint64_t x = 0; x < r.packed / r.narrow; x++) std::memcpy(piece.data() + had + x * r.narrow, src + x * r.wide, r.narrow);
        } else {
            std::memcpy(piece.data() + had, src, (size_t)r.packed);
        }
        if (together && piece.size() < kPiece && y + 1 < n) continue;
        write(at, piece.data(), (uint64_t)piece.size());
        at = r.dst + (y + 1) * r.row;
        piece.clear();
    }
}

}  // namespace d3d

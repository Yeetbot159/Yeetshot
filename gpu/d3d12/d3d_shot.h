// (longshot) The shots' queue and their files (d3d_present.cpp shots_take; docs/d3d12.md section 10): the control bridge's (host/control.c) and
// the mods' (gfx.screenshot). One picture is read back at a time and its PNG is made a row at a time, so that shots keep no more than
// one copy of the picture, however many are asked for: on a console it is part of the 5 GB. No Direct3D call here:
// tests/test_d3d12_shot.py runs it.
#pragma once

#include <dxgiformat.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace d3d {

struct Shot {
    std::string path;
    int64_t after;   // (the first present after this one)
    void (*done)(void* ctx, int64_t present, int ok);
    void* ctx;
};
/// Any thread, and never for longer than a few words take: the game's thread asks for a mod's
class ShotQueue {
public:
    static constexpr size_t kMost = 16;
    /// 0: not taken, as many as are kept wait
    int ask(Shot s) {
        std::lock_guard lk(mu_);
        if (waiting_.size() >= kMost) return 0;
        waiting_.push_back(std::move(s));
        return 1;
    }
    /// The shots this present answers. to_write: with its picture, which is then being written until written(); none meanwhile,
    /// the next present after it has them
    std::vector<Shot> take(int64_t number, bool to_write) {
        std::vector<Shot> due;
        std::lock_guard lk(mu_);
        if (to_write && writing_) return due;
        while (!waiting_.empty() && waiting_.front().after < number) due.push_back(std::move(waiting_.front())), waiting_.pop_front();
        if (to_write && !due.empty()) writing_ = true;
        return due;
    }
    void written() {
        std::lock_guard lk(mu_);
        writing_ = false;
    }

private:
    std::mutex mu_;
    std::deque<Shot> waiting_;
    bool writing_ = false;
};

inline float half_to_float(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 31, man = h & 1023;
    float v;
    if (exp == 0) v = std::ldexp((float)man, -24);
    else if (exp == 31) v = man ? 0.0f : INFINITY;
    else v = std::ldexp((float)(man | 1024), (int)exp - 25);
    return sign ? -v : v;
}
/// A row of the picture, as it was copied in format f, as 8-bit RGB
inline void row_rgb(const uint8_t* row, uint32_t w, DXGI_FORMAT f, uint8_t* out) {
    for (uint32_t x = 0; x < w; x++, out += 3) {
        switch (f) {
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            out[0] = row[x * 4 + 2], out[1] = row[x * 4 + 1], out[2] = row[x * 4];
            break;
        case DXGI_FORMAT_R10G10B10A2_UNORM: {
            uint32_t v;
            std::memcpy(&v, row + x * 4, 4);
            out[0] = (uint8_t)((v & 1023) >> 2), out[1] = (uint8_t)(((v >> 10) & 1023) >> 2), out[2] = (uint8_t)(((v >> 20) & 1023) >> 2);
            break;
        }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            for (int c = 0; c < 3; c++) {
                uint16_t v;
                std::memcpy(&v, row + x * 8 + c * 2, 2);
                out[c] = (uint8_t)(std::clamp(half_to_float(v), 0.0f, 1.0f) * 255.0f + 0.5f);
            }
            break;
        default:
            out[0] = row[x * 4], out[1] = row[x * 4 + 1], out[2] = row[x * 4 + 2];
            break;
        }
    }
}

/// A PNG of 8-bit RGB pixels written to f, its image data in stored (uncompressed) deflate blocks, as the Vulkan back end's shots.
/// row_of(y, out) gives row y's w x 3 bytes; a row and a block of 64 KB are all it holds. false: the file could not be written
template <class Row>
bool png_write(FILE* f, uint32_t w, uint32_t h, Row&& row_of) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    uint32_t crc = 0;
    const auto put = [&](const void* data, size_t n) {   // (within a chunk: counted in its checksum)
        for (size_t i = 0; i < n; i++) crc = table[(crc ^ ((const uint8_t*)data)[i]) & 255] ^ (crc >> 8);
        fwrite(data, 1, n, f);
    };
    const auto word = [](uint32_t v) { return std::array<uint8_t, 4>{(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; };
    const auto begin = [&](const char* type, uint32_t n) { fwrite(word(n).data(), 1, 4, f), crc = 0xFFFFFFFFu, put(type, 4); };
    const auto end = [&] { fwrite(word(~crc).data(), 1, 4, f); };
    static constexpr uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    fwrite(signature, 1, 8, f);
    begin("IHDR", 13);
    static constexpr uint8_t kind[5] = {8, 2, 0, 0, 0};
    put(word(w).data(), 4), put(word(h).data(), 4), put(kind, 5), end();

    constexpr uint64_t kBlock = 65535;
    const uint64_t line = (uint64_t)w * 3 + 1, all = line * h;   // (each row: filter 0, then its pixels)
    const uint64_t blocks = (all + kBlock - 1) / kBlock, chunk = 2 + blocks * 5 + all + 4;
    if (!w || !h || chunk > 0x7FFFFFFF) return false;
    begin("IDAT", (uint32_t)chunk);
    static constexpr uint8_t zlib[2] = {0x78, 0x01};
    put(zlib, 2);
    std::vector<uint8_t> row((size_t)line), block;
    block.reserve((size_t)kBlock);
    uint32_t a = 1, b = 0;
    uint64_t left = all;
    const auto stored = [&] {
        const uint32_t n = (uint32_t)block.size();
        left -= n;
        const uint8_t head[5] = {(uint8_t)(left ? 0 : 1), (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)~n, (uint8_t)(~n >> 8)};
        put(head, 5), put(block.data(), n), block.clear();
    };
    for (uint32_t y = 0; y < h; y++) {
        row_of(y, row.data() + 1);
        for (const uint8_t v : row) a = (a + v) % 65521, b = (b + a) % 65521;
        for (size_t at = 0; at < row.size();) {
            const size_t n = std::min(row.size() - at, (size_t)kBlock - block.size());
            block.insert(block.end(), row.begin() + (ptrdiff_t)at, row.begin() + (ptrdiff_t)(at + n)), at += n;
            if (block.size() == kBlock) stored();
        }
    }
    if (!block.empty()) stored();
    put(word(b << 16 | a).data(), 4), end();
    begin("IEND", 0), end();
    return !ferror(f);
}

}  // namespace d3d

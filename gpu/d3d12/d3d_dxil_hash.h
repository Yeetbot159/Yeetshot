// A DXIL container's hash: the one Windows' own signer (dxil.dll) writes. The runtime of Windows 11 takes the BYPASS value in its
// place, an older one refuses the shader: a Series S's is not known to take it, so there each container gets its real hash.
// Pure: tests/test_d3d12_dxil_hash.py
#pragma once

#include <cstdint>
#include <cstring>

namespace d3d {

/// One MD5 block over state
inline void dxil_md5_block(uint32_t s[4], const uint8_t* p) {
    static const uint32_t k[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1,
        0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453,
        0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942,
        0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
        0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d,
        0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
    static const uint8_t r[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
    uint32_t w[16];
    std::memcpy(w, p, 64);
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) f = (b & c) | (~b & d), g = i;
        else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
        else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) & 15;
        else f = c ^ (b | ~d), g = (7 * i) & 15;
        const uint32_t x = a + f + k[i] + w[g];
        const int n = r[(i >> 4) * 4 + (i & 3)];
        a = d, d = c, c = b;
        b += (x << n) | (x >> (32 - n));
    }
    s[0] += a, s[1] += b, s[2] += c, s[3] += d;
}

/// The hash written into the container dxil[0, size): MD5 over what follows it, but for the last block, which holds the length
/// at both ends. False when it is no container
inline bool dxil_hash(uint8_t* dxil, size_t size) {
    if (size < 32 || std::memcmp(dxil, "DXBC", 4)) return false;
    const uint8_t* p = dxil + 20;   // (after the magic and the hash)
    const size_t n = size - 20, whole = n & ~(size_t)63, rest = n - whole;
    const uint32_t bits = (uint32_t)(n * 8), last = (bits >> 2) | 1;
    uint32_t s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    for (size_t i = 0; i < whole; i += 64) dxil_md5_block(s, p + i);
    uint8_t b[64] = {};
    if (rest >= 56) {
        std::memcpy(b, p + whole, rest);
        b[rest] = 0x80;
        dxil_md5_block(s, b);
        std::memset(b, 0, sizeof b);
    } else {
        std::memcpy(b + 4, p + whole, rest);
        b[4 + rest] = 0x80;
    }
    std::memcpy(b, &bits, 4);
    std::memcpy(b + 60, &last, 4);
    dxil_md5_block(s, b);
    std::memcpy(dxil + 4, s, 16);
    return true;
}

}  // namespace d3d

// (longshot) Texture packs on this back end (d3d_texture_packs.cpp): what a pack's image stands for, its levels, and how much memory
// its images may take. How a texture is known, and the images' books, are the Vulkan back end's (gpu/vk/texture_pack.h). No Direct3D
// call here: tests/test_d3d12_texture_packs.py runs it.
#pragma once

#include <dxgiformat.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace d3d::packs {

/// The sampled format a pack's image stands for (gpu/vk/vk_texture.cpp pack_format): kind 0 none (depth, integers, floats, signed: not
/// what 8 bits a channel stand for), 1 UNORM, 2 sRGB; and how many of R, G, B and A the format has. ASTC is held as RGBA8 here;
/// alpha_one: an X format, which reads its alpha as one
struct PackFormat {
    int kind = 0, channels = 0;
};
inline PackFormat pack_format(DXGI_FORMAT view, bool alpha_one) {
    const int colour = alpha_one ? 3 : 4;
    switch (view) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM_SRGB: case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC7_UNORM_SRGB:
        return {2, colour};
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B5G5R5A1_UNORM: case DXGI_FORMAT_B4G4R4A4_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC7_UNORM:
        return {1, colour};
    case DXGI_FORMAT_B5G6R5_UNORM:
        return {1, 3};
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_BC5_UNORM:
        return {1, 2};
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_BC4_UNORM:
        return {1, 1};
    default:
        return {};
    }
}

/// A view's component mapping for the pack's image: the game's (a D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING made with no swap of R and
/// B: the image is plain RGBA), where a channel the game's format lacks reads as it does there: G and B zero, A one
inline uint32_t pack_mapping(uint32_t game, int channels) {
    for (int i = 0; i < 4; i++) {
        const uint32_t from = game >> (3 * i) & 7;   // (0 to 3: a channel; 4: zero; 5: one)
        if (from > 3 || (int)from < channels) continue;
        game = (game & ~(7u << (3 * i))) | (from == 3 ? 5u : 4u) << (3 * i);
    }
    return game;
}

/// How an image is held: RGBA8, or in blocks of 4 x 4 texels, a quarter of it or an eighth
enum class Held { kRgba8, kBc1, kBc3, kBc4, kBc5 };
inline uint32_t block_bytes(Held h) { return h == Held::kBc1 || h == Held::kBc4 ? 8 : 16; }
/// The format an image held so is made in (typeless: it is seen as UNORM or sRGB, as the texture it stands for is) and viewed in
inline DXGI_FORMAT made_format(Held h) {
    switch (h) {
    case Held::kBc1: return DXGI_FORMAT_BC1_TYPELESS;
    case Held::kBc3: return DXGI_FORMAT_BC3_TYPELESS;
    case Held::kBc4: return DXGI_FORMAT_BC4_TYPELESS;
    case Held::kBc5: return DXGI_FORMAT_BC5_TYPELESS;
    default: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    }
}
inline DXGI_FORMAT view_format(Held h, bool srgb) {
    switch (h) {
    case Held::kBc1: return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
    case Held::kBc3: return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
    case Held::kBc4: return DXGI_FORMAT_BC4_UNORM;   // (a format of one or two channels has no sRGB twin)
    case Held::kBc5: return DXGI_FORMAT_BC5_UNORM;
    default: return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}
/// An image's levels, each half of the one above it, one after another in px (rows with no padding)
struct Chain {
    struct Level {
        uint32_t w, h;
        size_t at;
        uint32_t row, rows;   // (a row's bytes, and how many: of blocks where it is held in them)
    };
    std::vector<uint8_t> px;
    std::vector<Level> levels;
    Held held = Held::kRgba8;
};
/// How many times an image's sides are halved until none is over `most` (at least one texel each)
inline uint32_t halvings(uint32_t w, uint32_t h, uint32_t most) {
    uint32_t n = 0;
    while (std::max(w, h) >> n > std::max(most, 1u)) n++;
    return n;
}
/// The bytes of an image and all its levels
inline uint64_t chain_bytes(uint32_t w, uint32_t h) {
    uint64_t n = 0;
    for (;; w = std::max(1u, w >> 1), h = std::max(1u, h >> 1)) {
        n += (uint64_t)w * h * 4;
        if (w == 1 && h == 1) return n;
    }
}

/// An 8-bit value as light in 16 bits and back: an sRGB image's levels are averaged as light, as a blit averages them
struct Light {
    std::array<uint16_t, 256> light;
    std::vector<uint8_t> code;   // (by the light)
    Light() : code(65536) {
        const auto to_light = [](double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
        for (int i = 0; i < 256; i++) light[(size_t)i] = (uint16_t)std::lround(to_light(i / 255.0) * 65535);
        int c = 0;
        for (int l = 0; l < 65536; l++) {   // (the code whose light is the nearest as it is shown: halfway between two codes)
            while (c < 255 && l / 65535.0 >= to_light((c + 0.5) / 255)) c++;
            code[(size_t)l] = (uint8_t)c;
        }
    }
};

/// (a and b: an axis' two texels of the level above for a texel of this one, `wb` of 65536 the second's share: a linear blit's)
struct Tap {
    uint32_t a, b, wb;
};
inline std::vector<Tap> taps(uint32_t from, uint32_t to) {
    std::vector<Tap> t(to);
    for (uint32_t i = 0; i < to; i++) {
        // (the middle of texel i, less half a texel, in the level above, 16 bits of fraction)
        const int64_t at = ((int64_t)(2 * i + 1) * from * 32768) / to - 32768;
        const int64_t x = std::max<int64_t>(at, 0);
        t[i].a = std::min((uint32_t)(x >> 16), from - 1);
        t[i].b = std::min(t[i].a + 1, from - 1);
        t[i].wb = (uint32_t)(x & 0xFFFF);
    }
    return t;
}
/// A level (tw x th) made of the one above it (w x h): its colours averaged as light when srgb, its alpha as it is
inline void level_make(const uint8_t* from, uint32_t w, uint32_t h, uint8_t* to, uint32_t tw, uint32_t th, bool srgb) {
    static const Light light;
    const std::vector<Tap> tx = taps(w, tw), ty = taps(h, th);
    for (uint32_t y = 0; y < th; y++) {
        const uint8_t* const r0 = from + (size_t)ty[y].a * w * 4;
        const uint8_t* const r1 = from + (size_t)ty[y].b * w * 4;
        for (uint32_t x = 0; x < tw; x++) {
            const uint64_t xb = tx[x].wb, xa = 65536 - xb, yb = ty[y].wb, ya = 65536 - yb;
            const uint8_t* const p[4] = {r0 + (size_t)tx[x].a * 4, r0 + (size_t)tx[x].b * 4, r1 + (size_t)tx[x].a * 4, r1 + (size_t)tx[x].b * 4};
            for (int c = 0; c < 4; c++) {
                const bool lit = srgb && c < 3;
                const auto v = [&](int k) -> uint64_t { return lit ? light.light[p[k][c]] : p[k][c] * 257u; };
                const uint64_t top = v(0) * xa + v(1) * xb, low = v(2) * xa + v(3) * xb;
                const uint64_t mean = (top * ya + low * yb + (1ull << 31)) >> 32;   // (0 to 65535)
                *to++ = lit ? light.code[mean] : (uint8_t)((mean + 128) / 257);
            }
        }
    }
}
/// An image (RGBA8) with all its levels, its sides halved first until none is over `most`
inline Chain chain_make(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t most, bool srgb) {
    Chain c;
    const uint32_t skip = halvings(w, h, most);
    std::vector<uint8_t> above, next;   // (the levels left out: one at a time)
    const uint8_t* top = rgba;
    for (uint32_t i = 0; i < skip; i++) {
        const uint32_t nw = std::max(1u, w >> 1), nh = std::max(1u, h >> 1);
        next.resize((size_t)nw * nh * 4);
        level_make(top, w, h, next.data(), nw, nh, srgb);
        above.swap(next), top = above.data(), w = nw, h = nh;
    }
    c.px.resize((size_t)chain_bytes(w, h));
    std::memcpy(c.px.data(), top, (size_t)w * h * 4);
    c.levels.push_back({w, h, 0, w * 4, h});
    while (w > 1 || h > 1) {
        const Chain::Level up = c.levels.back();
        w = std::max(1u, w >> 1), h = std::max(1u, h >> 1);
        c.levels.push_back({w, h, up.at + (size_t)up.w * up.h * 4, w * 4, h});
        level_make(c.px.data() + up.at, up.w, up.h, c.px.data() + c.levels.back().at, w, h, srgb);
    }
    return c;
}

// ---- blocks: on a console the images are held in them, four times as many under the same ceiling ----

/// 16 values of one channel as a BC4 block: the least and the most, and for each texel the nearest of the eight values between them
inline void bc4_block(const uint8_t v[16], uint8_t out[8]) {
    int lo = 255, hi = 0;
    for (int i = 0; i < 16; i++) lo = std::min<int>(lo, v[i]), hi = std::max<int>(hi, v[i]);
    uint64_t bits = 0;
    if (hi > lo)
        for (int i = 0; i < 16; i++) {
            const int k = ((hi - v[i]) * 14 + (hi - lo)) / (2 * (hi - lo));   // (0 the most, 7 the least)
            bits |= (uint64_t)(k == 0 ? 0 : k == 7 ? 1 : k + 1) << (3 * i);
        }
    out[0] = (uint8_t)hi, out[1] = (uint8_t)lo;
    for (int i = 0; i < 6; i++) out[2 + i] = (uint8_t)(bits >> (8 * i));
}

/// 16 colours (RGBA8, alpha not read) as a BC1 block of four colours: two ends on the line the colours lie along, the two between them,
/// and for each texel the nearest; the ends then moved once to what fits those choices best
inline void bc1_block(const uint8_t px[64], uint8_t out[8]) {
    float mean[3]{}, cov[6]{};
    for (int i = 0; i < 16; i++)
        for (int c = 0; c < 3; c++) mean[c] += px[i * 4 + c] / 16.0f;
    for (int i = 0; i < 16; i++) {
        const float r = px[i * 4] - mean[0], g = px[i * 4 + 1] - mean[1], b = px[i * 4 + 2] - mean[2];
        cov[0] += r * r, cov[1] += r * g, cov[2] += r * b, cov[3] += g * g, cov[4] += g * b, cov[5] += b * b;
    }
    // (the line's direction: the covariance's largest, by repeated products, from its largest row)
    const float rows[3][3] = {{cov[0], cov[1], cov[2]}, {cov[1], cov[3], cov[4]}, {cov[2], cov[4], cov[5]}};
    const int first = cov[0] >= cov[3] && cov[0] >= cov[5] ? 0 : cov[3] >= cov[5] ? 1 : 2;
    float axis[3] = {rows[first][0], rows[first][1], rows[first][2]};
    for (int go = 0; go < 6; go++) {
        float n[3];
        for (int c = 0; c < 3; c++) n[c] = rows[c][0] * axis[0] + rows[c][1] * axis[1] + rows[c][2] * axis[2];
        const float most = std::max({std::fabs(n[0]), std::fabs(n[1]), std::fabs(n[2])});
        if (most < 1e-6f) break;
        for (int c = 0; c < 3; c++) axis[c] = n[c] / most;
    }
    float least = 0, most = 0;
    const float length = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
    if (length > 1e-6f)
        for (int i = 0; i < 16; i++) {
            const float t = ((px[i * 4] - mean[0]) * axis[0] + (px[i * 4 + 1] - mean[1]) * axis[1] + (px[i * 4 + 2] - mean[2]) * axis[2]) / length;
            least = std::min(least, t), most = std::max(most, t);
        }
    const auto packed = [](const float c[3]) {
        const auto of = [](float v, int top) { return (uint16_t)std::clamp((int)std::lround(v * (float)top / 255.0f), 0, top); };
        return (uint16_t)(of(c[0], 31) << 11 | of(c[1], 63) << 5 | of(c[2], 31));
    };
    struct Fit {
        uint16_t c0 = 0, c1 = 0;
        uint32_t bits = 0;
        int error = 0;
    };
    const auto fit = [&px](uint16_t c0, uint16_t c1) {
        if (c0 < c1) std::swap(c0, c1);   // (the first the larger: four colours, and no transparent one)
        Fit f{c0, c1, 0, 0};
        int p[4][3];
        const uint16_t ends[2] = {c0, c1};
        for (int k = 0; k < 2; k++) {
            const int r = ends[k] >> 11, g = ends[k] >> 5 & 63, b = ends[k] & 31;
            p[k][0] = r << 3 | r >> 2, p[k][1] = g << 2 | g >> 4, p[k][2] = b << 3 | b >> 2;
        }
        for (int c = 0; c < 3; c++) p[2][c] = (2 * p[0][c] + p[1][c]) / 3, p[3][c] = (p[0][c] + 2 * p[1][c]) / 3;
        for (int i = 0; i < 16; i++) {
            int best = 0, at = 1 << 30;
            for (int k = 0; k < (c0 == c1 ? 1 : 4); k++) {
                int d = 0;
                for (int c = 0; c < 3; c++) d += (px[i * 4 + c] - p[k][c]) * (px[i * 4 + c] - p[k][c]);
                if (d < at) at = d, best = k;
            }
            f.bits |= (uint32_t)best << (2 * i), f.error += at;
        }
        return f;
    };
    float a[3], b[3];
    for (int c = 0; c < 3; c++) a[c] = mean[c] + axis[c] * most, b[c] = mean[c] + axis[c] * least;
    Fit f = fit(packed(a), packed(b));
    if (f.error && f.c0 != f.c1) {   // (least squares: each texel is so many thirds of one end and the rest of the other)
        constexpr float kShare[4] = {1.0f, 0.0f, 2 / 3.0f, 1 / 3.0f};
        float aa = 0, ab = 0, bb = 0, ax[3]{}, bx[3]{};
        for (int i = 0; i < 16; i++) {
            const float s = kShare[f.bits >> (2 * i) & 3], t = 1 - s;
            aa += s * s, ab += s * t, bb += t * t;
            for (int c = 0; c < 3; c++) ax[c] += s * px[i * 4 + c], bx[c] += t * px[i * 4 + c];
        }
        const float det = aa * bb - ab * ab;
        if (std::fabs(det) > 1e-3f) {
            for (int c = 0; c < 3; c++) a[c] = (ax[c] * bb - bx[c] * ab) / det, b[c] = (bx[c] * aa - ax[c] * ab) / det;
            if (const Fit g = fit(packed(a), packed(b)); g.error < f.error) f = g;
        }
    }
    out[0] = (uint8_t)f.c0, out[1] = (uint8_t)(f.c0 >> 8), out[2] = (uint8_t)f.c1, out[3] = (uint8_t)(f.c1 >> 8);
    for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(f.bits >> (8 * i));
}

/// The blocks an image (RGBA8, all its levels) is held in for a format of so many channels: a channel each where the format has one
/// or two (a mask, a normal map's X and Y), the colour alone where no texel of it is transparent. Not where its sides are no whole
/// blocks: D3D12 makes no such texture on every device
inline Held blocks_for(const Chain& c, int channels) {
    if (c.levels.empty() || c.levels[0].w % 4 || c.levels[0].h % 4) return Held::kRgba8;
    if (channels <= 2) return channels == 1 ? Held::kBc4 : Held::kBc5;
    const size_t top = (size_t)c.levels[0].w * c.levels[0].h;
    bool opaque = true;
    for (size_t i = 0; opaque && channels == 4 && i < top; i++) opaque = c.px[i * 4 + 3] == 255;
    return opaque ? Held::kBc1 : Held::kBc3;
}
inline Chain blocks_make(const Chain& from, Held held) {
    Chain c;
    c.held = held;
    const uint32_t each = block_bytes(held);
    size_t n = 0;
    for (const Chain::Level& l : from.levels) {
        const uint32_t across = (l.w + 3) / 4, down = (l.h + 3) / 4;
        c.levels.push_back({l.w, l.h, n, across * each, down});
        n += (size_t)across * down * each;
    }
    c.px.resize(n);
    uint8_t* out = c.px.data();
    for (const Chain::Level& l : from.levels)
        for (uint32_t y = 0; y < l.h; y += 4)
            for (uint32_t x = 0; x < l.w; x += 4, out += each) {
                uint8_t px[64], one[4][16];
                for (uint32_t i = 0; i < 16; i++) {   // (past the edge of a level smaller than a block: its last texels again)
                    const size_t at = (size_t)std::min(y + i / 4, l.h - 1) * l.w + std::min(x + i % 4, l.w - 1);
                    std::memcpy(px + i * 4, from.px.data() + l.at + at * 4, 4);
                    for (int k = 0; k < 4; k++) one[k][i] = px[i * 4 + (uint32_t)k];
                }
                switch (held) {
                case Held::kBc1: bc1_block(px, out); break;
                case Held::kBc3: bc4_block(one[3], out), bc1_block(px, out + 8); break;
                case Held::kBc4: bc4_block(one[0], out); break;
                case Held::kBc5: bc4_block(one[0], out), bc4_block(one[1], out + 8); break;
                case Held::kRgba8: break;
                }
            }
    return c;
}

/// What the packs' images may take. On a console the game, the renderer and these share 5 GB (RX_D3D12_HARD_LIMIT_MB): `held` is
/// all of them, decoded or on the GPU, and no image is over `side`. 0 held: no ceiling of their own (the textures' budget counts them)
struct Most {
    uint64_t held = 0;
    uint32_t side = 0;
    uint64_t decoded = 0;   // (decoded and not on the GPU yet)
    uint64_t frame = 0;     // (given to the GPU in one frame)
    bool blocks = false;    // (held in blocks: blocks_for)
};
inline Most most_of(uint64_t limit_mb, int asked_mb, uint32_t largest) {
    Most m = limit_mb ? Most{96ull << 20, 1024, 16ull << 20, 8ull << 20, true} : Most{0, largest, 256ull << 20, 64ull << 20, false};
    if (asked_mb > 0) m.held = (uint64_t)asked_mb << 20;
    return m;
}
/// The largest side an image is decoded at now, 0: none (asked again later). The game side's decoder holds the file, its rows and its
/// texels at once, for a PNG of `side` some 3 x side x side x 4 bytes, and what is left under the limit has to hold them beside what a
/// pipeline takes meanwhile
constexpr uint64_t kBesideMb = 96;
constexpr uint32_t kConsoleSide = 4096;
inline uint32_t side_now(uint64_t used_mb, uint64_t limit_mb, uint32_t largest) {
    if (!limit_mb) return largest;
    for (uint32_t side = std::min(largest, kConsoleSide); side >= 2048; side /= 2)
        if (used_mb + ((uint64_t)side * side * 12 >> 20) + kBesideMb <= limit_mb) return side;
    return 0;
}
/// Whether one more image fits under the ceiling: as large as it may be, its size not known before it is decoded
inline bool one_more(uint64_t held, const Most& m) { return !m.held || held + chain_bytes(m.side, m.side) <= m.held; }

}  // namespace d3d::packs

// (tests/test_d3d12_texture_packs.py builds and runs it) The pure parts of Direct3D 12's texture packs
#include <cstdio>
#include <cstdlib>

#include "d3d_texture_packs_plan.h"
using namespace d3d::packs;

static int failures = 0;
#define CHECK(x) do { if (!(x)) std::printf("line %d: %s\n", __LINE__, #x), failures++; } while (0)

static uint32_t mapping(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 3 | b << 6 | a << 9 | 1u << 12; }

/// A BC4 block as a GPU reads it
static void bc4_read(const uint8_t b[8], uint8_t out[16]) {
    int v[8] = {b[0], b[1]};
    for (int k = 1; k < 7; k++) v[k + 1] = b[0] > b[1] ? ((7 - k) * b[0] + k * b[1]) / 7 : k < 5 ? ((5 - k) * b[0] + k * b[1]) / 5 : k == 5 ? 0 : 255;
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= (uint64_t)b[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)v[bits >> (3 * i) & 7];
}
/// A BC1 block as a GPU reads it, its alpha too
static void bc1_read(const uint8_t b[8], uint8_t out[64]) {
    const int c[2] = {b[0] | b[1] << 8, b[2] | b[3] << 8};
    int p[4][4];
    for (int k = 0; k < 2; k++) {
        const int r = c[k] >> 11, g = c[k] >> 5 & 63, l = c[k] & 31;
        p[k][0] = r << 3 | r >> 2, p[k][1] = g << 2 | g >> 4, p[k][2] = l << 3 | l >> 2, p[k][3] = 255;
    }
    for (int i = 0; i < 4; i++) {
        p[2][i] = c[0] > c[1] ? (2 * p[0][i] + p[1][i]) / 3 : (p[0][i] + p[1][i]) / 2;
        p[3][i] = c[0] > c[1] ? (p[0][i] + 2 * p[1][i]) / 3 : 0;
    }
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 4; k++) out[i * 4 + k] = (uint8_t)p[b[4 + i / 4] >> (2 * (i % 4)) & 3][k];
}

static Chain image(uint32_t w, uint32_t h, uint32_t (*at)(uint32_t, uint32_t), uint32_t most = 8192, bool srgb = false) {
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t v = at(x, y);
            for (int c = 0; c < 4; c++) px[((size_t)y * w + x) * 4 + (size_t)c] = (uint8_t)(v >> (8 * c));
        }
    return chain_make(px.data(), w, h, most, srgb);
}
static uint32_t texel(const Chain& c, size_t level, uint32_t x, uint32_t y) {
    const uint8_t* p = c.px.data() + c.levels[level].at + ((size_t)y * c.levels[level].w + x) * 4;
    return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16) | (uint32_t)p[3] << 24;
}
/// The blocks read back as a GPU does, against the image they were made of: the largest mean squared difference of a channel in the
/// first `levels` (a small one holds a whole image's colours in a block or two)
static double worst(const Chain& from, const Chain& b, int channels, size_t levels = 1) {
    double most = 0;
    for (size_t l = 0; l < levels; l++) {
        const Chain::Level &a = from.levels[l], &q = b.levels[l];
        double sum[4]{};
        for (uint32_t y = 0; y < a.h; y++)
            for (uint32_t x = 0; x < a.w; x++) {
                const uint8_t* const at = b.px.data() + q.at + (size_t)(y / 4) * q.row + (size_t)(x / 4) * block_bytes(b.held);
                const uint32_t i = y % 4 * 4 + x % 4;
                uint8_t got[4] = {0, 0, 0, 255}, one[16], colours[64];
                if (b.held == Held::kBc4 || b.held == Held::kBc5) {
                    bc4_read(at, one), got[0] = one[i];
                    if (b.held == Held::kBc5) bc4_read(at + 8, one), got[1] = one[i];
                } else {
                    bc1_read(at + (b.held == Held::kBc3 ? 8 : 0), colours);
                    for (int c = 0; c < 4; c++) got[c] = colours[i * 4 + (uint32_t)c];
                    if (b.held == Held::kBc3) bc4_read(at, one), got[3] = one[i];
                }
                const uint32_t want = texel(from, l, x, y);
                for (int c = 0; c < channels; c++) {
                    const double d = (double)got[c] - (double)(want >> (8 * c) & 255);
                    sum[c] += d * d;
                }
            }
        for (int c = 0; c < channels; c++) most = std::max(most, sum[c] / (a.w * a.h));
    }
    return most;
}

int main() {
    // what an image stands for: colours of 8 bits a channel and fewer, and how many channels the format has
    const auto is = [](DXGI_FORMAT f, bool one, int kind, int channels) {
        const PackFormat p = pack_format(f, one);
        return p.kind == kind && (!kind || p.channels == channels);
    };
    CHECK(is(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, false, 2, 4) && is(DXGI_FORMAT_BC7_UNORM_SRGB, false, 2, 4) && is(DXGI_FORMAT_BC1_UNORM_SRGB, true, 2, 3));
    CHECK(is(DXGI_FORMAT_R8G8B8A8_UNORM, false, 1, 4) && is(DXGI_FORMAT_B5G6R5_UNORM, false, 1, 3) && is(DXGI_FORMAT_R10G10B10A2_UNORM, false, 1, 4));
    CHECK(is(DXGI_FORMAT_BC5_UNORM, false, 1, 2) && is(DXGI_FORMAT_R8G8_UNORM, false, 1, 2) && is(DXGI_FORMAT_BC4_UNORM, false, 1, 1) && is(DXGI_FORMAT_R8_UNORM, false, 1, 1));
    for (const DXGI_FORMAT f : {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_R8G8B8A8_UINT,
                                DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_BC5_SNORM, DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R32_FLOAT})
        CHECK(!pack_format(f, false).kind);
    // the view: the game's swizzle, and a channel its format lacks reads as it does there
    CHECK(pack_mapping(mapping(0, 1, 2, 3), 4) == mapping(0, 1, 2, 3) && pack_mapping(mapping(2, 1, 0, 5), 4) == mapping(2, 1, 0, 5));
    CHECK(pack_mapping(mapping(0, 1, 2, 3), 3) == mapping(0, 1, 2, 5) && pack_mapping(mapping(0, 1, 2, 3), 2) == mapping(0, 1, 4, 5));
    CHECK(pack_mapping(mapping(0, 0, 0, 0), 1) == mapping(0, 0, 0, 0) && pack_mapping(mapping(3, 2, 1, 4), 1) == mapping(5, 4, 4, 4));

    // the levels: each half of the one above, down to one texel, and no side over the most
    const Chain big = image(300, 70, [](uint32_t x, uint32_t y) { return x % 256 | (y * 3) << 8 | 0x80000000u; });
    CHECK(big.levels.size() == 9 && big.levels[1].w == 150 && big.levels[1].h == 35 && big.levels[3].w == 37 && big.levels[3].h == 8 && big.levels[8].w == 1 && big.levels[8].h == 1);
    CHECK(big.levels[6].w == 4 && big.levels[6].h == 1 && big.px.size() == chain_bytes(300, 70) && big.levels[2].at == (300 * 70 + 150 * 35) * 4);
    CHECK(big.levels[1].row == 600 && big.levels[1].rows == 35 && texel(big, 0, 299, 69) == (43u | 207u << 8 | 0x80000000u));
    CHECK(halvings(4096, 1024, 1024) == 2 && halvings(1024, 8, 1024) == 0 && halvings(1025, 8, 1024) == 1 && halvings(8, 4096, 1024) == 2);
    const Chain cut = image(300, 70, [](uint32_t x, uint32_t y) { return x % 256 | (y * 3) << 8 | 0x80000000u; }, 64);
    CHECK(cut.levels.size() == 6 && cut.levels[0].w == 37 && cut.levels[0].h == 8);
    for (size_t l = 0; l < cut.levels.size(); l++)   // (the same as the ones of the whole image)
        CHECK(!std::memcmp(cut.px.data() + cut.levels[l].at, big.px.data() + big.levels[l + 3].at, (size_t)cut.levels[l].w * cut.levels[l].h * 4));
    // (a square of four: their mean, as numbers and as light; alpha is never light)
    const auto checks = [](uint32_t x, uint32_t y) { return (x + y) % 2 ? 0xFFFFFFFFu : 0u; };
    CHECK(texel(image(2, 2, checks), 1, 0, 0) == 0x80808080u && texel(image(2, 2, checks, 8192, true), 1, 0, 0) == 0x80BCBCBCu);
    const auto flat = [](uint32_t, uint32_t) { return 0x07330A01u; };
    for (const bool srgb : {false, true}) {   // (one colour stays what it is, a dark one's too, at odd sizes)
        const Chain c = image(37, 5, flat, 8192, srgb);
        for (size_t l = 0; l < c.levels.size(); l++) CHECK(texel(c, l, 0, 0) == 0x07330A01u && texel(c, l, c.levels[l].w - 1, c.levels[l].h - 1) == 0x07330A01u);
    }
    for (uint32_t v = 0; v < 256; v++) {
        uint8_t px[16], out[4];
        std::memset(px, (int)v, sizeof px);
        level_make(px, 2, 2, out, 1, 1, true);
        CHECK(out[0] == v && out[3] == v);
    }
    const Chain ramp = image(5, 1, [](uint32_t x, uint32_t) { return x * 50; });   // (an odd size: half as many, spread over all of it)
    CHECK(ramp.levels[1].w == 2 && (texel(ramp, 1, 0, 0) & 255) == 38 && (texel(ramp, 1, 1, 0) & 255) == 163);

    // blocks: by the channels, and by whether a texel is transparent; no whole blocks: as it is
    const auto slope = [](uint32_t x, uint32_t y) { return x * 2 | (y * 2) << 8 | (255 - x - y) << 16 | (255 - x) << 24; };
    const auto opaque = [](uint32_t x, uint32_t y) { return x * 2 | (y * 2) << 8 | (255 - x - y) << 16 | 0xFF000000u; };
    const Chain clear = image(128, 64, slope), solid = image(128, 64, opaque);
    CHECK(blocks_for(clear, 1) == Held::kBc4 && blocks_for(clear, 2) == Held::kBc5 && blocks_for(clear, 3) == Held::kBc1);
    CHECK(blocks_for(clear, 4) == Held::kBc3 && blocks_for(solid, 4) == Held::kBc1 && blocks_for(big, 4) == Held::kRgba8 && blocks_for(image(70, 300, opaque), 4) == Held::kRgba8 && blocks_for(image(300, 72, opaque), 4) == Held::kBc1);
    CHECK(made_format(Held::kBc3) == DXGI_FORMAT_BC3_TYPELESS && view_format(Held::kBc3, true) == DXGI_FORMAT_BC3_UNORM_SRGB && view_format(Held::kBc1, false) == DXGI_FORMAT_BC1_UNORM);
    CHECK(made_format(Held::kRgba8) == DXGI_FORMAT_R8G8B8A8_TYPELESS && view_format(Held::kRgba8, true) == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    CHECK(made_format(Held::kBc5) == DXGI_FORMAT_BC5_TYPELESS && view_format(Held::kBc4, true) == DXGI_FORMAT_BC4_UNORM);
    for (const Held h : {Held::kBc1, Held::kBc3, Held::kBc4, Held::kBc5}) {
        const Chain b = blocks_make(clear, h);
        CHECK(b.held == h && b.levels.size() == clear.levels.size() && b.levels[0].row == 32 * block_bytes(h) && b.levels[0].rows == 16);
        CHECK(b.levels.back().rows == 1 && b.levels.back().row == block_bytes(h) && b.levels.back().at + block_bytes(h) == b.px.size());
        const double off = worst(clear, b, h == Held::kBc4 ? 1 : h == Held::kBc5 ? 2 : h == Held::kBc1 ? 3 : 4);
        std::printf("blocks %d: %.2f\n", (int)h, off);
        CHECK(off < (h == Held::kBc4 || h == Held::kBc5 ? 0.3 : 4.1) && worst(clear, b, h == Held::kBc4 ? 1 : h == Held::kBc5 ? 2 : 3, 2) < 25);
    }
    const Chain white = blocks_make(image(4, 4, [](uint32_t, uint32_t) { return 0xFFFFFFFFu; }), Held::kBc1);
    CHECK(worst(image(4, 4, [](uint32_t, uint32_t) { return 0xFFFFFFFFu; }), white, 4) == 0);
    // (two colours in a block are both there, in every order)
    for (const uint32_t other : {0xFF0000FFu, 0xFFFF0000u, 0xFF00FF00u, 0xFF000000u}) {
        static uint32_t two;
        two = other;
        const Chain c = image(4, 4, [](uint32_t x, uint32_t y) { return (x ^ y) & 2 ? two : 0xFFFFFFFFu; });
        CHECK(worst(c, blocks_make(c, Held::kBc1), 4) == 0);
    }
    srand(1);
    const Chain noise = image(64, 64, [](uint32_t, uint32_t) { return (uint32_t)(rand() & 255) | (uint32_t)(rand() & 255) << 8 | (uint32_t)(rand() & 255) << 16 | 255u << 24; });
    const Chain rough = blocks_make(noise, Held::kBc1);
    CHECK(worst(noise, blocks_make(noise, Held::kBc4), 1) < 90);   // (eight values over nearly all of 0 to 255)
    CHECK(worst(noise, rough, 4) < 3200);   // (255^2 / 12 = 5400 for one colour a block: what the blocks do not hold of pure noise)

    // the memory: on a console a ceiling, whatever the images are; on a PC the textures' budget
    const Most console = most_of(5024, -1, 8192), pc = most_of(0, -1, 8192);
    CHECK(console.held == 96ull << 20 && console.side == 1024 && console.blocks && console.decoded <= 16ull << 20 && console.frame <= 8ull << 20);
    CHECK(most_of(5024, 0, 8192).held == 96ull << 20);   // (0 never means no ceiling there)
    CHECK(!pc.held && pc.side == 8192 && !pc.blocks && most_of(0, 300, 8192).held == 300ull << 20 && most_of(5024, 24, 8192).held == 24ull << 20);
    uint64_t held = 0;
    int images = 0;
    for (; one_more(held, console); images++) held += chain_bytes(1024, 1024);   // (the largest there are, in no blocks)
    CHECK(held <= console.held && images >= 16);
    for (held = 0, images = 0; one_more(held, console); images++) held += blocks_make(image(256, 256, slope), Held::kBc3).px.size() * 16;
    CHECK(held <= console.held && images >= 60);
    CHECK(one_more(1ull << 40, pc));
    // (the decoding: the file, its rows and its texels at once, beside what a pipeline takes)
    CHECK(side_now(9999, 0, 8192) == 8192 && side_now(3000, 5024, 8192) == 4096 && side_now(4736, 5024, 8192) == 4096 && side_now(4737, 5024, 8192) == 2048);
    CHECK(side_now(4880, 5024, 8192) == 2048 && side_now(4881, 5024, 8192) == 0 && side_now(5024, 5024, 8192) == 0);
    std::printf(failures ? "FAILED\n" : "ok\n");
    return failures != 0;
}

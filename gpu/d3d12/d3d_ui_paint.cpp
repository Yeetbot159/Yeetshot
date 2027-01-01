// (longshot) The Direct3D 12 painter's CPU geometry: a port of gpu/vk/vk_paint.cpp's paint::List and Font, from the
// same shared source, with D3D12 textures and upload. The game side now owns the Insert menu and the mods' UI; this
// file draws the list it makes (gpu/vk/ui_draw.h) over the swapchain buffer. The GPU half is in d3d_ui_paint_gpu.inc.
#include "d3d_ui_paint.h"
#include "d3d_hdr.h"   // (hdr_white)
#include "d3d_recorder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "vk_game_font.h"     // (the game's font files; stb_truetype, a static copy)
#include "../vk/vk_ui_fonts.h"

// (builder/crates/build-compile/src/generated: the bundled fonts)
extern const unsigned longshot_font_body_size, longshot_font_strong_size, longshot_font_heading_size;
extern const unsigned char longshot_font_body[], longshot_font_strong[], longshot_font_heading[];

namespace mkwvk::paint {

using ::d3d::logf;

struct Texture {
    int w = 0, h = 0;
    Format format = Format::kRgba8;
    bool kept = false;                 // (its pixels stay for updates: UI's pages, the glyph atlas)
    std::vector<unsigned char> pixels;  // (until it is up; a kept one's always)
    struct Rect { int x, y, w, h; };
    std::vector<Rect> updates;          // (a kept one's rects changed since its last upload)
    bool up = false;                    // (made on the GPU: its SRV is live)
    ID3D12Resource* res = nullptr;      // (a committed texture, RGBA8: coverage is expanded to white with alpha)
    UINT slot = ~0u;                    // (its place in the overlay heap)
    int bpp() const { return format == Format::kAlpha8 ? 1 : 4; }
};

namespace {

// ---- the glyph atlas: an Alpha8 texture, a 2 x 2 white block at its top left, shelves of glyphs ----
constexpr int kAtlas = 2048;
Texture atlas_tex;
int shelf_x = 4, shelf_y = 0, shelf_h = 0;
bool atlas_full_told = false;
bool atlas_made = false;
void atlas_init() {
    if (atlas_made) return;
    atlas_made = true;
    atlas_tex.w = atlas_tex.h = kAtlas, atlas_tex.format = Format::kAlpha8, atlas_tex.kept = true;
    atlas_tex.pixels.assign((size_t)kAtlas * kAtlas, 0);
    for (int y = 0; y < 2; y++)
        for (int x = 0; x < 2; x++) atlas_tex.pixels[(size_t)y * kAtlas + x] = 255;
}
/// Room for a w x h glyph (a texel apart from the others): its top left, or false when the atlas is full
bool atlas_place(int w, int h, int* x, int* y) {
    atlas_init();
    if (shelf_x + w + 1 > kAtlas) shelf_y += shelf_h + 1, shelf_x = 4, shelf_h = 0;
    if (shelf_y + h + 1 > kAtlas || w + 1 > kAtlas) {
        if (!atlas_full_told) atlas_full_told = true, logf("d3d12: ui: the glyph atlas is full: some letters not drawn");
        return false;
    }
    *x = shelf_x, *y = shelf_y;
    shelf_x += w + 1, shelf_h = std::max(shelf_h, h);
    return true;
}
void mark(Texture& t, int x, int y, int w, int h) {
    if (t.up) t.updates.push_back({x, y, w, h});
}

uint32_t utf8_next(const char*& p, const char* end) {
    const unsigned char c = (unsigned char)*p;
    int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
    if (n < 0) { p++; return 0xFFFD; }
    uint32_t v = n == 0 ? c : n == 1 ? c & 0x1F : n == 2 ? c & 0x0F : c & 0x07;
    p++;
    for (int i = 0; i < n; i++) {
        if (p >= end || ((unsigned char)*p & 0xC0) != 0x80) return 0xFFFD;
        v = v << 6 | ((unsigned char)*p & 0x3F), p++;
    }
    return v;
}

} // namespace

// ---- fonts ----
struct Glyph {
    float x0, y0, x1, y1;   // (its box from the pen, the baseline at y 0)
    float u0, v0, u1, v1;
    float advance;
    bool visible;
};
struct Font::Impl {
    std::vector<stbtt_fontinfo> faces;   // (the first, then those merged in)
    std::unordered_map<uint64_t, Glyph> glyphs;   // (by size in 64ths of a pixel and code point)
    std::unordered_map<uint32_t, float> ascents;
    /// The face that has c, and its glyph's index (the first face's ? when none has it)
    int face_of(uint32_t c, int* index) const {
        for (size_t i = 0; i < faces.size(); i++)
            if (int g = stbtt_FindGlyphIndex(&faces[i], (int)c)) return *index = g, (int)i;
        *index = faces.empty() ? 0 : stbtt_FindGlyphIndex(&faces[0], '?');
        return 0;
    }
    const Glyph& glyph(float px, uint32_t c) {
        const uint32_t size = (uint32_t)std::lround(px * 64.0f);
        const uint64_t key = (uint64_t)size << 32 | c;
        if (const auto it = glyphs.find(key); it != glyphs.end()) return it->second;
        Glyph g{};
        int index = 0;
        const int f = face_of(c, &index);
        const stbtt_fontinfo& face = faces[(size_t)f];
        const float scale = stbtt_ScaleForPixelHeight(&face, size / 64.0f);
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(&face, index, &adv, &lsb);
        g.advance = adv * scale;
        int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
        stbtt_GetGlyphBitmapBox(&face, index, scale, scale, &ix0, &iy0, &ix1, &iy1);
        const int w = ix1 - ix0, h = iy1 - iy0;
        int ax = 0, ay = 0;
        if (w > 0 && h > 0 && !stbtt_IsGlyphEmpty(&face, index) && atlas_place(w, h, &ax, &ay)) {
            stbtt_MakeGlyphBitmap(&face, &atlas_tex.pixels[(size_t)ay * kAtlas + ax], w, h, kAtlas, scale, scale, index);
            mark(atlas_tex, ax, ay, w, h);
            g.x0 = (float)ix0, g.y0 = (float)iy0, g.x1 = (float)ix1, g.y1 = (float)iy1;
            g.u0 = (float)ax / kAtlas, g.v0 = (float)ay / kAtlas, g.u1 = (float)(ax + w) / kAtlas, g.v1 = (float)(ay + h) / kAtlas;
            g.visible = true;
        }
        return glyphs.emplace(key, g).first->second;
    }
};

Font::Font(const unsigned char* data, size_t size) : impl(new Impl) { merge(data, size); }
Font::~Font() { delete impl; }
void Font::merge(const unsigned char* data, size_t size) {
    if (!data || size < 12) return;
    const int at = stbtt_GetFontOffsetForIndex(data, 0);
    stbtt_fontinfo info{};
    if (at < 0 || !stbtt_InitFont(&info, data, at)) return;
    impl->faces.push_back(info);
    impl->glyphs.clear();   // (a letter drawn as ? before may have its own glyph now)
}
bool Font::ok() const { return !impl->faces.empty(); }
bool Font::has(uint32_t c) const {
    for (const stbtt_fontinfo& f : impl->faces)
        if (stbtt_FindGlyphIndex(&f, (int)c)) return true;
    return false;
}
float Font::ascent(float px) const {
    if (impl->faces.empty()) return px * 0.8f;
    const uint32_t key = (uint32_t)std::lround(px * 64.0f);
    if (const auto it = impl->ascents.find(key); it != impl->ascents.end()) return it->second;
    int a = 0, d = 0, g = 0;
    stbtt_GetFontVMetrics(&impl->faces[0], &a, &d, &g);
    const float v = std::ceil(a * stbtt_ScaleForPixelHeight(&impl->faces[0], key / 64.0f));
    impl->ascents[key] = v;
    return v;
}
const char* Font::CalcWordWrapPosition(float px, const char* t, const char* end, float wrap) {
    if (!end) end = t + strlen(t);
    if (wrap <= 0 || impl->faces.empty()) return end;
    float x = 0, word_start_x = 0;
    const char* last_break = nullptr;
    bool in_word = false;
    for (const char* p = t; p < end;) {
        const char* at = p;
        const uint32_t c = utf8_next(p, end);
        if (c == '\n') return at;
        const float adv = impl->glyph(px, c).advance;
        const bool space = c == ' ' || c == '\t';
        if (space) {
            if (in_word) last_break = at, in_word = false;
        } else {
            if (!in_word) word_start_x = x, in_word = true;
            if (x + adv > wrap && at != t) return last_break ? last_break : at;
        }
        x += adv;
        (void)word_start_x;
    }
    return end;
}
Vec2 Font::CalcTextSizeA(float px, float, float wrap, const char* t, const char* end) {
    if (!end) end = t + strlen(t);
    float widest = 0, x = 0;
    int lines = 1;
    const char* line_end = wrap > 0 ? CalcWordWrapPosition(px, t, end, wrap) : nullptr;
    for (const char* p = t; p < end;) {
        if (line_end && p >= line_end) {
            widest = std::max(widest, x), x = 0, lines++;
            while (p < end && (*p == ' ' || *p == '\t')) p++;
            if (p < end && *p == '\n') p++;
            line_end = CalcWordWrapPosition(px, p, end, wrap);
            continue;
        }
        const uint32_t c = utf8_next(p, end);
        if (c == '\n') {
            widest = std::max(widest, x), x = 0, lines++;
            if (wrap > 0) line_end = CalcWordWrapPosition(px, p, end, wrap);
            continue;
        }
        if (c == '\r') continue;
        x += impl->glyph(px, c).advance;
    }
    return Vec2(std::max(widest, x), px * (float)lines);
}

// ---- the lists ----
namespace {
bool same(const Vec4& a, const Vec4& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }
int circle_segments(float r) {
    if (r <= 0) return 4;
    const float e = std::min(0.30f, r);
    int n = (int)std::ceil(3.14159265f / std::acos(1 - e / r));
    n = (n + 1) / 2 * 2;
    return std::clamp(n, 4, 512);
}
} // namespace

void List::reset(float w, float h) {
    VtxBuffer.clear(), IdxBuffer.clear(), CmdBuffer.clear(), Gradients.clear();
    _VtxCurrentIdx = 0, gradient_ = -1;
    full_ = Vec4{0, 0, w, h};
    clips_.assign(1, full_);
    texs_.assign(1, nullptr);
    CmdBuffer.push_back(Cmd{full_, nullptr, 0, 0});
}
void List::header() {
    Cmd& last = CmdBuffer.v.back();
    const Vec4& clip = clips_.back();
    Texture* tex = texs_.back();
    if (last.ElemCount == 0) {
        last.ClipRect = clip, last.tex = tex, last.gradient = gradient_;
        // (the one before: the same header again, as after a pop, joins it)
        if (CmdBuffer.Size >= 2) {
            Cmd& prev = CmdBuffer.v[(size_t)CmdBuffer.Size - 2];
            if (same(prev.ClipRect, clip) && prev.tex == tex && prev.gradient == gradient_ &&
                prev.IdxOffset + prev.ElemCount == last.IdxOffset)
                CmdBuffer.v.pop_back(), CmdBuffer.Size--;
        }
        return;
    }
    if (same(last.ClipRect, clip) && last.tex == tex && last.gradient == gradient_) return;
    CmdBuffer.push_back(Cmd{clip, tex, (uint32_t)IdxBuffer.Size, 0, gradient_, VtxBuffer.Size});
}
void List::PushClipRect(Vec2 a, Vec2 b, bool intersect) {
    Vec4 r{a.x, a.y, b.x, b.y};
    if (intersect && !clips_.empty()) {
        const Vec4& c = clips_.back();
        r.x = std::max(r.x, c.x), r.y = std::max(r.y, c.y), r.z = std::min(r.z, c.z), r.w = std::min(r.w, c.w);
    }
    r.z = std::max(r.x, r.z), r.w = std::max(r.y, r.w);
    clips_.push_back(r);
}
void List::PushClipRectFullScreen() { clips_.push_back(full_); }
void List::PopClipRect() {
    if (clips_.size() > 1) clips_.pop_back();
}
void List::PushTexture(Texture* tex) { texs_.push_back(tex); }
void List::PopTexture() {
    if (texs_.size() > 1) texs_.pop_back();
}
void List::PrimReserve(int idx, int vtx) {
    header();
    VtxBuffer.v.reserve(VtxBuffer.v.size() + (size_t)vtx);
    IdxBuffer.v.reserve(IdxBuffer.v.size() + (size_t)idx);
}

void List::AddShadow(const Vec2* pts, int n, Vec2 centre, Vec2 half_size, const float radii[4], float sigma,
                     const float colour[4]) {
    if (n < 3 || !(half_size.x >= 0) || !(half_size.y >= 0) || !(colour[3] > 0)) return;
    Gradient g;
    for (int k = 0; k < 4; k++) g.centre[k] = colour[k];
    g.outer[0] = half_size.x, g.outer[1] = half_size.y, g.outer[2] = std::max(sigma, 0.0f), g.outer[3] = 0;
    for (int k = 0; k < 4; k++) g.radii[k] = std::max(radii[k], 0.0f);
    g.shadow = true;
    gradient_ = Gradients.Size;
    Gradients.push_back(g);
    const int first = VtxBuffer.Size;
    AddConvexPolyFilled(pts, n, rgba(255, 255, 255));
    for (int i = first; i < VtxBuffer.Size; i++) {   // (the place from the rect's middle, px: moved with the vertex after)
        Vertex& v = VtxBuffer[i];
        v.uv = Vec2(v.pos.x - centre.x, v.pos.y - centre.y);
    }
    gradient_ = -1;
}

void List::AddShadowAround(const Vec2* hole, const Vec2* outer, int n, Vec2 centre, Vec2 half_size, const float radii[4],
                           float sigma, const float colour[4]) {
    if (n < 3 || !(half_size.x >= 0) || !(half_size.y >= 0) || !(colour[3] > 0)) return;
    Gradient g;
    for (int k = 0; k < 4; k++) g.centre[k] = colour[k];
    g.outer[0] = half_size.x, g.outer[1] = half_size.y, g.outer[2] = std::max(sigma, 0.0f), g.outer[3] = 0;
    for (int k = 0; k < 4; k++) g.radii[k] = std::max(radii[k], 0.0f);
    g.shadow = true;
    gradient_ = Gradients.Size;
    Gradients.push_back(g);
    PrimReserve(n * 6, n * 2);
    const uint32_t base = (uint32_t)_VtxCurrentIdx;
    const Col white = rgba(255, 255, 255);
    for (int i = 0; i < n; i++)   // (each vertex's uv: the place from the rect's middle, px, as AddShadow's)
        for (const Vec2& p : {hole[i], outer[i]}) PrimWriteVtx(p, Vec2(p.x - centre.x, p.y - centre.y), white);
    for (int i = 0; i < n; i++) {
        const uint32_t a = base + (uint32_t)i * 2, b = base + (uint32_t)((i + 1) % n) * 2;
        PrimWriteIdx(a), PrimWriteIdx(b), PrimWriteIdx(b + 1);
        PrimWriteIdx(a), PrimWriteIdx(b + 1), PrimWriteIdx(a + 1);
    }
    gradient_ = -1;
}

void List::AddGradient(const Vec2* pts, int n, Vec2 centre, Vec2 radius, const Gradient& g) {
    if (n < 3 || !(radius.x > 0) || !(radius.y > 0)) return;
    gradient_ = Gradients.Size;
    Gradients.push_back(g);
    const int first = VtxBuffer.Size;
    AddConvexPolyFilled(pts, n, rgba(255, 255, 255));
    for (int i = first; i < VtxBuffer.Size; i++) {   // (the place from the centre, in radii: moved with the vertex after)
        Vertex& v = VtxBuffer[i];
        v.uv = Vec2((v.pos.x - centre.x) / radius.x, (v.pos.y - centre.y) / radius.y);
    }
    gradient_ = -1;
}

void List::AddConvexPolyFilled(const Vec2* pts, int n, Col col) {
    if (n < 3 || !(col & kAlphaMask)) return;
    const Vec2 uv = white_uv();
    const Col clear = col & ~kAlphaMask;
    PrimReserve((n - 2) * 3 + n * 6, n * 2);
    const uint32_t inner = _VtxCurrentIdx, outer = inner + 1;
    for (int i = 2; i < n; i++) PrimWriteIdx(inner), PrimWriteIdx(inner + ((uint32_t)(i - 1) << 1)), PrimWriteIdx(inner + ((uint32_t)i << 1));
    thread_local std::vector<Vec2> normals;   // (scratch: each painting thread its own)
    normals.resize((size_t)n);
    for (int i0 = n - 1, i1 = 0; i1 < n; i0 = i1++) {
        float dx = pts[i1].x - pts[i0].x, dy = pts[i1].y - pts[i0].y;
        const float d2 = dx * dx + dy * dy;
        if (d2 > 0) { const float k = 1.0f / std::sqrt(d2); dx *= k, dy *= k; }
        normals[(size_t)i0] = Vec2(dy, -dx);
    }
    for (int i0 = n - 1, i1 = 0; i1 < n; i0 = i1++) {
        float mx = (normals[(size_t)i0].x + normals[(size_t)i1].x) * 0.5f, my = (normals[(size_t)i0].y + normals[(size_t)i1].y) * 0.5f;
        const float d2 = mx * mx + my * my;
        if (d2 > 0.000001f) { const float k = std::min(1.0f / d2, 100.0f); mx *= k, my *= k; }
        mx *= 0.5f, my *= 0.5f;   // (a pixel's fringe, half each side of the edge)
        PrimWriteVtx(Vec2(pts[i1].x - mx, pts[i1].y - my), uv, col);
        PrimWriteVtx(Vec2(pts[i1].x + mx, pts[i1].y + my), uv, clear);
        const uint32_t a = (uint32_t)i1 << 1, b = (uint32_t)i0 << 1;
        PrimWriteIdx(inner + a), PrimWriteIdx(inner + b), PrimWriteIdx(outer + b);
        PrimWriteIdx(outer + b), PrimWriteIdx(outer + a), PrimWriteIdx(inner + a);
    }
}

void List::AddPolyline(const Vec2* pts, int n, Col col, int closed, float thickness) {
    if (n < 2 || !(col & kAlphaMask)) return;
    const Vec2 uv = white_uv();
    const Col clear = col & ~kAlphaMask;
    const int count = closed ? n : n - 1;
    thickness = std::max(thickness, 1.0f);
    const bool thick = thickness > 1.0f;
    thread_local std::vector<Vec2> normals, tmp;   // (scratch: each painting thread its own)
    normals.resize((size_t)n), tmp.resize((size_t)n * 4);
    for (int i1 = 0; i1 < count; i1++) {
        const int i2 = i1 + 1 == n ? 0 : i1 + 1;
        float dx = pts[i2].x - pts[i1].x, dy = pts[i2].y - pts[i1].y;
        const float d2 = dx * dx + dy * dy;
        if (d2 > 0) { const float k = 1.0f / std::sqrt(d2); dx *= k, dy *= k; }
        normals[(size_t)i1] = Vec2(dy, -dx);
    }
    if (!closed) normals[(size_t)n - 1] = normals[(size_t)n - 2];
    const float half_in = thick ? (thickness - 1.0f) * 0.5f : 0.0f;
    const float half_out = thick ? half_in + 1.0f : 1.0f;
    const int per = thick ? 4 : 3;
    auto put = [&](int i, Vec2 d) {   // (a point's edges, d its averaged normal)
        Vec2* o = &tmp[(size_t)i * 4];
        if (thick) o[0] = pts[i] + d * half_out, o[1] = pts[i] + d * half_in, o[2] = pts[i] - d * half_in, o[3] = pts[i] - d * half_out;
        else o[0] = pts[i] + d * half_out, o[1] = pts[i] - d * half_out;
    };
    if (!closed) put(0, normals[0]), put(n - 1, normals[(size_t)n - 1]);
    PrimReserve(count * (thick ? 18 : 12), n * per);
    const uint32_t base = _VtxCurrentIdx;
    uint32_t idx1 = base;
    for (int i1 = 0; i1 < count; i1++) {
        const int i2 = i1 + 1 == n ? 0 : i1 + 1;
        const uint32_t idx2 = i1 + 1 == n ? base : idx1 + (uint32_t)per;
        float mx = (normals[(size_t)i1].x + normals[(size_t)i2].x) * 0.5f, my = (normals[(size_t)i1].y + normals[(size_t)i2].y) * 0.5f;
        const float d2 = mx * mx + my * my;
        if (d2 > 0.000001f) { const float k = std::min(1.0f / d2, 100.0f); mx *= k, my *= k; }
        if (closed || i2 != n - 1) put(i2, Vec2(mx, my));
        if (thick) {
            const uint32_t q[18] = {idx2 + 1, idx1 + 1, idx1 + 2, idx1 + 2, idx2 + 2, idx2 + 1, idx2 + 1, idx1 + 1, idx1 + 0,
                                    idx1 + 0, idx2 + 0, idx2 + 1, idx2 + 2, idx1 + 2, idx1 + 3, idx1 + 3, idx2 + 3, idx2 + 2};
            for (uint32_t i : q) PrimWriteIdx(i);
        } else {
            const uint32_t q[12] = {idx2 + 0, idx1 + 0, idx1 + 2, idx1 + 2, idx2 + 2, idx2 + 0,
                                    idx2 + 1, idx1 + 1, idx1 + 0, idx1 + 0, idx2 + 0, idx2 + 1};
            for (uint32_t i : q) PrimWriteIdx(i);
        }
        idx1 = idx2;
    }
    for (int i = 0; i < n; i++) {
        const Vec2* o = &tmp[(size_t)i * 4];
        if (thick) {
            PrimWriteVtx(o[0], uv, clear), PrimWriteVtx(o[1], uv, col), PrimWriteVtx(o[2], uv, col), PrimWriteVtx(o[3], uv, clear);
        } else {   // (the centre, then either edge's fringe)
            PrimWriteVtx(pts[i], uv, col), PrimWriteVtx(o[0], uv, clear), PrimWriteVtx(o[1], uv, clear);
        }
    }
}

void List::AddLine(Vec2 a, Vec2 b, Col col, float thickness) {
    const Vec2 p[2] = {a + Vec2(0.5f, 0.5f), b + Vec2(0.5f, 0.5f)};
    AddPolyline(p, 2, col, 0, thickness);
}
void List::path_arc(Vec2 c, float r, float a0, float a1, int n) {
    if (r < 0.5f) { path_.push_back(c); return; }
    for (int i = 0; i <= n; i++) {
        const float a = a0 + (a1 - a0) * (float)i / (float)n;
        path_.push_back(Vec2(c.x + std::cos(a) * r, c.y + std::sin(a) * r));
    }
}
void List::path_rect(Vec2 a, Vec2 b, float rounding) {
    path_.clear();
    if (rounding >= 0.5f) {
        rounding = std::min(rounding, std::fabs(b.x - a.x) * 0.5f - 1.0f);
        rounding = std::min(rounding, std::fabs(b.y - a.y) * 0.5f - 1.0f);
    }
    if (rounding < 0.5f) {
        path_ = {a, Vec2(b.x, a.y), b, Vec2(a.x, b.y)};
        return;
    }
    const int n = std::max(circle_segments(rounding) / 4, 1);
    constexpr float kPi = 3.14159265f;
    path_arc(Vec2(a.x + rounding, a.y + rounding), rounding, kPi, kPi * 1.5f, n);
    path_arc(Vec2(b.x - rounding, a.y + rounding), rounding, kPi * 1.5f, kPi * 2.0f, n);
    path_arc(Vec2(b.x - rounding, b.y - rounding), rounding, 0, kPi * 0.5f, n);
    path_arc(Vec2(a.x + rounding, b.y - rounding), rounding, kPi * 0.5f, kPi, n);
}
void List::AddRect(Vec2 a, Vec2 b, Col col, float rounding, float thickness, int) {
    if (!(col & kAlphaMask)) return;
    path_rect(a + Vec2(0.5f, 0.5f), b - Vec2(0.5f, 0.5f), rounding);
    AddPolyline(path_.data(), (int)path_.size(), col, 1, thickness);
}
void List::AddRectFilled(Vec2 a, Vec2 b, Col col, float rounding) {
    if (!(col & kAlphaMask)) return;
    if (rounding < 0.5f) {   // (a plain quad, no fringe: its edges on whole pixels as drawn)
        const Vec2 uv = white_uv();
        PrimReserve(6, 4);
        const uint32_t i = _VtxCurrentIdx;
        PrimWriteVtx(a, uv, col), PrimWriteVtx(Vec2(b.x, a.y), uv, col), PrimWriteVtx(b, uv, col), PrimWriteVtx(Vec2(a.x, b.y), uv, col);
        PrimWriteIdx(i), PrimWriteIdx(i + 1), PrimWriteIdx(i + 2), PrimWriteIdx(i), PrimWriteIdx(i + 2), PrimWriteIdx(i + 3);
        return;
    }
    path_rect(a, b, rounding);
    AddConvexPolyFilled(path_.data(), (int)path_.size(), col);
}
void List::AddRectFilledMultiColor(Vec2 a, Vec2 b, Col tl, Col tr, Col br, Col bl) {
    if (!((tl | tr | br | bl) & kAlphaMask)) return;
    const Vec2 uv = white_uv();
    PrimReserve(6, 4);
    const uint32_t i = _VtxCurrentIdx;
    PrimWriteIdx(i), PrimWriteIdx(i + 1), PrimWriteIdx(i + 2), PrimWriteIdx(i), PrimWriteIdx(i + 2), PrimWriteIdx(i + 3);
    PrimWriteVtx(a, uv, tl), PrimWriteVtx(Vec2(b.x, a.y), uv, tr), PrimWriteVtx(b, uv, br), PrimWriteVtx(Vec2(a.x, b.y), uv, bl);
}
void List::AddTriangleFilled(Vec2 a, Vec2 b, Vec2 c, Col col) {
    const Vec2 p[3] = {a, b, c};
    AddConvexPolyFilled(p, 3, col);
}
void List::AddQuadFilled(Vec2 a, Vec2 b, Vec2 c, Vec2 d, Col col) {
    const Vec2 p[4] = {a, b, c, d};
    AddConvexPolyFilled(p, 4, col);
}
void List::AddCircle(Vec2 m, float r, Col col, int segments, float thickness) {
    if (!(col & kAlphaMask) || r < 0.5f) return;
    const int n = segments > 2 ? segments : circle_segments(r);
    path_.clear();
    for (int i = 0; i < n; i++) {
        const float a = 6.2831853f * (float)i / (float)n;
        path_.push_back(Vec2(m.x + std::cos(a) * (r - 0.5f), m.y + std::sin(a) * (r - 0.5f)));
    }
    AddPolyline(path_.data(), n, col, 1, thickness);
}
void List::AddCircleFilled(Vec2 m, float r, Col col, int segments) {
    if (!(col & kAlphaMask) || r < 0.5f) return;
    const int n = segments > 2 ? segments : circle_segments(r);
    path_.clear();
    for (int i = 0; i < n; i++) {
        const float a = 6.2831853f * (float)i / (float)n;
        path_.push_back(Vec2(m.x + std::cos(a) * r, m.y + std::sin(a) * r));
    }
    AddConvexPolyFilled(path_.data(), n, col);
}
void List::AddImage(Texture* tex, Vec2 a, Vec2 b, Vec2 uv0, Vec2 uv1, Col col) {
    if (!(col & kAlphaMask) || !tex) return;
    PushTexture(tex);
    PrimReserve(6, 4);
    const uint32_t i = _VtxCurrentIdx;
    PrimWriteVtx(a, uv0, col), PrimWriteVtx(Vec2(b.x, a.y), Vec2(uv1.x, uv0.y), col), PrimWriteVtx(b, uv1, col),
        PrimWriteVtx(Vec2(a.x, b.y), Vec2(uv0.x, uv1.y), col);
    PrimWriteIdx(i), PrimWriteIdx(i + 1), PrimWriteIdx(i + 2), PrimWriteIdx(i), PrimWriteIdx(i + 2), PrimWriteIdx(i + 3);
    PopTexture();
}
void List::AddText(Font* font, float px, Vec2 p, Col col, const char* t, const char* end, float wrap) {
    if (!font || !font->ok() || !t || !(col & kAlphaMask)) return;
    if (!end) end = t + strlen(t);
    PushTexture(nullptr);   // (the glyph atlas)
    header();
    const float x0 = std::floor(p.x);
    float x = x0, y = std::floor(p.y);
    const float base = font->ascent(px);
    const char* line_end = wrap > 0 ? font->CalcWordWrapPosition(px, t, end, wrap) : nullptr;
    for (const char* q = t; q < end;) {
        if (line_end && q >= line_end) {
            x = x0, y += px;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            if (q < end && *q == '\n') q++;
            line_end = font->CalcWordWrapPosition(px, q, end, wrap);
            continue;
        }
        const uint32_t c = utf8_next(q, end);
        if (c == '\n') {
            x = x0, y += px;
            if (wrap > 0) line_end = font->CalcWordWrapPosition(px, q, end, wrap);
            continue;
        }
        if (c == '\r') continue;
        const Glyph& g = font->impl->glyph(px, c);
        if (g.visible) {
            const float gx = std::round(x) + g.x0, gy = y + base + g.y0, gx1 = std::round(x) + g.x1, gy1 = y + base + g.y1;
            PrimReserve(6, 4);
            const uint32_t i = _VtxCurrentIdx;
            PrimWriteVtx(Vec2(gx, gy), Vec2(g.u0, g.v0), col), PrimWriteVtx(Vec2(gx1, gy), Vec2(g.u1, g.v0), col);
            PrimWriteVtx(Vec2(gx1, gy1), Vec2(g.u1, g.v1), col), PrimWriteVtx(Vec2(gx, gy1), Vec2(g.u0, g.v1), col);
            PrimWriteIdx(i), PrimWriteIdx(i + 1), PrimWriteIdx(i + 2), PrimWriteIdx(i), PrimWriteIdx(i + 2), PrimWriteIdx(i + 3);
        }
        x += g.advance;
    }
    PopTexture();
}

void shade_linear_uv(List& l, int v0, Vec2 a, Vec2 b, Vec2 uv0, Vec2 uv1) {
    const float sx = b.x != a.x ? (uv1.x - uv0.x) / (b.x - a.x) : 0, sy = b.y != a.y ? (uv1.y - uv0.y) / (b.y - a.y) : 0;
    for (int i = v0; i < l.VtxBuffer.Size; i++) {
        Vertex& v = l.VtxBuffer[i];
        // (clamped, as AddImageRounded's: a fringe point past the box samples its edge)
        v.uv = Vec2(std::clamp(uv0.x + (v.pos.x - a.x) * sx, std::min(uv0.x, uv1.x), std::max(uv0.x, uv1.x)),
                    std::clamp(uv0.y + (v.pos.y - a.y) * sy, std::min(uv0.y, uv1.y), std::max(uv0.y, uv1.y)));
    }
}
Vec2 white_uv() { return Vec2(1.0f / kAtlas, 1.0f / kAtlas); }

Texture* atlas_texture() { return &atlas_tex; }
void atlas_ensure() { atlas_init(); }

} // namespace mkwvk::paint

#include "d3d_ui_paint_gpu.inc"

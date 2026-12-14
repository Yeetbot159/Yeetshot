// (longshot) The Direct3D 12 painter for the game side's UI: the draw list vk_ui.cpp fills (gpu/vk/ui_draw.h), drawn
// with the same paint-list primitives gpu/vk/vk_paint.cpp uses, over the swapchain buffer. The game side owns the Insert
// menu and the mods' UI now; the back end only draws the list it makes. This header is the D3D12 counterpart of
// vk_paint.h (its paint::List and ui:: APIs) without Vulkan.
#pragma once

#include "d3d_internal.h"
#include "../vk/vk_ui_fonts.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mkwvk::paint {

struct Vec2 {
    float x = 0, y = 0;
    constexpr Vec2() = default;
    constexpr Vec2(float x_, float y_) : x(x_), y(y_) {}
};
constexpr Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
constexpr Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
constexpr Vec2 operator*(Vec2 a, float k) { return {a.x * k, a.y * k}; }
struct Vec4 {
    float x = 0, y = 0, z = 0, w = 0;
};
/// A colour: 8-bit sRGB-encoded channels, straight alpha, red in the low byte
using Col = uint32_t;
constexpr Col rgba(int r, int g, int b, int a = 255) { return (Col)r | (Col)g << 8 | (Col)b << 16 | (Col)a << 24; }
constexpr int kAlphaShift = 24;
constexpr Col kAlphaMask = 0xFF000000u;

struct Texture;   // (d3d_ui_paint.cpp: an image, its upload state and descriptor slot, and for a kept one its pixels)
enum class Format { kAlpha8, kRgba8 };

struct Vertex {
    Vec2 pos, uv;
    Col col;
};
static_assert(sizeof(Vertex) == 20, "paint.vert's inputs");
struct Cmd {
    Vec4 ClipRect;             // (x0, y0, x1, y1, pixels)
    Texture* tex = nullptr;    // (null: the glyph atlas)
    uint32_t IdxOffset = 0, ElemCount = 0;
    int gradient = -1;         // (an index into the list's Gradients: drawn by the gradient's pipeline; -1: none)
    int VtxOffset = 0;         // (the first vertex of this command's consecutive primitives)
};
/// A radial gradient's two colours: sRGB-encoded, straight alpha, 0 to 1. Or (shadow) a rounded rect's shadow: centre its
/// colour, outer its half width, half height, sigma (px) and radii its corners' (top left, top right, bottom right,
/// bottom left)
struct Gradient {
    float centre[4], outer[4];
    bool shadow = false;
    float radii[4] = {0, 0, 0, 0};
};
/// A vector with a Size field for its length, which the FPS counter's code reads
template <class T>
struct Buf {
    std::vector<T> v;
    int Size = 0;
    T& operator[](int i) { return v[(size_t)i]; }
    const T& operator[](int i) const { return v[(size_t)i]; }
    T* begin() { return v.data(); }
    T* end() { return v.data() + Size; }
    void resize(int n) { v.resize((size_t)n), Size = n; }
    void push_back(const T& t) { v.push_back(t), Size++; }
    void clear() { v.clear(), Size = 0; }
};

class Font;

/// A draw list: the frame's
class List {
public:
    Buf<Vertex> VtxBuffer;
    Buf<uint32_t> IdxBuffer;
    Buf<Cmd> CmdBuffer;
    Buf<Gradient> Gradients;
    uint32_t _VtxCurrentIdx = 0;   // (the next vertex's index: PrimWriteVtx's)

    /// Emptied for a frame drawing into a w x h target
    void reset(float w, float h);
    void PushClipRect(Vec2 a, Vec2 b, bool intersect = false);
    void PushClipRectFullScreen();
    void PopClipRect();
    void PushTexture(Texture* tex);
    void PopTexture();

    // ---- the primitives as they are written: PrimReserve, then that many vertices and indices ----
    void PrimReserve(int idx, int vtx);
    void PrimWriteVtx(Vec2 pos, Vec2 uv, Col col) {
        VtxBuffer.v.push_back({pos, uv, col}), VtxBuffer.Size++, _VtxCurrentIdx++;
    }
    void PrimWriteIdx(uint32_t i) { IdxBuffer.v.push_back(i), IdxBuffer.Size++, CmdBuffer.v.back().ElemCount++; }

    // ---- shapes: filled convex ones with a fringe, strokes as thick polylines ----
    void AddConvexPolyFilled(const Vec2* pts, int n, Col col);
    void AddPolyline(const Vec2* pts, int n, Col col, int closed, float thickness);
    void AddLine(Vec2 a, Vec2 b, Col col, float thickness = 1.0f);
    void AddRect(Vec2 a, Vec2 b, Col col, float rounding = 0, float thickness = 1.0f, int flags = 0);
    void AddRectFilled(Vec2 a, Vec2 b, Col col, float rounding = 0);
    void AddRectFilledMultiColor(Vec2 a, Vec2 b, Col tl, Col tr, Col br, Col bl);
    void AddTriangleFilled(Vec2 a, Vec2 b, Vec2 c, Col col);
    /// A convex polygon of a radial gradient about centre, reaching radius across and down: per pixel and dithered
    void AddGradient(const Vec2* pts, int n, Vec2 centre, Vec2 radius, const Gradient& g);
    /// A convex polygon of a rounded rect's shadow (the rect about centre, half its size half_size, its corners radii:
    /// top left, top right, bottom right, bottom left), blurred by a Gaussian of sigma px: per pixel in closed form and
    /// dithered, any blur the same cost, no bands. colour is sRGB-encoded, straight alpha
    void AddShadow(const Vec2* pts, int n, Vec2 centre, Vec2 half_size, const float radii[4], float sigma,
                   const float colour[4]);
    /// The same shadow in the ring between two outlines of n points each, in order, that pair up (hole inside outer):
    /// none of it under the hole
    void AddShadowAround(const Vec2* hole, const Vec2* outer, int n, Vec2 centre, Vec2 half_size, const float radii[4],
                         float sigma, const float colour[4]);
    void AddQuadFilled(Vec2 a, Vec2 b, Vec2 c, Vec2 d, Col col);
    void AddCircle(Vec2 m, float r, Col col, int segments = 0, float thickness = 1.0f);
    void AddCircleFilled(Vec2 m, float r, Col col, int segments = 0);
    /// tex over a..b, its uv0..uv1, times col
    void AddImage(Texture* tex, Vec2 a, Vec2 b, Vec2 uv0, Vec2 uv1, Col col);
    /// UTF-8 text from p (its line's top left), px high, wrapped at wrap pixels (0: not)
    void AddText(Font* font, float px, Vec2 p, Col col, const char* t, const char* end = nullptr, float wrap = 0);

private:
    std::vector<Vec4> clips_;
    std::vector<Texture*> texs_;
    Vec4 full_{};
    int gradient_ = -1;   // (the one being added)
    void header();        // (the current command: a new one when the clip or the texture changed)
    void path_rect(Vec2 a, Vec2 b, float rounding);
    void path_arc(Vec2 c, float r, float a0, float a1, int n);
    std::vector<Vec2> path_;
};

/// The vertices from v0 on given each its uv over the box a..b mapped to uv0..uv1 (a polygon textured as an image)
void shade_linear_uv(List& l, int v0, Vec2 a, Vec2 b, Vec2 uv0, Vec2 uv1);
/// The uv of the glyph atlas's white texel: what solid shapes sample
Vec2 white_uv();
/// (d3d_ui_paint.cpp) Make the glyph atlas's CPU texture before the first text or solid shape uses it
void atlas_ensure();

/// A font: one face and those merged into it for the letters it lacks, looked up in order
class Font {
public:
    explicit Font(const unsigned char* data, size_t size);
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;
    void merge(const unsigned char* data, size_t size);   // (the bytes stay the caller's, for the process's life)
    bool ok() const;
    bool has(uint32_t c) const;
    /// The text's size at px: its widest line, and px a line; wrapped at wrap pixels (0: not)
    Vec2 CalcTextSizeA(float px, float max_width, float wrap, const char* t, const char* end = nullptr);
    /// Where a line of t starting at t ends, wrapped at wrap pixels at a space (or not at all)
    const char* CalcWordWrapPosition(float px, const char* t, const char* end, float wrap);
    /// The font's ascent at px (pixels from a line's top to its baseline)
    float ascent(float px) const;
    struct Impl;
    Impl* impl;
};

} // namespace mkwvk::paint

namespace mkwvk::ui {

using paint::Texture;

/// A new frame for a w x h window image (the fonts loaded on the first call); false when it cannot draw (the painter
/// could not start)
bool begin(uint32_t w, uint32_t h);
/// The frame's list (begin empties it): what record draws over the window's image
paint::List* frame_list();
const Fonts& fonts();
/// A texture of its own for a mod's image: w x h RGBA8 pixels copied in, uploaded on the next record
Texture* user_texture(int w, int h, const unsigned char* rgba);
/// One user_texture made given back: destroyed once no present in flight can still sample it
void user_texture_release(Texture* tex);
/// A texture whose pixels stay on the CPU for updates (UI's glyph pages): w x h of format (Alpha8 coverage, drawn white
/// with it as alpha; or RGBA8), all clear. Null when there is no room
Texture* user_texture_kept(int w, int h, paint::Format format);
/// The rect x, y, w, h of a kept texture replaced by bytes (its format's, tightly packed), uploaded at the next record
/// as only that rect
void user_texture_update(Texture* tex, int x, int y, int w, int h, const unsigned char* bytes);
/// The textures user_texture makes at most at once
constexpr int kUserTextures = 256;
/// The frame's drawing over the window's buffer, after the game's picture was copied into it (the buffer is in
/// PRESENT state before and after; the caller has already transitioned it if needed)
void record(ID3D12Resource* buffer, D3D12_CPU_DESCRIPTOR_HANDLE view, DXGI_FORMAT format, uint32_t w, uint32_t h);
/// A present with nothing drawn: everything let go is destroyed once the GPU is done with it
void idle();
/// (d3d_ui.h ui_sent) What was recorded so far ends at timeline value gpu: the textures the overlays let go before it
/// are released once the GPU passed it
void sent(uint64_t gpu);

} // namespace mkwvk::ui

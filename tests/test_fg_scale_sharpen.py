"""The window pass (gpu/vk/shaders/fg_scale.comp); the Sharpness row it once had is tests/test_sharpen.py's.
With glslangValidator the shader compiles, as it is and with FG_SCALE_PQ (its destination RGB10A2, for the game's own HDR10
picture: Native HDR), whose destination and dither this checks too (gen-shaders makes both headers at every
build: nothing compiled is checked in). And the scaling filters, the shader's own kernel() compiled as C++
over its tap range: shrinking (the picture larger than the window), each stretched by the shrink, so detail finer than the
window can show stays out (it aliased, worse than the plain linear copy, at the picture's own spacing); at stretch 1 the
4 x 4 Catmull-Rom and Lanczos taps as before. At the window's own size (stretch 1, one picture pixel a window pixel) both
give back every 8-bit pixel of any picture as it was, the plain copy, also with uv 3 of its steps off (a GPU's division)
and the store rounding to the nearest code. vk_framegen.cpp framegen_scale reads the picture's own pixel there instead
(fg_scale.comp's mode 3: one texelFetch), the value the filter comes to: the same stored code for 8-bit pictures, and
where the filter's own error crossed a rounding point (an sRGB view's decoded values, 10 bits), the pixel's own code.
That is checked by what the shader does: fg_scale.comp as it is, both builds, compiled as C++ and run over every
invocation of a dispatch as framegen_scale makes it (its push constants' bytes, its group count, the shader's local
size) on pictures of random codes, cropped and not: at the window's own size mode 3 stores every pixel once, opaque, its
picture pixel's value exactly, from one read; in a window of another size every read, fetched or sampled, stays in the
crop; nothing GLSL leaves undefined happens; and Catmull-Rom and Lanczos at 1:1 come to the same codes (8-bit with a
GPU's division 3 steps off).

python -I -B tests/test_fg_scale_sharpen.py [--cxx g++] [--glslang glslangValidator]
"""
import argparse
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "gpu" / "vk" / "shaders"


# (the headers made from fg_scale.comp: file, variable, glslang's defines)
HEADERS = (("fg_scale_comp_spv.h", "FG_SCALE_COMP_SPV", []),
           ("fg_scale_pq_comp_spv.h", "FG_SCALE_PQ_COMP_SPV", ["-DFG_SCALE_PQ"]))


def compile_header(glslang, comp, out, var="FG_SCALE_COMP_SPV", defines=()):
    r = subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", *defines, "--vn", var, "-o", str(out), str(comp)],
                       capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("fg_scale.comp does not compile (%s):\n" % (" ".join(defines) or "as it is") + r.stdout + r.stderr)
    return out.read_bytes()


# (just enough of GLSL's vec3 for the shaders' functions; test_sharpen.py takes it too)
SHIM = r'''
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
struct vec3 {
    float r, g, b;
    vec3() : r(0), g(0), b(0) {}
    explicit vec3(float v) : r(v), g(v), b(v) {}
    vec3(float x, float y, float z) : r(x), g(y), b(z) {}
};
static vec3 map2(vec3 a, vec3 b, float (*f)(float, float)) { return {f(a.r, b.r), f(a.g, b.g), f(a.b, b.b)}; }
static float fadd(float a, float b) { return a + b; }
static float fsub(float a, float b) { return a - b; }
static float fmul(float a, float b) { return a * b; }
static float fdiv(float a, float b) { return a / b; }
static float fmin_(float a, float b) { return std::min(a, b); }
static float fmax_(float a, float b) { return std::max(a, b); }
static vec3 operator+(vec3 a, vec3 b) { return map2(a, b, fadd); }
static vec3 operator-(vec3 a, vec3 b) { return map2(a, b, fsub); }
static vec3 operator*(vec3 a, vec3 b) { return map2(a, b, fmul); }
static vec3 operator/(vec3 a, vec3 b) { return map2(a, b, fdiv); }
static vec3 operator+(float a, vec3 b) { return vec3(a) + b; }
static vec3 operator-(float a, vec3 b) { return vec3(a) - b; }
static vec3 operator*(float a, vec3 b) { return vec3(a) * b; }
static vec3 operator/(vec3 a, float b) { return a / vec3(b); }
static vec3 min(vec3 a, vec3 b) { return map2(a, b, fmin_); }
static vec3 max(vec3 a, vec3 b) { return map2(a, b, fmax_); }
static float min(float a, float b) { return std::min(a, b); }
static float max(float a, float b) { return std::max(a, b); }
static float clamp(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
static vec3 clamp(vec3 v, vec3 lo, vec3 hi) { return min(max(v, lo), hi); }
'''

# (the scaling filters: the shader's kernel() and reach() over its tap range, one axis; a sine finer than the window can show
# should come out nearly flat, its swing what aliases into the window)
FILTER = r'''
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
static float shrink_alias(int S, int D) {
    const float r = (float)S / (float)D, s = std::clamp(r, 1.0f, kMaxStretch), nyq = 0.5f / r;
    std::vector<float> sig(S);
    float total = 0.0f;
    for (int k = 0; k < 24; k++) {
        const float f = nyq * 1.3f + (0.5f - nyq * 1.3f) * (float)k / 23.0f;
        for (int i = 0; i < S; i++) sig[i] = std::sin(6.2831853f * f * (float)i + 0.3f);
        float lo = 1e9f, hi = -1e9f;
        for (int g = D / 8; g < D - D / 8; g++) {   // (away from the clamped edges)
            const float p = ((float)g + 0.5f) * r - 0.5f;
            const int a = (int)std::floor(p - reach() * s) + 1, b = (int)std::floor(p + reach() * s);
            float sum = 0.0f, w = 0.0f;
            for (int x = a; x <= b; x++) {
                const float kw = kernel(((float)x - p) / s);
                sum += kw * sig[std::clamp(x, 0, S - 1)];
                w += kw;
            }
            lo = std::min(lo, sum / w), hi = std::max(hi, sum / w);
        }
        total += (hi - lo) / 2.0f;
    }
    return total / 24.0f;
}
// (the window at the picture's own size: one axis of filtered() as the shader computes it, uv from the pixel's middle,
// p = uv * size - 0.5, the taps of floor(p -+ reach) at stretch 1, uv moved up to `ulps` of its own steps either way (a
// GPU's division: Vulkan allows 2.5). Over every pixel of the axis: the most of sum |w| / sum w, and the least of the
// tap nearest p's |w| / sum w. The filter's two axes multiply, so a pixel of any picture moves by at most
// a_x a_y - k_x k_y of the full scale (its neighbours all the way off it, either way))
struct Spread { float a = 0.0f, k = 1e9f; };
static Spread spread(int D, int ulps) {
    Spread out;
    for (int g = 0; g < D; g++)
        for (int u = -ulps; u <= ulps; u++) {
            float uv = ((float)g + 0.5f) / (float)D;
            for (int i = 0; i < (u < 0 ? -u : u); i++) uv = std::nextafter(uv, u < 0 ? 0.0f : 2.0f);
            const float p = uv * (float)D - 0.5f, s = 1.0f;
            const int a = (int)std::floor(p - reach() * s) + 1, b = (int)std::floor(p + reach() * s);
            float sum = 0.0f, mag = 0.0f, mid = 0.0f;
            for (int x = a; x <= b; x++) {
                const float kw = kernel(((float)x - p) / s);
                sum += kw, mag += std::abs(kw);
                if (std::abs((float)x - p) < 0.5f) mid = std::abs(kw);
            }
            out.a = std::max(out.a, mag / sum), out.k = std::min(out.k, mid / sum);
        }
    return out;
}
int main() {
    // (the window at the picture's own size: Catmull-Rom and Lanczos weigh 1 at the pixel itself and 0 at every other
    // pixel, so the pass's 16 taps gave each pixel back as it was, within their arithmetic. With uv up to 3 steps off, over
    // both axes, the worst picture moves a pixel by less than half an 8-bit step up to 4K: where the store rounds to the
    // nearest code (AMD's, NVIDIA's and Intel's GPUs), every 8-bit pixel comes out as it went in. Past 4K, up to the
    // largest output sizes the host accepts (hos_output_size_valid: 7680 x 2160's pixels, 5:4 to 48:9), by less than one
    // step. (Vulkan lets a store take either of the two nearest codes: there the filter itself could leave a pixel one
    // step off; values off the 8-bit codes (an sRGB view's, decoded; 10 bits) can cross a rounding point under the
    // filter's error; and past 4K so can 8-bit ones. The exact read, mode 3, by none: the pixel's own code)
    const int sizes1[][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 2160}};
    const int largest[][2] = {{5120, 2880}, {7680, 2160}, {9400, 1763}, {4553, 3642}};
    float past4k = 0.0f;
    for (int mode : {1, 2}) {
        pc.mode = mode;
        for (const auto& z : sizes1) {
            const Spread x = spread(z[0], 3), y = spread(z[1], 3), x0 = spread(z[0], 0), y0 = spread(z[1], 0);
            const float moved = x.a * y.a - x.k * y.k, exact = x0.a * y0.a - x0.k * y0.k;
            if (!(moved * 255.0f < 0.5f) || !(exact * 1023.0f < 0.5f))
                std::fprintf(stderr, "mode %d at %dx%d: %.3f 8-bit steps (uv 3 steps off), %.3f 10-bit steps (exact uv)\n", mode, z[0],
                             z[1], moved * 255.0f, exact * 1023.0f);
            CHECK(moved * 255.0f < 0.5f && exact * 1023.0f < 0.5f);
        }
        for (const auto& z : largest) {
            const Spread x = spread(z[0], 3), y = spread(z[1], 3);
            const float moved = x.a * y.a - x.k * y.k;
            past4k = std::max(past4k, moved * 255.0f);
            CHECK(moved * 255.0f < 1.0f);
        }
    }
    std::printf("PASS: at the window's own size Catmull-Rom and Lanczos give every 8-bit pixel back as it was to 4K, and come "
                "within %.3f of a step of it past 4K\n", past4k);
    // (4K, 5K and 1440p pictures in 1440p and 1080p windows: 1.33 to 2.67 picture pixels a window pixel. At the picture's own
    // spacing these were 0.27 to 0.89 of the sine's swing; stretched, 0.02 to 0.27)
    const int sizes[][2] = {{3840, 2560}, {5120, 2560}, {2560, 1920}, {3840, 1920}, {5120, 1920}};
    for (int mode : {0, 1, 2}) {
        pc.mode = mode;
        for (const auto& z : sizes) {
            const float a = shrink_alias(z[0], z[1]);
            if (!(a < 0.3f)) std::fprintf(stderr, "mode %d, %d to %d: %.3f of the swing aliases\n", mode, z[0], z[1], a);
            CHECK(a < 0.3f);
        }
    }
    std::printf("PASS: shrinking, each filter is stretched and keeps detail finer than the window from aliasing\n");
}
'''

# (fg_scale.comp run on the CPU: SHIM's vec3 and this, then the shader as C++ (shader_as_cpp) and RUN in a namespace a
# build, FG_SCALE_PQ's taken by C++'s preprocessor as glslang takes it)
GLSL_SHIM = r'''
// (and the rest of what fg_scale.comp uses: vec2, ivec2 and vec4, the samplers and the image it binds, run over every
// invocation of a dispatch. Counted: what GLSL and Vulkan leave undefined (a clamp whose low bound is past its high one, a
// texelFetch of another level than the views' one or outside the picture), stores whose alpha is not 1, and the reads of
// the picture: texelFetch's, and the texels a sampled read weighs from 1/512 (a GPU's 8 bits of sub-texel precision), each
// checked inside the dispatch's crop. A division (vec2's) can be off by up to div_ulps of its steps, a GPU's (Vulkan
// allows 2.5))
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using std::abs;
using std::exp;
using std::sin;
struct Picture {
    int w = 0, h = 0;
    std::vector<vec3> px;
    float alpha = 0.25f;   // (the picture's alpha: not the store's)
    vec3 at(int x, int y) const { return px[(size_t)y * w + x]; }
};
static struct Reads {
    const Picture* pic = nullptr;
    int lo_x = 0, lo_y = 0, hi_x = -1, hi_y = -1;
    long outside = 0, fetches = 0, samples = 0, undefined = 0;
    void at(int x, int y) { outside += x < lo_x || y < lo_y || x > hi_x || y > hi_y; }
} reads;
struct ivec2;
struct vec2 {
    float x, y;
    vec2() : x(0), y(0) {}
    explicit vec2(float v) : x(v), y(v) {}
    vec2(float a, float b) : x(a), y(b) {}
    explicit vec2(ivec2 v);
};
struct ivec2 {
    int x, y;
    ivec2() : x(0), y(0) {}
    explicit ivec2(int v) : x(v), y(v) {}
    ivec2(int a, int b) : x(a), y(b) {}
    explicit ivec2(vec2 v) : x((int)v.x), y((int)v.y) {}
};
inline vec2::vec2(ivec2 v) : x((float)v.x), y((float)v.y) {}
struct bvec2 { bool x, y; };
struct vec4 {   // (.xyz and .w the same components as .rgb and .a)
    vec3 rgb;
    float a;
    vec3& xyz = rgb;
    float& w = a;
    vec4(vec3 c, float alpha) : rgb(c), a(alpha) {}
    vec4(float r, float g, float b, float alpha) : rgb(r, g, b), a(alpha) {}
    vec4(const vec4& o) : rgb(o.rgb), a(o.a) {}
    vec4& operator=(const vec4& o) { rgb = o.rgb, a = o.a; return *this; }
};
static int div_ulps = 0;
static uint32_t div_seed = 1;
static float gpu_div(float a, float b) {
    float q = a / b;
    if (div_ulps) {
        div_seed = div_seed * 1664525u + 1013904223u;
        const int u = (int)((div_seed >> 8) % (uint32_t)(2 * div_ulps + 1)) - div_ulps;
        for (int i = 0; i < (u < 0 ? -u : u); i++) q = std::nextafter(q, u < 0 ? -1e30f : 1e30f);
    }
    return q;
}
static vec2 operator+(vec2 a, vec2 b) { return {a.x + b.x, a.y + b.y}; }
static vec2 operator-(vec2 a, vec2 b) { return {a.x - b.x, a.y - b.y}; }
static vec2 operator*(vec2 a, vec2 b) { return {a.x * b.x, a.y * b.y}; }
static vec2 operator/(vec2 a, vec2 b) { return {gpu_div(a.x, b.x), gpu_div(a.y, b.y)}; }
static vec2 operator+(vec2 a, float b) { return a + vec2(b); }
static vec2 operator-(vec2 a, float b) { return a - vec2(b); }
static vec2 operator*(vec2 a, float b) { return a * vec2(b); }
static vec2 operator*(float a, vec2 b) { return vec2(a) * b; }
static vec2 operator/(float a, vec2 b) { return vec2(a) / b; }
static bool operator==(vec2 a, vec2 b) { return a.x == b.x && a.y == b.y; }
static bool operator!=(vec2 a, vec2 b) { return !(a == b); }
static vec2 floor(vec2 v) { return {std::floor(v.x), std::floor(v.y)}; }
static vec2 clamp(vec2 v, vec2 lo, vec2 hi) {
    reads.undefined += lo.x > hi.x || lo.y > hi.y;
    return {clamp(v.x, lo.x, hi.x), clamp(v.y, lo.y, hi.y)};
}
static ivec2 operator+(ivec2 a, ivec2 b) { return {a.x + b.x, a.y + b.y}; }
static ivec2 operator-(ivec2 a, ivec2 b) { return {a.x - b.x, a.y - b.y}; }
static ivec2 operator+(ivec2 a, int b) { return {a.x + b, a.y + b}; }
static ivec2 operator-(ivec2 a, int b) { return {a.x - b, a.y - b}; }
static ivec2 clamp(ivec2 v, ivec2 lo, ivec2 hi) {
    reads.undefined += lo.x > hi.x || lo.y > hi.y;
    return {std::min(std::max(v.x, lo.x), hi.x), std::min(std::max(v.y, lo.y), hi.y)};
}
static bool operator==(ivec2 a, ivec2 b) { return a.x == b.x && a.y == b.y; }
static bool operator!=(ivec2 a, ivec2 b) { return !(a == b); }
static ivec2 min(ivec2 a, ivec2 b) { return {std::min(a.x, b.x), std::min(a.y, b.y)}; }
static ivec2 max(ivec2 a, ivec2 b) { return {std::max(a.x, b.x), std::max(a.y, b.y)}; }
static vec2 min(vec2 a, vec2 b) { return {std::min(a.x, b.x), std::min(a.y, b.y)}; }
static vec2 max(vec2 a, vec2 b) { return {std::max(a.x, b.x), std::max(a.y, b.y)}; }
static bvec2 greaterThanEqual(ivec2 a, ivec2 b) { return {a.x >= b.x, a.y >= b.y}; }
static bool any(bvec2 b) { return b.x || b.y; }
static vec3 operator+(vec3 a, float b) { return a + vec3(b); }
static vec3 operator*(vec3 a, float b) { return a * vec3(b); }
static vec3& operator+=(vec3& a, vec3 b) { return a = a + b; }
static vec3& operator-=(vec3& a, vec3 b) { return a = a - b; }
static vec3& operator*=(vec3& a, vec3 b) { return a = a * b; }
static vec3& operator*=(vec3& a, float b) { return a = a * b; }
static vec2& operator+=(vec2& a, vec2 b) { return a = a + b; }
static vec2& operator-=(vec2& a, vec2 b) { return a = a - b; }
static vec2& operator*=(vec2& a, vec2 b) { return a = a * b; }
static vec2& operator*=(vec2& a, float b) { return a = a * b; }
static ivec2& operator+=(ivec2& a, ivec2 b) { return a = a + b; }
static ivec2& operator-=(ivec2& a, ivec2 b) { return a = a - b; }
static ivec2& operator+=(ivec2& a, int b) { return a = a + b; }
static ivec2& operator-=(ivec2& a, int b) { return a = a - b; }
static float fract(float x) { return x - std::floor(x); }
static float smoothstep(float e0, float e1, float x) {
    const float t = clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
static vec3 mix(vec3 a, vec3 b, float t) { return a * (1.0f - t) + b * t; }
struct sampler2D { const Picture* p = nullptr; };
struct image2D {
    int w = 0, h = 0;
    std::vector<vec3> px;
    std::vector<int> stores;
    long alpha_off = 0;
};
static struct { ivec2 xy; } gl_GlobalInvocationID;
static ivec2 textureSize(const sampler2D& s, int lod) {
    reads.undefined += lod != 0;
    return ivec2(s.p->w, s.p->h);
}
static vec4 texelFetch(const sampler2D& s, ivec2 a, int lod) {
    if (s.p == reads.pic) reads.fetches++, reads.at(a.x, a.y);
    if (lod != 0 || a.x < 0 || a.y < 0 || a.x >= s.p->w || a.y >= s.p->h) {
        reads.undefined++;
        return vec4(vec3(0.0f), 0.0f);
    }
    return vec4(s.p->at(a.x, a.y), s.p->alpha);
}
// (the pass's samplers: linear, clamped to the edge, vk_framegen.cpp; the views have one level, so any lod reads it)
static vec4 textureLod(const sampler2D& s, vec2 uv, float) {
    const float fx = uv.x * (float)s.p->w - 0.5f, fy = uv.y * (float)s.p->h - 0.5f;
    const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const float ax = fx - (float)x0, ay = fy - (float)y0;
    auto at = [&](int x, int y) { return s.p->at(std::min(std::max(x, 0), s.p->w - 1), std::min(std::max(y, 0), s.p->h - 1)); };
    if (s.p == reads.pic) {
        reads.samples++;
        for (int j = 0; j < 2; j++)
            for (int i = 0; i < 2; i++)
                if ((i ? ax : 1.0f - ax) * (j ? ay : 1.0f - ay) >= 1.0f / 512.0f)
                    reads.at(std::min(std::max(x0 + i, 0), s.p->w - 1), std::min(std::max(y0 + j, 0), s.p->h - 1));
    }
    return vec4((1.0f - ay) * ((1.0f - ax) * at(x0, y0) + ax * at(x0 + 1, y0)) +
                ay * ((1.0f - ax) * at(x0, y0 + 1) + ax * at(x0 + 1, y0 + 1)), s.p->alpha);
}
static ivec2 imageSize(const image2D& i) { return ivec2(i.w, i.h); }
static void imageStore(image2D& i, ivec2 g, vec4 v) {
    CHECK(g.x >= 0 && g.y >= 0 && g.x < i.w && g.y < i.h);
    i.px[(size_t)g.y * i.w + g.x] = v.rgb;
    i.stores[(size_t)g.y * i.w + g.x]++;
    i.alpha_off += v.a != 1.0f;
}
static Picture random_picture(int w, int h, float steps, uint32_t seed) {
    Picture p;
    p.w = w, p.h = h;
    p.px.resize((size_t)w * h);
    auto code = [&] { seed = seed * 1664525u + 1013904223u; return (float)((seed >> 8) % ((uint32_t)steps + 1)) / steps; };
    for (vec3& v : p.px) {
        const float r = code(), g = code(), b = code();
        v = vec3(r, g, b);
    }
    return p;
}
'''

RUN = r'''
// (a dispatch as framegen_scale makes it, vk_framegen.cpp pass(): (w + 7) / 8 by (h + 7) / 8 groups of the shader's own
// local size, so invocations past the window's edge too; the push constants framegen_scale's bytes, its struct's layout,
// which the shader's must match; side 1's 1/8 picture a grey one, read only beside a menu)
static void dispatch(const Picture& pic, int mode, int side, const int* crop, int dw, int dh) {
    static Picture grey;
    grey.w = grey.h = 4, grey.px.assign(16, vec3(0.5f));
    src.p = &pic, small.p = &grey;
    dst.w = dw, dst.h = dh, dst.alpha_off = 0;
    dst.px.assign((size_t)dw * dh, vec3(-1.0f)), dst.stores.assign((size_t)dw * dh, 0);
    const float x0 = side ? 0.125f : 0.0f;
    const struct { int mode; float x0, x1; int side; int crop[4]; } host{mode, x0, 1.0f - x0, side, {crop[0], crop[1], crop[2], crop[3]}};
    static_assert(sizeof host == sizeof pc, "the shader's push constants are not framegen_scale's");
    std::memcpy(&pc, &host, sizeof host);
    reads = Reads{};
    reads.pic = &pic, reads.lo_x = crop[0], reads.lo_y = crop[1], reads.hi_x = crop[0] + crop[2] - 1, reads.hi_y = crop[1] + crop[3] - 1;
    for (int y = 0; y < (dh + 7) / 8 * kLocalY; y++)
        for (int x = 0; x < (dw + 7) / 8 * kLocalX; x++) {
            gl_GlobalInvocationID.xy = ivec2(x, y);
            shader_main();
        }
}
static long not_stored_once() {
    long n = 0;
    for (int s : dst.stores) n += s != 1;
    return n;
}
static void check(const char* build) {
    // (pictures of random codes of the build's destination, kSteps: the whole picture, cropped at an odd corner and size,
    // cropped past the picture's padding, and a small one)
    struct Case { int w, h, crop[4]; bool filters; };
    const Case cases[] = {{1280, 720, {0, 0, 1280, 720}, false}, {2560, 1440, {7, 3, 1281, 719}, true},
                          {2560, 1600, {0, 80, 2560, 1440}, false}, {2560, 1440, {1, 1, 2559, 1439}, false},
                          {64, 48, {5, 9, 37, 21}, true}};
    uint32_t seed = 7;
    for (const Case& c : cases) {
        const Picture pic = random_picture(c.w, c.h, kSteps, seed++);
        const int cw = c.crop[2], ch = c.crop[3];
        // (mode 3 at the window's own size: every window pixel stored once, opaque, its picture pixel's value exactly, one
        // read a pixel, none sampled, nothing undefined)
        dispatch(pic, 3, 0, c.crop, cw, ch);
        long wrong = 0;
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++) {
                const vec3 got = dst.px[(size_t)y * cw + x], want = pic.at(c.crop[0] + x, c.crop[1] + y);
                wrong += !(got.r == want.r && got.g == want.g && got.b == want.b);
            }
        const bool ok = !wrong && !not_stored_once() && !dst.alpha_off && !reads.outside && reads.fetches == (long)cw * ch &&
                        !reads.samples && !reads.undefined;
        if (!ok)
            std::fprintf(stderr, "%s, mode 3, %dx%d crop %d,%d %dx%d: %ld pixels not the picture's, %ld not stored once, %ld "
                         "not opaque, %ld reads outside the crop, %ld reads, %ld sampled, %ld undefined\n", build, c.w, c.h,
                         c.crop[0], c.crop[1], cw, ch, wrong, not_stored_once(), dst.alpha_off, reads.outside, reads.fetches,
                         reads.samples, reads.undefined);
        CHECK(ok);
        // (and in a window of any other size, larger or smaller either way: still each pixel stored once, opaque, every
        // read inside the crop, sampled or not, nothing undefined)
        if (c.filters)
            for (const auto& s : {std::pair{9, -5}, std::pair{-9, 5}, std::pair{9, 5}, std::pair{-9, -5}}) {
                dispatch(pic, 3, 0, c.crop, cw + s.first, ch + s.second);
                if (not_stored_once() || dst.alpha_off || reads.outside || reads.undefined)
                    std::fprintf(stderr, "%s, mode 3, crop %dx%d in %dx%d: %ld not stored once, %ld not opaque, %ld reads "
                                 "outside the crop, %ld undefined\n", build, cw, ch, cw + s.first, ch + s.second,
                                 not_stored_once(), dst.alpha_off, reads.outside, reads.undefined);
                CHECK(!not_stored_once() && !dst.alpha_off && !reads.outside && !reads.undefined);
            }
        // (Catmull-Rom, Lanczos and the plain filter (Off's, beside menu sides) at the window's own size come to the same
        // codes, the value mode 3 stores, every read in the crop: 8-bit pictures with a GPU's division 3 steps off; 10-bit
        // ones with exact division)
        if (c.filters)
            for (int mode : {0, 1, 2}) {
                div_ulps = kSteps < 256.0f ? 3 : 0;
                dispatch(pic, mode, 0, c.crop, cw, ch);
                div_ulps = 0;
                long off = 0;
                for (int y = 0; y < ch; y++)
                    for (int x = 0; x < cw; x++) {
                        const vec3 got = dst.px[(size_t)y * cw + x], want = pic.at(c.crop[0] + x, c.crop[1] + y);
                        off += std::lround(got.r * kSteps) != std::lround(want.r * kSteps) ||
                               std::lround(got.g * kSteps) != std::lround(want.g * kSteps) ||
                               std::lround(got.b * kSteps) != std::lround(want.b * kSteps);
                    }
                if (off || not_stored_once() || dst.alpha_off || reads.outside || reads.undefined)
                    std::fprintf(stderr, "%s, mode %d, %dx%d crop %d,%d %dx%d: %ld pixels off the picture's codes, %ld not stored "
                                 "once, %ld not opaque, %ld reads outside the crop, %ld undefined\n", build, mode, c.w, c.h,
                                 c.crop[0], c.crop[1], cw, ch, off, not_stored_once(), dst.alpha_off, reads.outside,
                                 reads.undefined);
                CHECK(!off && !not_stored_once() && !dst.alpha_off && !reads.outside && !reads.undefined);
            }
    }
    std::printf("PASS: fg_scale.comp run (%s): at the window's own size mode 3 stores each pixel's own value, read once and "
                "exactly, the filters come to its codes, and every read stays in the crop\n", build);
}
'''


# (GLSL's floating-point literals are floats: so are they here, where C++'s would be doubles)
FLOAT_LITERAL = re.compile(r"(?<![\w.])(\d+\.\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+)(?![\w.])")


def shader_as_cpp(text):
    """fg_scale.comp as C++: its #version line out, its local size kLocalX and kLocalY, its bindings and push constants
    plain variables, main() a function each invocation calls, its floating-point literals floats."""
    t = re.sub(r"(?m)^#version.*$", "", text)
    size = re.search(r"layout\s*\(((?:[^()]|\([^()]*\))*\blocal_size_x\b(?:[^()]|\([^()]*\))*)\)\s*in\s*;", t)
    dims = {}
    if size:
        depth, part, parts = 0, "", []
        for ch in size.group(1) + ",":
            depth += (ch == "(") - (ch == ")")
            if ch == "," and depth == 0:
                parts.append(part)
                part = ""
            else:
                part += ch
        dims = {k.strip(): v.strip() for k, _, v in (x.partition("=") for x in parts)}
    if not size or dims.get("local_size_z", "1") != "1":
        raise SystemExit("fg_scale.comp: no local size of x (and y): update shader_as_cpp in this test")
    t = t[:size.start()] + "static const int kLocalX = (%s), kLocalY = (%s);" % (dims["local_size_x"], dims.get("local_size_y", "1")) + \
        t[size.end():]
    t = re.sub(r"layout\(push_constant\)\s*uniform\s+(\w+)\s*\{", r"static struct \1 {", t)
    t = re.sub(r"layout\([^)]*\)\s*uniform\s+(?:writeonly\s+|readonly\s+)?", "static ", t)
    t = re.sub(r"\bvoid\s+main\s*\(\s*(?:void\s*)?\)", "void shader_main()", t)
    t = FLOAT_LITERAL.sub(r"\1f", t)
    for left in ("layout(", "uniform "):
        if left in t:
            raise SystemExit("fg_scale.comp: `%s` left after turning it into C++: update shader_as_cpp in this test" % left)
    if "void shader_main()" not in t:
        raise SystemExit("fg_scale.comp: no main(): update shader_as_cpp in this test")
    return t


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--glslang", default="glslangValidator")
    a = p.parse_args()
    comp = SHADERS / "fg_scale.comp"
    text = comp.read_text(encoding="utf-8")
    # (FG_SCALE_PQ: the destination RGB10A2, the dither less than one of its steps; else RGBA8 and 8 bits)
    pq = re.search(r"#ifdef FG_SCALE_PQ\n(.*?)#else\n(.*?)#endif", text, re.S)
    if not pq or "layout(binding = 1, rgb10_a2) uniform writeonly image2D dst;" not in pq.group(1) or \
            "const float kSteps = 1023.0;" not in pq.group(1) or \
            "layout(binding = 1, rgba8) uniform writeonly image2D dst;" not in pq.group(2) or \
            "const float kSteps = 255.0;" not in pq.group(2) or "/ kSteps; }" not in text:
        raise SystemExit("fg_scale.comp: FG_SCALE_PQ does not make the destination RGB10A2 (and its dither 10-bit steps)")
    with tempfile.TemporaryDirectory(prefix="fg-sharpen-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        if "clamp(size / vec2(imageSize(dst)), vec2(1.0), vec2(kMaxStretch))" not in block(text, "vec3 filtered("):
            raise SystemExit("filtered() does not stretch its filter by the picture's pixels per window pixel")
        filt = "\n".join(re.search(r"const float %s = [^;]*;" % n, text).group(0).replace("const", "static const")
                         for n in ("PI", "kMaxStretch"))
        filt += "".join("\nstatic " + block(text, f) for f in ("float lanczos2(", "float catmull(", "float tent(",
                                                             "float kernel(", "float reach("))
        cpp.write_text(SHIM + "using std::abs;\nusing std::sin;\nstatic struct { int mode; } pc;\n" + filt + FILTER,
                       encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        # (the shader itself, both builds, over every invocation: mode 3 and the filters at the window's own size)
        shader = shader_as_cpp(text)
        run_cpp, run_exe = Path(tmp) / "run.cpp", Path(tmp) / ("run.exe" if os.name == "nt" else "run")
        # (VULKAN: glslang -V's, as the shader's own build)
        run_cpp.write_text(SHIM + GLSL_SHIM + "#define VULKAN 100\nnamespace sdr {\n" + shader + RUN + "}\n#define FG_SCALE_PQ\nnamespace pq {\n" +
                           shader + RUN + "}\n#undef FG_SCALE_PQ\nint main() {\n    sdr::check(\"RGBA8\");\n"
                           "    pq::check(\"FG_SCALE_PQ, RGB10A2\");\n}\n", encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Wno-unused-function", str(run_cpp), "-o", str(run_exe)],
                       check=True)
        subprocess.run([str(run_exe)], check=True)
        glslang = shutil.which(a.glslang)
        if not glslang:
            print("PASS (no %s: the shader's compile not checked)" % a.glslang)
            return
        for name, var, defines in HEADERS:
            compile_header(glslang, comp, Path(tmp) / name, var, defines)
        print("PASS: fg_scale.comp compiles, as it is and with FG_SCALE_PQ")


if __name__ == "__main__":
    main()

// (longshot) A look at the picture itself, so that the log says when it is white, black or not a number, and where on its way it became
// so: the 3D scene the game gives its upscale, that scene upscaled, and the picture shown with the HUD. A player's screen was all white
// and nothing in the log could say why; another's flashed black for half a second. Nine texels of each, ten times a second
// (d3d_picture_watch.cpp). What needs no Direct3D is
// here: tests/test_d3d12_picture_watch.py runs it.
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace d3d {

enum class TexelKind : uint8_t { none, rgba8, bgra8, rgb10a2, r11g11b10f, rgb9e5, rgba16f };
constexpr uint32_t texel_bytes(TexelKind k) { return k == TexelKind::none ? 0 : k == TexelKind::rgba16f ? 8 : 4; }

/// A float of 5 bits of exponent and `bits` of fraction, no sign (R11G11B10F's channels, and a half's without its sign)
inline float small_float(uint32_t v, uint32_t bits) {
    const uint32_t e = v >> bits & 31, m = v & ((1u << bits) - 1);
    if (e == 31) return m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    return e ? std::ldexp(1.0f + (float)m / (float)(1u << bits), (int)e - 15) : std::ldexp((float)m / (float)(1u << bits), -14);
}

using Texel = std::array<float, 3>;
inline Texel texel_of(TexelKind k, const uint8_t* p) {
    uint32_t v = 0;
    if (k != TexelKind::none) std::memcpy(&v, p, 4);
    switch (k) {
    case TexelKind::rgba8: return {(v & 255) / 255.0f, (v >> 8 & 255) / 255.0f, (v >> 16 & 255) / 255.0f};
    case TexelKind::bgra8: return {(v >> 16 & 255) / 255.0f, (v >> 8 & 255) / 255.0f, (v & 255) / 255.0f};
    case TexelKind::rgb10a2: return {(v & 1023) / 1023.0f, (v >> 10 & 1023) / 1023.0f, (v >> 20 & 1023) / 1023.0f};
    case TexelKind::r11g11b10f: return {small_float(v & 2047, 6), small_float(v >> 11 & 2047, 6), small_float(v >> 22, 5)};
    case TexelKind::rgb9e5: {
        const float scale = std::ldexp(1.0f, (int)(v >> 27) - 24);
        return {(float)(v & 511) * scale, (float)(v >> 9 & 511) * scale, (float)(v >> 18 & 511) * scale};
    }
    case TexelKind::rgba16f: {
        uint16_t h[3];
        std::memcpy(h, p, sizeof h);
        Texel t;
        for (int i = 0; i < 3; i++) t[(size_t)i] = (h[i] & 0x8000 ? -1.0f : 1.0f) * small_float(h[i] & 0x7FFFu, 10);
        return t;
    }
    case TexelKind::none: break;
    }
    return {};
}

/// How one of the three looks. gone: there was none to look at (no 3D in a menu, a format not read here)
enum class Seen : uint8_t { gone, picture, white, black, broken };
constexpr const char* seen_name(Seen s) {
    constexpr const char* names[] = {"not there", "a picture", "white", "black", "not a number"};
    return names[(size_t)s];
}

constexpr int kLooks = 9;   // (three by three, away from the edges)
struct Look {
    Seen seen = Seen::gone;
    Texel middle{};
    int dark = 0;   // (how many of the nine are black)
};
/// (white or black: eight of the nine, as the HUD's text or a heart may be under one)
inline Look look_of(const std::array<Texel, kLooks>& t) {
    Look l{Seen::picture, t[kLooks / 2]};
    int white = 0, black = 0;
    for (const Texel& x : t) {
        bool finite = true, all_white = true, all_black = true;
        for (const float c : x) finite &= std::isfinite(c), all_white &= c >= 0.95f, all_black &= std::fabs(c) <= 0.004f;
        if (!finite) return l.seen = Seen::broken, l.middle = x, l;
        white += all_white, black += all_black;
    }
    l.dark = black;
    if (white >= kLooks - 1) l.seen = Seen::white;
    else if (black >= kLooks - 1) l.seen = Seen::black;
    return l;
}

enum class Place : uint8_t { scene, upscaled, shown };
constexpr int kPlaces = 3;
using Looks = std::array<Look, kPlaces>;

/// When the log is told. A story's fade to white or a loading screen is over in a look or two, so what is wrong has to be there at
/// kHeld looks in a row, and again as it is over
class PictureWatch {
public:
    static constexpr int kHeld = 3;    // (looks)
    static constexpr int kMost = 8;    // (lines a run of each: black loading screens leave the white ones theirs)

    /// The line for the log, or an empty one
    std::string saw(const Looks& l, int64_t present) {
        const Seen now = worst(l);
        if (now != seen_) seen_ = now, since_ = present, looks_ = 0;
        if (++looks_ != kHeld || now == told_ || lines_[(size_t)now] >= kMost) return {};
        const bool wrong = now != Seen::picture;
        if (!wrong && told_ == Seen::gone) return told_ = now, std::string();   // (a run that was well from its start on: nothing to say)
        told_ = now, lines_[(size_t)now]++;
        char b[400];
        if (!wrong) {
            snprintf(b, sizeof b, "the picture is there again since present %lld", (long long)since_);
            return b;
        }
        snprintf(b, sizeof b, "the picture is %s since present %lld: the 3D scene %s, upscaled %s, on the screen %s", seen_name(now),
                 (long long)since_, part(l[0]).c_str(), part(l[1]).c_str(), part(l[2]).c_str());
        return b;
    }

private:
    /// What is on the screen, unless something before it is no number
    static Seen worst(const Looks& l) {
        for (const Look& x : l)
            if (x.seen == Seen::broken) return Seen::broken;
        return l[(size_t)Place::shown].seen == Seen::gone ? Seen::picture : l[(size_t)Place::shown].seen;
    }
    static std::string part(const Look& l) {
        if (l.seen == Seen::gone) return seen_name(l.seen);
        char b[96];
        snprintf(b, sizeof b, "%s (%.3g %.3g %.3g)", seen_name(l.seen), (double)l.middle[0], (double)l.middle[1], (double)l.middle[2]);
        return b;
    }
    Seen seen_ = Seen::gone, told_ = Seen::gone;
    int64_t since_ = 0;
    int looks_ = 0, lines_[5]{};
};

/// A black flash: the 3D scene black for a moment in the midst of a picture, as where a pass that lights it was left out. Told as it
/// is over, with what was left out in the pictures before it and in it: what the two differ in is what to look for. Seven of the
/// nine are enough, as what glows (Navi) and the HUD are still drawn; a fade goes dark by and by, and has more dark before it
class FlashWatch {
public:
    static constexpr int64_t kLongest = 2'000'000'000;   // (ns; longer is a loading screen's, or PictureWatch's)
    static constexpr int kBefore = 3;                    // (looks with a picture before it)
    static constexpr int kMost = 12;                     // (lines a run)

    /// left: what was left out since the look before this one (left_out_lately). The line for the log, or an empty one
    std::string saw(const Look& scene, const Look& shown, int64_t present, int64_t ns, const std::string& left) {
        const bool has_scene = scene.seen != Seen::gone;
        const Look& l = has_scene ? scene : shown;   // (no upscale to look at: what is shown, HUD and all)
        if (has_scene != scene_) scene_ = has_scene, good_ = 0, from_ = 0;   // (a menu opened or closed: not the same picture)
        if (l.seen != Seen::gone && l.dark <= kLooks / 3) {
            std::string line;
            if (from_ && ns - from_ <= kLongest && told_ < kMost) {
                told_++;
                line = "the 3D scene was black for " + std::to_string((ns - from_) / 1'000'000) + " ms from present " + std::to_string(present_) +
                       " on, in the midst of a picture. Left out at the last look before it: " + said(before_) + "; at its first: " + said(in_);
            }
            if (from_) good_ = 0, from_ = 0;
            good_++, before_ = left;
            return line;
        }
        if (from_) return {};
        if (l.seen != Seen::gone && l.dark >= kLooks - 2 && good_ >= kBefore) from_ = ns, present_ = present, in_ = left;
        good_ = 0;
        return {};
    }

private:
    static std::string said(const std::string& left) { return left.empty() ? "nothing" : left; }
    bool scene_ = false;
    int good_ = 0, told_ = 0;
    int64_t from_ = 0, present_ = 0;   // (0: no flash now)
    std::string before_, in_;
};

}  // namespace d3d

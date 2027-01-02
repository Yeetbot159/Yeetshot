// (longshot) What the mods' output effects on this back end (d3d_effects.cpp) decide without Direct3D: when one is stopped for its
// GPU time, which registers its pass reads, what the renderer writes into its params, how much memory its images may take, and which
// vertex stage links with its shader. The rules are the Vulkan back end's (gpu/vk/vk_effects.cpp; docs/dev/reference/
// architecture.md#screen-effects). No Windows call here: tests/test_d3d12_effects.py runs it.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "../vk/fx_list.h"

namespace d3d::fx_plan {

// ---- an effect's GPU time ----
constexpr int kSamples = 8;   // (GPU times measured before the average is judged)
constexpr int kSpikes = 3;    // (samples in a row far over the budget that stop an effect)
struct Time {
    double avg_us = 0;
    int samples = 0, spikes = 0;
};
/// One more GPU time. True: over the budget, on average or three times in a row far over (one slow frame stops nothing)
inline bool measured(Time& t, double us, uint32_t budget_us) {
    t.avg_us = t.samples ? t.avg_us * 0.9 + us * 0.1 : us;
    t.samples++;
    t.spikes = us > 8.0 * budget_us ? t.spikes + 1 : 0;
    return (t.samples >= kSamples && t.avg_us > budget_us) || t.spikes >= kSpikes;
}
/// Longshot's own system mods' effects are kept whatever they take: a row the menu shows on stays on
inline bool budget_exempt(const char* mod) { return mod && !std::strncmp(mod, "system/", 7); }

/// Whether an output effect is drawn in this frame, by its `when` and whether the frame drew the game's 3D world
inline bool drawn_now(int when, bool world) { return when == GAME_OUT_ALWAYS || (when == GAME_OUT_WORLD) == world; }

/// (present's count) An effect drawn this many presents ago at most is said to run
constexpr uint64_t kRunsFor = 3;
inline int state_of(bool failed, bool player_off, bool unsupported, bool on, uint64_t ran, uint64_t now) {
    if (failed) return MKWVK_FX_STOPPED;
    if (player_off) return MKWVK_FX_WAITING;
    if (unsupported) return MKWVK_FX_UNSUPPORTED;
    return on && ran && now - ran <= kRunsFor ? MKWVK_FX_RUNNING : MKWVK_FX_WAITING;
}

// ---- a pass's inputs and params ----
/// The register of the texture at `binding`, `declared` the bindings the shader has (a bit each): the translator gives the registers
/// in the bindings' order, from 0, with none left out (d3d_shader.cpp rebind)
inline uint32_t register_of(uint32_t declared, uint32_t binding) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < binding; b++) n += declared >> b & 1;
    return n;
}
/// What input `in` of pass k samples: -1 the picture the effect was given, else that pass's image
inline int source_of(const GameOutInput& in, uint32_t k) {
    if (in.from == GAME_OUT_FROM_PICTURE || (in.from == GAME_OUT_FROM_PREVIOUS && !k)) return -1;
    return in.from == GAME_OUT_FROM_STEP ? (int)in.step : (int)k - 1;
}
struct Size {
    uint32_t w = 0, h = 0;
};
/// The params the renderer writes each frame, into the pass's block: the sizes of its first input, of its image and of the picture,
/// whether the frame drew the world, and an SDR picture's light (this back end presents no HDR)
inline void fill(uint8_t block[MKWVK_FX_PARAM_BYTES], const GameOutStep& o, Size first, Size target, Size output, bool world) {
    for (uint32_t i = 0; i < o.nfills && i < GAME_OUT_FILLS; i++) {
        const auto size4 = [](Size s, float v[4]) {
            v[0] = (float)s.w, v[1] = (float)s.h, v[2] = 1.0f / (float)std::max(1u, s.w), v[3] = 1.0f / (float)std::max(1u, s.h);
            return 4u;
        };
        float v[4]{};
        uint32_t n = 1;
        switch (o.fills[i].what) {
        case GAME_FILL_SOURCE_SIZE: n = size4(first, v); break;
        case GAME_FILL_OUTPUT_SIZE: n = size4(target, v); break;
        case GAME_FILL_FINAL_VIEWPORT_SIZE: n = size4(output, v); break;
        case GAME_FILL_HDR: break;
        case GAME_FILL_PAPER_WHITE: case GAME_FILL_PEAK_NITS: v[0] = 80.0f; break;
        case GAME_FILL_WORLD_DRAWN: v[0] = world ? 1.0f : 0.0f; break;
        default: continue;
        }
        const uint32_t at = o.fills[i].offset;
        if (at <= MKWVK_FX_PARAM_BYTES && MKWVK_FX_PARAM_BYTES - at >= 4 * n) std::memcpy(block + at, v, 4 * n);
    }
}
/// The first column right of an effect's before/after line (split 0 to 1 of the width; below 0 none: 0)
inline uint32_t split_at(float split, uint32_t w) { return split >= 0.0f ? std::min(w, (uint32_t)(split * (float)w + 0.5f)) : 0; }

// ---- its images' memory ----
inline uint32_t texel_bytes(uint32_t format) { return format == GAME_OUT_RGBA32F ? 16 : format == GAME_OUT_RGBA8 ? 4 : 8; }
/// The memory the images between an effect's passes take, for a picture of w x h (its last pass draws the picture itself)
inline uint64_t images_bytes(const std::vector<GameOutStep>& steps, uint32_t w, uint32_t h) {
    uint64_t n = 0;
    for (size_t k = 0; k + 1 < steps.size(); k++) {
        const fx_list::StepSize z = fx_list::step_size(steps[k], false, w, h);
        n += (uint64_t)z.w * z.h * texel_bytes(steps[k].format);
    }
    return n;
}
/// The most all effects' images may take together: 48 MB where the process has a limit of its own (RX_D3D12_HARD_LIMIT_MB, a
/// console: a 4K picture and the CRT filter's largest raster fit), else 512 MB. A mod may ask for images of four times the picture
/// each way, in full floats
constexpr uint64_t images_most(bool limited) { return (limited ? 48ull : 512ull) << 20; }
/// Whether a screen effect (gfx.effect) at this point is drawn here: before the gameplay upscale, after it and before the HUD (in this
/// game the last two are one moment). depth: it samples the scene's. Null: it is; else why not, as its mod is told
inline const char* point_why(int point, bool depth) {
    if (point != MKWVK_FX_BEFORE_UPSCALE && point != MKWVK_FX_AFTER_UPSCALE && point != MKWVK_FX_BEFORE_HUD)
        return "the Direct3D 12 renderer draws no effects after a program's draws yet";
    return depth ? "the Direct3D 12 renderer gives effects no scene depth yet" : nullptr;
}
/// A shader of the renderer's with its constant_id bool on, which is off in the words as they are (fx_load.comp's kSquare, fx_store.comp's
/// kRoot: the picture before the upscale is the square root of the colour)
inline std::vector<uint32_t> constant_on(const uint32_t* words, size_t n) {
    std::vector<uint32_t> w(words, words + n);
    for (size_t k = 5; k < w.size() && w[k] >> 16; k += w[k] >> 16)
        if ((w[k] & 0xFFFF) == 49) w[k]--;   // (OpSpecConstantFalse; 48 is OpSpecConstantTrue)
    return w;
}
/// A screen effect as the one pass of an output effect: over the picture, as large as it, into the picture's own format
inline GameOutStep screen_step() {
    GameOutStep o{};
    o.scale = 1.0f, o.ninputs = 1;
    return o;
}
/// The memory the screen effects of one side of the upscale take, however many run: two images of the picture's size in its own R11G11B10F, drawn by turns
inline uint64_t screen_bytes(uint32_t w, uint32_t h) { return 2 * (uint64_t)w * h * 4; }
/// Direct3D 12's largest texture side
constexpr uint32_t kSideMost = 16384;
inline bool sides_fit(const std::vector<GameOutStep>& steps, uint32_t w, uint32_t h) {
    for (size_t k = 0; k + 1 < steps.size(); k++) {
        const fx_list::StepSize z = fx_list::step_size(steps[k], false, w, h);
        if (z.w > kSideMost || z.h > kSideMost) return false;
    }
    return true;
}

// ---- the stages' link ----
struct Linked {
    std::string name;
    uint32_t index = 0, reg = 0;
};
/// What a DXIL container's signature part (ISG1 its inputs, OSG1 its outputs) names, each with its register. Empty: no such part
inline std::vector<Linked> signature(const std::vector<uint8_t>& c, const char part[5]) {
    std::vector<Linked> out;
    const auto u32 = [&](size_t at) {
        uint32_t v = 0;
        if (at + 4 <= c.size()) std::memcpy(&v, c.data() + at, 4);
        return v;
    };
    if (c.size() < 32 || std::memcmp(c.data(), "DXBC", 4)) return out;
    for (uint32_t i = 0, parts = u32(28); i < parts && 36 + 4 * (size_t)i <= c.size(); i++) {
        const size_t at = u32(32 + 4 * (size_t)i), n = u32(at + 4), body = at + 8;
        if (body + n > c.size() || std::memcmp(c.data() + at, part, 4)) continue;
        const uint32_t count = u32(body), first = u32(body + 4);
        for (uint32_t k = 0; k < count && first + 32 * ((size_t)k + 1) <= n; k++) {   // (stream, name, index, system value, type, register, masks)
            const size_t e = body + first + 32 * (size_t)k, name = u32(e + 4);
            if (name >= n) return {};
            const char* const text = (const char*)c.data() + body + name;
            out.push_back({std::string(text, strnlen(text, n - name)), u32(e + 8), u32(e + 20)});
        }
        return out;
    }
    return out;
}
/// Whether a vertex stage gives a fragment stage each input it reads, in the register it reads it from: what Direct3D 12 asks
inline bool links(const std::vector<Linked>& out, const std::vector<Linked>& in) {
    return std::all_of(in.begin(), in.end(), [&](const Linked& i) {
        return std::any_of(out.begin(), out.end(), [&](const Linked& o) { return o.name == i.name && o.index == i.index && o.reg == i.reg; });
    });
}

/// How many bytes of a UTF-8 text go into `most`, cut at a character's end
inline size_t cut(std::string_view s, size_t most) {
    size_t n = std::min(s.size(), most);
    while (n > 0 && n < s.size() && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return n;
}

}  // namespace d3d::fx_plan

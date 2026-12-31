// (longshot) The state the game's draws had, for the pipelines Precompile makes before play (docs/d3d12.md section 3.9;
// d3d_drawlist.cpp). A draw's pipeline is its shaders and this state. What play asked for is kept in a file, so that the pipelines can be
// made again when an update changed the shaders. The lists players sent for Vulkan (assets/pipeline_states) name some 80,000 more, but
// Vulkan sets the culling, the depth bias and the depth and stencil test beside the pipeline, so they do not say those. DrawGuess gives
// what draws like it had on this console. A wrong guess costs its time alone: the game takes a pipeline by all of its state.
// Hashes and state only, nothing of the game's: d3d_drawshare.h is how players share it. No Direct3D here: tests/test_d3d12_draw_states.py runs it.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace d3d {

/// What the lists do not say: culling, which side is the front, the depth bias (3), the depth and stencil test (14), the strip cut
constexpr size_t kDrawHidden = 20;
using DrawHidden = std::array<uint32_t, kDrawHidden>;
/// What they do: blending (82), fill, depth clip, multisampling, topology, sample mask, and the targets (11)
constexpr size_t kDrawSeen = 98;
constexpr size_t kDrawElements = 16, kDrawElementWords = 6;

struct DrawState {
    uint64_t program = 0;   // (its key: the game's shaders and how they are read, the same in every build)
    uint64_t code = 0;      // (its shaders as translated: which variant of the program it was)
    std::array<uint32_t, kDrawSeen> seen{};
    DrawHidden hidden{};
    uint32_t elements = 0, pad = 0;
    std::array<uint32_t, kDrawElements * kDrawElementWords> element{};   // (semantic index, format, slot, offset, class, step)
};
static_assert(std::is_trivially_copyable_v<DrawState> && sizeof(DrawState) == 16 + 4 * (kDrawSeen + kDrawHidden + 2 + 96), "a file's record");

/// (d: a D3D12_GRAPHICS_PIPELINE_STATE_DESC) f(field) for each field a DrawState's `seen` holds, in its order. The three that are
/// always the same (fixed_state) are not among them
template <class D, class F>
void draw_seen(D& d, F&& f) {
    f(d.BlendState.AlphaToCoverageEnable), f(d.BlendState.IndependentBlendEnable);
    for (auto& t : d.BlendState.RenderTarget) {
        f(t.BlendEnable), f(t.LogicOpEnable), f(t.SrcBlend), f(t.DestBlend), f(t.BlendOp), f(t.SrcBlendAlpha), f(t.DestBlendAlpha);
        f(t.BlendOpAlpha), f(t.LogicOp), f(t.RenderTargetWriteMask);
    }
    f(d.RasterizerState.FillMode), f(d.RasterizerState.DepthClipEnable), f(d.RasterizerState.MultisampleEnable);
    f(d.PrimitiveTopologyType), f(d.SampleMask);
    for (auto& t : d.RTVFormats) f(t);
    f(d.NumRenderTargets), f(d.DSVFormat), f(d.SampleDesc.Count);
}
/// The same for `hidden`
template <class D, class F>
void draw_hidden(D& d, F&& f) {
    auto& r = d.RasterizerState;
    auto& z = d.DepthStencilState;
    f(r.CullMode), f(r.FrontCounterClockwise), f(r.DepthBias), f(r.DepthBiasClamp), f(r.SlopeScaledDepthBias);
    f(z.DepthEnable), f(z.DepthWriteMask), f(z.DepthFunc), f(z.StencilEnable), f(z.StencilReadMask), f(z.StencilWriteMask);
    for (auto* s : {&z.FrontFace, &z.BackFace}) f(s->StencilFailOp), f(s->StencilDepthFailOp), f(s->StencilPassOp), f(s->StencilFunc);
    f(d.IBStripCutValue);
}
/// Each a word, from the description or into it. false: there are not as many fields as words
template <size_t N, class D, class Walk>
bool draw_words(std::array<uint32_t, N>& w, const D& d, Walk&& walk) {
    size_t n = 0;
    walk(d, [&](const auto& field) {
        static_assert(sizeof field <= 4);
        if (n < N) w[n] = 0, std::memcpy(&w[n], &field, sizeof field);
        n++;
    });
    return n == N;
}
template <size_t N, class D, class Walk>
bool draw_unwords(const std::array<uint32_t, N>& w, D& d, Walk&& walk) {
    size_t n = 0;
    walk(d, [&](auto& field) {
        if (n < N) std::memcpy(&field, &w[n], sizeof field);
        n++;
    });
    return n == N;
}

inline uint64_t draw_hash(const void* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    const uint8_t* const b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

/// The draws' states kept between runs, each once. One thread at a time
class DrawStates {
public:
    static constexpr size_t kMost = 16384;   // (14 MB; a long session asks for some 2,500)
    static constexpr uint32_t kMagic = 0x53443344, kFormat = 1;   // ("D3DS")

    DrawStates() = default;
    DrawStates(const DrawStates&) = delete;
    DrawStates& operator=(const DrawStates&) = delete;
    ~DrawStates() { close(); }

    /// The file read, what follows its last whole record cut off, and more added after it. Another layout's starts again. keep: states()
    /// has them (the game only adds, and has no memory for them)
    bool open(const std::string& path, bool keep = true) {
        close(), all.clear(), known.clear(), keeps = keep;
        const uint32_t want[4] = {kMagic, kFormat, (uint32_t)sizeof(DrawState), 0};
        uint32_t head[4]{};
        if ((f = fopen(path.c_str(), "r+b"))) {
            if (fread(head, sizeof head, 1, f) != 1 || std::memcmp(head, want, sizeof head)) close();
        }
        if (!f) return (f = fopen(path.c_str(), "w+b")) && put(want, sizeof want);
        DrawState s;
        while (whole < kMost && fread(&s, sizeof s, 1, f) == 1) {
            if (s.elements > kDrawElements) break;
            if (known.insert(draw_hash(&s, sizeof s)).second && keeps) all.push_back(s);
            whole++;
        }
        return !fseek(f, (long)(sizeof want + whole * sizeof s), SEEK_SET);   // (the next one goes over a part of one)
    }
    /// s kept unless it is; whether it is new
    bool add(const DrawState& s) {
        if (whole >= kMost || !known.insert(draw_hash(&s, sizeof s)).second) return false;
        if (keeps) all.push_back(s);
        whole++;
        if (f && !put(&s, sizeof s)) close();
        return true;
    }
    const std::vector<DrawState>& states() const { return all; }
    void close() {
        if (f) fclose(f);
        f = nullptr, whole = 0;
    }

private:
    bool put(const void* p, size_t n) { return fwrite(p, n, 1, f) == 1 && !fflush(f); }
    FILE* f = nullptr;
    size_t whole = 0;   // (records in the file)
    bool keeps = true;
    std::vector<DrawState> all;
    std::unordered_set<uint64_t> known;
};

/// The draws' pipelines Precompile is done with, by a name of its own, and what the pipeline store has each under: the next Precompile
/// need not read their shaders again to find them kept. A pipeline the driver refused is there with the key {0, 0}
class DrawsMade {
public:
    struct Key {
        uint64_t a = 0, b = 0;
    };
    DrawsMade() = default;
    DrawsMade(const DrawsMade&) = delete;
    DrawsMade& operator=(const DrawsMade&) = delete;
    ~DrawsMade() {
        if (f) fclose(f);
    }
    /// stamp: what it is good for (the shaders' translator); another's starts again
    bool open(const std::string& path, uint64_t stamp) {
        uint64_t head[2]{};
        long at = sizeof head;
        if ((f = fopen(path.c_str(), "r+b"))) {
            uint64_t r[3];
            if (fread(head, sizeof head, 1, f) != 1 || head[0] != kMagic || head[1] != stamp) fclose(f), f = nullptr;
            for (; f && fread(r, sizeof r, 1, f) == 1; at += sizeof r) all[r[0]].push_back({r[1], r[2]});
            if (f) return !fseek(f, at, SEEK_SET);
        }
        head[0] = kMagic, head[1] = stamp;
        return (f = fopen(path.c_str(), "w+b")) && fwrite(head, sizeof head, 1, f) == 1 && !fflush(f);
    }
    /// Whether name is done with: it is there, and has(key) says so of each of its pipelines that was made
    template <class Has>
    bool done(uint64_t name, Has&& has) const {
        const auto it = all.find(name);
        return it != all.end() && std::all_of(it->second.begin(), it->second.end(), [&](const Key& k) { return (!k.a && !k.b) || has(k); });
    }
    void add(uint64_t name, const std::vector<Key>& keys) {
        for (const Key& k : keys) {
            const uint64_t r[3] = {name, k.a, k.b};
            if (f && (fwrite(r, sizeof r, 1, f) != 1 || fflush(f))) fclose(f), f = nullptr;
        }
    }

private:
    static constexpr uint64_t kMagic = 0x3144414D57524433ull;   // ("3DRWMAD1")
    FILE* f = nullptr;
    std::unordered_map<uint64_t, std::vector<Key>> all;
};

/// What draws had that the lists do not say, by what is known of a draw, from the closest likeness to the widest: the same shaders;
/// the same fragment shader into the same targets with the same blending; the same vertex shader there; any draw there
class DrawGuess {
public:
    static constexpr int kLikes = 4;
    using Likes = std::array<uint64_t, kLikes>;
    static Likes likes(uint64_t vertex, uint64_t fragment, const std::array<uint32_t, kDrawSeen>& seen) {
        const uint64_t at = draw_hash(seen.data(), sizeof seen);
        const auto of = [&](uint64_t kind, uint64_t a, uint64_t b) {
            const uint64_t w[3] = {kind, a, b};
            return draw_hash(w, sizeof w);
        };
        return {of(0, vertex, fragment), of(1, fragment, at), of(2, vertex, at), of(3, 0, at)};
    }
    void learn(const Likes& of, const DrawHidden& had) {
        for (const uint64_t k : of) {
            std::vector<Had>& v = seen_[k];
            const auto it = std::find_if(v.begin(), v.end(), [&](const Had& h) { return h.state == had; });
            if (it != v.end()) it->n++;
            else v.push_back({had, 1});
        }
    }
    struct Guess {
        std::vector<DrawHidden> states;   // (the likeliest first; empty: no draw like it)
        int like = kLikes;                // (what it goes by)
    };
    /// Two at most, and one by the widest likeness, which takes four draws and half of them the same. but: a draw's own state, learned,
    /// and left out here (what the others say of it: good_for)
    Guess guess(const Likes& of, const DrawHidden* but = nullptr) const {
        Guess g;
        for (int like = 0; like < kLikes; like++) {
            const auto it = seen_.find(of[like]);
            if (it == seen_.end()) continue;
            std::vector<Had> v = it->second;
            if (but)
                for (Had& h : v)
                    if (h.state == *but) h.n--;
            std::erase_if(v, [](const Had& h) { return !h.n; });
            if (v.empty()) continue;
            std::stable_sort(v.begin(), v.end(), [](const Had& a, const Had& b) { return a.n > b.n; });
            uint32_t all = 0;
            for (const Had& h : v) all += h.n;
            const bool wide = like == kLikes - 1;
            if (wide && (all < 4 || v[0].n * 2 < all)) return g;
            for (size_t i = 0; i < v.size() && i < (wide ? 1u : 2u); i++) g.states.push_back(v[i].state);
            g.like = like;
            return g;
        }
        return g;
    }

private:
    struct Had {
        DrawHidden state;
        uint32_t n;
    };
    std::unordered_map<uint64_t, std::vector<Had>> seen_;
};

/// Whether the lists and the guesses are worth the console's time: of the `tried` pipelines play asked for, `found` are among what they
/// give without having been asked. Fewer than a quarter, or too few to tell: not
inline bool draws_worth(size_t found, size_t tried) { return tried >= 40 && found * 4 >= tried; }

/// A record of the players' lists (scripts/pipeline_states.py: HKSTATE2, gpu/vk/vk_draw.cpp StateRec2)
struct ListedState {
    uint64_t code[4];        // the stages' code keys: vertex or mesh, fragment, task, the header-only stage
    uint64_t variant;
    uint32_t mesh, topology, targets, samples, has_depth, depth_nvn;   // (topology: Vulkan's)
    uint32_t color_nvn[8], view_nvn[8];
    uint64_t blend[8];
    uint32_t vattr[16], nvattr, stride[16], divisor[16];
    uint32_t blend_en, chmask, poly_mode, depth_clamp, a2c;
    uint32_t nanswers, nquestions, answers[24];
    uint8_t questions[32];
    uint32_t kind, pad;      // (kind 0: a draw's)
};
static_assert(sizeof(ListedState) == 552 && std::is_trivially_copyable_v<ListedState>, "a file's record");

/// each(record) for every draw of the merged list at path. false: it is not there, or another version's
template <class F>
bool listed_read(const std::string& path, F&& each) {
    FILE* const f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[8];
    uint32_t size = 0;
    const bool ok = fread(magic, 8, 1, f) == 1 && fread(&size, 4, 1, f) == 1 && !std::memcmp(magic, "HKSTATE2", 8) && size == sizeof(ListedState);
    std::vector<ListedState> some(256);
    for (size_t n; ok && (n = fread(some.data(), sizeof some[0], some.size(), f)) > 0;)
        for (size_t i = 0; i < n; i++)
            if (!some[i].kind && some[i].targets <= 8 && some[i].nvattr <= 16) each(some[i]);
    fclose(f);
    return ok;
}

/// A draw of the lists as this console would draw it: its program here, its vertex (or mesh) and fragment shaders, what the list says
/// of its state, and where in the list it is
struct ListedDraw {
    uint64_t program = 0, vertex = 0, fragment = 0;
    std::array<uint32_t, kDrawSeen> seen{};
    uint32_t at = 0;
};
struct DrawPick {
    uint32_t listed = 0;   // (its place in the ListedDraws)
    int like = 0;
    uint32_t choice = 0;   // (0: the likeliest)
    DrawHidden hidden{};
};
struct DrawPicks {
    std::vector<DrawPick> picks;      // (the likeliest first; empty where they are not worth it)
    size_t tried = 0, found = 0;      // (draws_worth's)
    size_t known = 0;                 // (listed draws that play asked for already)
};
/// What of the lists to make, most of them at most, going by what play asked for: nothing before it asked for enough to tell
inline DrawPicks draws_pick(const std::vector<DrawState>& play, const std::vector<ListedDraw>& listed, size_t most = SIZE_MAX) {
    DrawPicks out;
    const auto name = [](uint64_t program, const std::array<uint32_t, kDrawSeen>& seen) { return draw_hash(seen.data(), sizeof seen, program); };
    std::unordered_map<uint64_t, const ListedDraw*> shaders;   // (by program)
    std::unordered_set<uint64_t> named, asked;
    for (const ListedDraw& l : listed) shaders.emplace(l.program, &l), named.insert(name(l.program, l.seen));
    DrawGuess guess;
    const auto likes = [&](const DrawState& s, const ListedDraw& l) { return DrawGuess::likes(l.vertex, l.fragment, s.seen); };
    for (const DrawState& s : play) {
        const uint64_t n = name(s.program, s.seen);
        asked.insert(draw_hash(s.hidden.data(), sizeof s.hidden, n)), out.known += named.count(n);
        if (const auto it = shaders.find(s.program); it != shaders.end()) guess.learn(likes(s, *it->second), s.hidden);
    }
    for (const DrawState& s : play) {
        out.tried++;
        const auto it = shaders.find(s.program);
        if (it == shaders.end() || !named.count(name(s.program, s.seen))) continue;
        const std::vector<DrawHidden> g = guess.guess(likes(s, *it->second), &s.hidden).states;
        out.found += std::find(g.begin(), g.end(), s.hidden) != g.end();
    }
    if (!draws_worth(out.found, out.tried)) return out;
    for (uint32_t i = 0; i < (uint32_t)listed.size(); i++) {
        const ListedDraw& l = listed[i];
        const DrawGuess::Guess g = guess.guess(DrawGuess::likes(l.vertex, l.fragment, l.seen));
        for (uint32_t c = 0; c < (uint32_t)g.states.size(); c++)
            if (!asked.count(draw_hash(g.states[c].data(), sizeof g.states[c], name(l.program, l.seen)))) out.picks.push_back({i, g.like, c, g.states[c]});
    }
    std::stable_sort(out.picks.begin(), out.picks.end(), [](const DrawPick& a, const DrawPick& b) { return a.like != b.like ? a.like < b.like : a.choice < b.choice; });
    if (out.picks.size() > most) out.picks.resize(most);
    return out;
}

}  // namespace d3d

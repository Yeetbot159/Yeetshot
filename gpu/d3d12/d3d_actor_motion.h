// (longshot) Actor motion on the Direct3D 12 back end (docs/d3d12.md section 9): what is worked out on the CPU for the draws of what moves
// by itself (the game's characters, skinned by a palette of bones), so that the temporal upscalers get their own motion and not that of
// what is behind them. The rules are the Vulkan back end's (gpu/vk/vk_draw.cpp skin_check, gpu/vk/vk_temporal.cpp actor_motion), and the
// names and the pairing by place are its header's. Two things differ: the vertices go through the input assembler, as the game's own
// draw's do (no buffer addresses in a shader here), and both poses go in a constant buffer. No Direct3D here:
// tests/test_d3d12_actor_motion.py runs it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "../render/nvn_api.h"
#include "../render/rx_nvn.h"
#include "../vk/dlss_actor.h"

namespace d3d::actor_motion {

/// The most bones of a palette (the game's largest), and the most skinned draws of a frame that are kept
constexpr uint32_t kMaxBones = 280, kMaxActors = 512;
/// The most bytes of poses a frame keeps: some 75 models of the most bones, 230 of 90. Two frames' are kept, and both go through the upload
/// ring, so a crowd takes no more than this of a console's 5 GB. What does not fit has the camera's motion
constexpr size_t kMaxPoses = 1u << 20;

/// Where a skinned draw's vertices have what skins them, in one stream: byte offsets, 1 or 2 sets of weights and joints, and dlss_actor.h's
/// format bits
struct Layout {
    uint32_t pos = 0, joints[2]{}, weights[2]{}, formats = 0;
    int sets = 0;
    bool operator==(const Layout&) const = default;
};
/// How many bones a set's vertices take: four, a pair or one
inline uint32_t influences(uint32_t formats, int set) {
    return formats & dlss_actor::kSingle << set ? 1 : formats & dlss_actor::kPair << set ? 2 : 4;
}

/// Whether a draw's n vertex attributes are a skinned model's, and where they are (skin_check's rule): the position at 0, the weights at 4
/// and 5, the joints at 6 and 7, all in stream 0
inline bool skinned_layout(const nvn_va_st* a, int n, Layout* out) {
    Layout k;
    if (n < 7) return false;
    const nvn_va_st pos = a[0];
    if ((pos.fmt != NVN_FORMAT_RGB32F && pos.fmt != NVN_FORMAT_RGBA16F) || pos.stream || pos.offset % 4) return false;
    k.pos = pos.offset;
    k.formats = pos.fmt == NVN_FORMAT_RGBA16F ? dlss_actor::kHalfPosition : 0;
    for (int set = 0; set < 2 && 6 + set < n; set++) {
        const nvn_va_st w = a[4 + set], j = a[6 + set];
        const bool byte = j.fmt == NVN_FORMAT_R8UI || j.fmt == NVN_FORMAT_RG8UI || j.fmt == NVN_FORMAT_RGBA8UI;
        uint32_t as = byte ? dlss_actor::kByteJoints : 0;
        const bool one = (j.fmt == NVN_FORMAT_R8UI || j.fmt == NVN_FORMAT_R16UI) && !j.stream;
        bool last = true;
        if (set && one && w.fmt == NVN_FORMAT_R8 && !w.stream) as |= dlss_actor::kSingle;   // (a fifth bone)
        else if (!set && one && !w.fmt) as |= dlss_actor::kSingle | dlss_actor::kNoWeight;  // (a rigid model on one bone)
        else if (w.stream || j.stream) break;
        else if (w.fmt == NVN_FORMAT_RG8 && j.fmt == NVN_FORMAT_RG8UI) as |= dlss_actor::kPair, last = false;
        else if (w.fmt == NVN_FORMAT_RGBA8 && (j.fmt == NVN_FORMAT_RGBA16UI || j.fmt == NVN_FORMAT_RGBA8UI) && w.offset % 4 == 0 && j.offset % 4 == 0)
            last = false;
        else break;
        k.formats |= as << set;
        k.joints[set] = j.offset, k.weights[set] = as & dlss_actor::kNoWeight ? 0 : w.offset, k.sets = set + 1;
        if (last) break;
    }
    if (!k.sets) return false;
    *out = k;
    return true;
}

/// What a skinned draw draws: a triangle list of one vertex stream
struct Model {
    uint64_t vbuf = 0, vsize = 0, ibuf = 0;
    uint32_t stride = 0;
    int itype = 0, count = 0, base_vertex = 0;
    uint32_t restart = ~0u;   // (the index that is none; ~0: no restart)
    Layout layout;
    /// The name of its n-th draw in a frame (dlss_actor.h), how its bytes are read in place of its program: a model's draw into the depth
    /// alone and its colour draw are of one actor (add keeps one of the two)
    uint64_t key(int nth) const {
        uint64_t as = (uint64_t)stride << 2 | (uint32_t)itype;
        for (const uint32_t v : {layout.pos, layout.joints[0], layout.joints[1], layout.weights[0], layout.weights[1], layout.formats, (uint32_t)layout.sets})
            as = (as ^ v) * 0x100000001b3ull;
        return dlss_actor::key(vbuf, ibuf, count, base_vertex, as, nth);
    }
    bool valid() const {
        return vbuf && vbuf % 4 == 0 && stride && stride % 4 == 0 && vsize >= stride && ibuf && count > 0 && count <= 1 << 20 &&
               itype >= 0 && itype <= 2;
    }
};

/// How many bones of its palette a model's vertices use (the largest joint with a weight, plus one); 0: not told. read(address, to, bytes).
/// Only the vertices it draws are read, 64 KB at a time: a few indices may be a million vertices apart
template <class Read>
uint32_t bones_used(const Model& m, Read&& read) {
    if (!m.valid()) return 0;
    std::vector<uint8_t> raw((size_t)m.count << m.itype);
    read(m.ibuf, raw.data(), raw.size());
    uint32_t lo = ~0u, hi = 0;
    for (int i = 0; i < m.count; i++) {
        uint32_t v = 0;
        std::memcpy(&v, raw.data() + ((size_t)i << m.itype), (size_t)1 << m.itype);
        if (v != m.restart) lo = std::min(lo, v), hi = std::max(hi, v);
    }
    const int64_t first = (int64_t)m.base_vertex + lo, n = (int64_t)hi - lo + 1;
    if (lo > hi || first < 0 || n > 1 << 20 || (uint64_t)(first + n) * m.stride > m.vsize) return 0;
    std::vector<bool> drawn((size_t)n);
    for (int i = 0; i < m.count; i++) {
        uint32_t v = 0;
        std::memcpy(&v, raw.data() + ((size_t)i << m.itype), (size_t)1 << m.itype);
        if (v != m.restart) drawn[v - lo] = true;
    }
    const int64_t block = std::max<int64_t>(1, 65536 / m.stride);
    std::vector<uint8_t> v((size_t)std::min(block, n) * m.stride + 8);   // (8: an element reaching past a vertex read last reads zeros)
    const Layout& k = m.layout;
    uint32_t most = 0;
    for (int set = 0; set < k.sets; set++) {
        const uint32_t each = influences(k.formats, set), unit = k.formats & dlss_actor::kByteJoints << set ? 1 : 2;
        const bool weighs = !(k.formats & dlss_actor::kNoWeight << set);
        if (k.joints[set] + each * unit > m.stride + 8 || k.weights[set] + each > m.stride + 8) return 0;
        for (int64_t i = 0, from = 0, held = 0; i < n; i++) {
            if (!drawn[(size_t)i]) continue;
            if (i >= from + held) {
                from = i, held = std::min(block, n - i);
                read(m.vbuf + (uint64_t)(first + from) * m.stride, v.data(), (size_t)held * m.stride);
                std::memset(v.data() + (size_t)held * m.stride, 0, 8);
            }
            const uint8_t* const q = v.data() + (size_t)(i - from) * m.stride;
            for (uint32_t j = 0; j < each; j++) {
                if (weighs && !q[k.weights[set] + j]) continue;
                uint32_t joint = 0;
                std::memcpy(&joint, q + k.joints[set] + j * unit, unit);
                most = std::max(most, joint + 1);
            }
        }
    }
    return most;
}

/// bones_used of the models seen, each read once: a palette is up to 280 bones, a model uses a few dozen. Read again when it comes back after
/// kAway presents (its memory may have been another model's since), and when it told nothing
struct BonesKnown {
    static constexpr int64_t kAway = 30;
    struct One {
        uint32_t bones = 0;
        int64_t read = 0, seen = 0;   // (the presents counted)
    };
    std::unordered_map<uint64_t, One> models;
    template <class Read>
    uint32_t of(const Model& m, int64_t now, Read&& read) {
        if (models.size() > 4096) models.clear();
        const auto [it, fresh] = models.try_emplace(m.key(0));
        One& o = it->second;
        if (fresh || now - (o.bones ? o.seen : o.read) > kAway) o.bones = bones_used(m, read), o.read = now;
        o.seen = now;
        return o.bones;
    }
};

/// A pose: the object's origin (12 bytes, 4 of nothing), then its bones, 3 x 4 row-major matrices: world = sum(weight * bone * p) + origin
constexpr uint32_t pose_bytes(uint32_t nbones) { return 16 + nbones * 48; }

struct Actor {
    Model model;
    uint64_t key = 0;      // (Model::key)
    const void* depth = nullptr;   // (the depth target it was drawn against)
    uint32_t nbones = 0;
    size_t pose = 0;       // (its pose_bytes in Frame::poses)
    float place[3]{};      // (dlss_actor::place_of)
};
/// The skinned draws of a frame's scene, in the order drawn
struct Frame {
    std::vector<Actor> actors;
    std::vector<uint8_t> poses;
    int64_t at = 0;        // (the presents counted at its first)
    const uint8_t* pose(const Actor& a) const { return poses.data() + a.pose; }
    void clear() { actors.clear(), poses.clear(); }
    /// Before a draw is added: those of a present before are of a frame no upscale came after
    void begin(int64_t now) {
        if (at != now) clear();
        at = now;
    }
    /// The scene's alone, which is drawn against target: another view's draw of an actor must not take its place in pairs
    void only(const void* target) {
        std::erase_if(actors, [target](const Actor& a) { return a.depth != target; });
    }

    /// A skinned draw, with the pose it read. false: not kept. The frame is full, or it is the same model in the same pose: one thing drawn
    /// twice (into the depth first, then in colour), its motion drawn once
    bool add(const Model& m, const void* target, const uint8_t* p, uint32_t nbones) {
        if (actors.size() >= kMaxActors || !nbones || nbones > kMaxBones) return false;
        if (poses.size() + pose_bytes(nbones) > kMaxPoses) return false;
        int nth = 0;
        const uint64_t model = m.key(0);
        for (const Actor& o : actors) {
            if (o.depth != target || !dlss_actor::same_model(o.key, model)) continue;
            if (o.nbones == nbones && !std::memcmp(pose(o), p, 12) && !std::memcmp(pose(o) + 16, p + 16, (size_t)nbones * 48)) return false;
            nth++;
        }
        Actor a;
        a.model = m, a.key = m.key(nth), a.depth = target, a.nbones = nbones, a.pose = poses.size();
        dlss_actor::place_of(p, nbones, a.place);
        if (poses.size() + pose_bytes(nbones) > poses.capacity()) poses.reserve(std::max<size_t>(poses.capacity() * 2, 64 << 10));   // (to kMaxPoses, no further)
        poses.insert(poses.end(), p, p + pose_bytes(nbones));
        actors.push_back(a);
        return true;
    }
};

/// How far a copy of a model may have gone between two frames `seconds` apart and still be the same one, in world units: 60 a second, the
/// time held between 1/60 and 1/30 s (gpu/vk/vk_temporal.cpp actor_motion says why: it has to stay under the spacing of a row of copies)
inline float reach(double seconds) { return 60.0f * (float)std::clamp(seconds, 1.0 / 60.0, 1.0 / 30.0); }   // (no NaN: a clock's)

/// Which of the frame before's draws each of this frame's is, by its model and its place: an index into then's, or -1 (none)
inline std::vector<int> pairs(const std::vector<Actor>& now, const std::vector<Actor>& then, float within) {
    struct Copies {
        std::vector<dlss_actor::Placed> now, then;
        std::vector<int> i, j;
    };
    std::unordered_map<uint64_t, Copies> models;
    const auto placed = [](const Actor& a) { return dlss_actor::Placed{{a.place[0], a.place[1], a.place[2]}, (int)(a.key & 0xff)}; };
    for (size_t k = 0; k < now.size(); k++) {
        Copies& c = models[now[k].key >> 8];
        c.now.push_back(placed(now[k])), c.i.push_back((int)k);
    }
    for (size_t k = 0; k < then.size(); k++)
        if (const auto it = models.find(then[k].key >> 8); it != models.end())
            it->second.then.push_back(placed(then[k])), it->second.j.push_back((int)k);
    std::vector<int> out(now.size(), -1);
    for (const auto& [model, c] : models) {
        const std::vector<int> p = dlss_actor::pair_by_place(c.now, c.then, within);
        for (size_t k = 0; k < p.size(); k++)
            if (p[k] >= 0 && then[(size_t)c.j[(size_t)p[k]]].nbones == now[(size_t)c.i[k]].nbones) out[(size_t)c.i[k]] = c.j[(size_t)p[k]];
    }
    return out;
}

/// shaders/actor_motion.vert's constant buffer, in rows of four floats: this frame's camera (row major, as drawn: its jitter in it), the
/// frame before's without its jitter, the two origins, then this frame's bones and the frame before's, three rows a bone
constexpr uint32_t kHeadRows = 10, kMaxRows = kHeadRows + 2 * 3 * kMaxBones;
static_assert(kMaxRows * 16 <= 65536, "a constant buffer's size");
inline void constants(const float current[16], const float before[16], const uint8_t* now, const uint8_t* then, uint32_t nbones, std::vector<float>* out) {
    out->assign((size_t)(kHeadRows + 6 * nbones) * 4, 0.0f);
    float* const f = out->data();
    std::memcpy(f, current, 64), std::memcpy(f + 16, before, 64);
    std::memcpy(f + 32, now, 12), std::memcpy(f + 36, then, 12);
    std::memcpy(f + kHeadRows * 4, now + 16, (size_t)nbones * 48);
    std::memcpy(f + (size_t)(kHeadRows + 3 * nbones) * 4, then + 16, (size_t)nbones * 48);
}

/// Its push constants, actor_motion.frag's too
struct Push {
    uint32_t nbones, sets, formats;
    uint32_t tolerance;   // (float steps from the scene's depth within which a pixel is the draw's)
    float size[2];        // (the render size)
    float jitter[2];      // (this frame's, in clip space)
    float depth_step;     // (or within this, what the scene's depth is rounded by: depth_step)
};
static_assert(sizeof(Push) == 36);
constexpr uint32_t kTolerance = 64;   // (the Vulkan back end's)
/// Two steps of a depth format that is not floats: near 0 they are wider apart than kTolerance
inline float depth_step(int format) {
    return format == NVN_FORMAT_DEPTH16 ? 2.0f / 65535 : format == NVN_FORMAT_DEPTH24 || format == NVN_FORMAT_DEPTH24_STENCIL8 ? 2.0f / 16777215 : 0.0f;
}

}  // namespace d3d::actor_motion

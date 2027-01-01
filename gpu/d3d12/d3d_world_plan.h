// (longshot) What the mods' world layer on this back end (d3d_world.cpp) decides without Direct3D: which images and meshes are kept
// under its most, how many quads a frame draws, the shaders' push block, and how a large upload is spread over frames. The list, the
// quads and the depth model are the Vulkan back end's own (gpu/vk/world_list.h, world_models.h, world_layer.h, world_depth.h). No
// Windows call here: tests/test_d3d12_world.py runs it.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "d3d_effects_plan.h"

#include "../vk/world_depth.h"
#include "../vk/world_layer.h"
#include "../vk/world_list.h"
#include "../vk/world_models.h"

namespace d3d::world_plan {

// ---- memory ----
/// The most the layer's images and meshes may take together in video memory: 48 MB where the process has a limit of its own
/// (RX_D3D12_HARD_LIMIT_MB, a console), else 1 GB. A mod may list 64 images of 16 MB, and meshes of 64 textures each
constexpr uint64_t kept_most(bool limited) { return limited ? 48ull << 20 : 1ull << 30; }
/// The most quads a frame draws (80 bytes each in the upload ring, every frame: 1.3 MB of a console's 32), and a model's parts (96)
constexpr size_t quads_most(bool limited) { return limited ? 16384 : (size_t)MKWVK_WORLD_ITEMS; }
constexpr size_t parts_most(bool limited) { return limited ? 4096 : 65536; }
constexpr uint32_t kSideMost = 16384;   // (Direct3D 12's largest texture side)

/// What an image takes, as the GPU holds it, about: 64 KB at the least
inline uint64_t image_bytes(uint32_t w, uint32_t h) { return std::max<uint64_t>((uint64_t)w * h * 4, 65536); }
/// A mesh's buffer and its textures. 0: one world_models.h refuses by its counts
inline uint64_t mesh_bytes(const GameModelMesh& m) {
    if (!m.id || m.vertex_count > world_models::kVertices || m.index_count > world_models::kIndices ||
        m.texture_count > world_models::kTextures || (m.texture_count && !m.textures))
        return 0;
    uint64_t n = std::max<uint64_t>((uint64_t)m.vertex_count * world_models::kFloats * 4 + (uint64_t)m.index_count * 4, 65536);
    for (uint32_t i = 0; i < m.texture_count; i++) n += image_bytes(m.textures[i].width, m.textures[i].height);
    return n;
}

/// The game side's lists without what has no room: each image and mesh asked once, in the lists' order, so that what was kept stays
/// kept. room(id, mesh, bytes): whether one may be copied now (one that is there already may). draws, models: the lists to take (the
/// game side's own while nothing is left out)
struct Kept {
    GameWorldList draws{};
    GameWorldModelList models{};
    uint64_t bytes = 0;
    uint32_t images_left = 0, meshes_left = 0;   // (left out: images and meshes, each once)
    std::vector<GameWorldDraw> draws_kept;
    std::vector<GameWorldModel> models_kept;
};
template <class Room>
void keep(const GameWorldList* g, const GameWorldModelList* mg, uint64_t most, Room&& room, Kept& out) {
    out.draws = g ? *g : GameWorldList{}, out.models = mg ? *mg : GameWorldModelList{};
    out.bytes = 0, out.images_left = out.meshes_left = 0;
    out.draws_kept.clear(), out.models_kept.clear();
    if (!out.draws.draws) out.draws.count = 0;
    if (!out.models.models) out.models.count = 0;
    std::unordered_map<uint64_t, bool> images, meshes;   // (by id: kept or not)
    const auto drawn = [&](const GameWorldDraw& d) {
        if (d.shape != GAME_WORLD_BILLBOARD || d.text || !d.image || !d.image_id) return true;
        const auto [it, first] = images.try_emplace(d.image_id, false);
        if (!first) return it->second;
        const uint64_t n = image_bytes(d.image_w, d.image_h);
        it->second = d.image_w <= kSideMost && d.image_h <= kSideMost && n <= most - out.bytes && room(d.image_id, false, n);
        if (it->second) out.bytes += n;
        else out.images_left++;
        return it->second;
    };
    const auto placed = [&](const GameWorldModel& d) {
        if (!d.mesh) return true;   // (world_models.h leaves it out)
        const auto [it, first] = meshes.try_emplace(d.mesh->id, false);
        if (!first) return it->second;
        const uint64_t n = mesh_bytes(*d.mesh);
        it->second = n <= most - out.bytes && room(d.mesh->id, true, n);
        if (it->second) out.bytes += n;
        else out.meshes_left++;
        return it->second;
    };
    bool all = true;
    for (uint32_t i = 0; i < out.draws.count; i++) all &= drawn(out.draws.draws[i]);
    if (!all) {
        for (uint32_t i = 0; i < out.draws.count; i++)
            if (drawn(out.draws.draws[i])) out.draws_kept.push_back(out.draws.draws[i]);
        out.draws.count = (uint32_t)out.draws_kept.size(), out.draws.draws = out.draws_kept.data();
    }
    all = true;
    for (uint32_t i = 0; i < out.models.count; i++) all &= placed(out.models.models[i]);
    if (!all) {
        for (uint32_t i = 0; i < out.models.count; i++)
            if (placed(out.models.models[i])) out.models_kept.push_back(out.models.models[i]);
        out.models.count = (uint32_t)out.models_kept.size(), out.models.models = out.models_kept.data();
    }
}

/// The quads past the most left out, the last groups' first. How many
inline size_t cut(std::vector<world_layer::Quad>& quads, std::vector<world_layer::Group>& groups, size_t most) {
    if (quads.size() <= most) return 0;
    const size_t left = quads.size() - most;
    quads.resize(most);
    while (!groups.empty() && groups.back().first >= most) groups.pop_back();
    if (!groups.empty()) groups.back().count = (uint32_t)std::min<size_t>(groups.back().count, most - groups.back().first);
    return left;
}

// ---- uploads ----
constexpr uint64_t kBandBytes = 4ull << 20;   // (of the upload ring at once: a console's is 32 MB, the game's own uploads in it)
/// What a frame copies at most; the rest goes with the next ones, a thing drawn once all of it is there
constexpr uint64_t frame_bytes(bool limited) { return limited ? 8ull << 20 : 32ull << 20; }
/// The rows (or blocks) of `row` bytes each that go next, `done` of `all` there. 0: none this frame
inline uint64_t next_rows(uint64_t done, uint64_t all, uint64_t row, uint64_t budget) {
    return done >= all || !row ? 0 : std::min(all - done, std::min(budget, kBandBytes) / row);
}

// ---- the shaders' push block (gpu/vk/shaders/world.vert's P; model.vert's has the draw's index after it) ----
constexpr uint32_t kPushFloats = 28;
inline void push_block(float p[kPushFloats], const float view_projection[16], const float projection[16], const float jitter[2],
                       const world_depth::Model& depth, uint32_t w, uint32_t h, uint32_t scene_w, uint32_t scene_h) {
    std::memset(p, 0, kPushFloats * 4);
    std::memcpy(p, view_projection, 64);
    p[16] = jitter[0], p[17] = jitter[1], p[18] = (float)w, p[19] = (float)h;
    p[20] = projection[0], p[21] = projection[5], p[22] = (float)depth.a, p[23] = (float)depth.b;
    p[24] = (float)scene_w, p[25] = (float)scene_h, p[26] = (float)h / 1080.0f;
}

/// Whether a vertex stage gives a fragment stage what it reads, the side a face is seen from aside: the rasteriser's own
inline bool stages_link(const std::vector<fx_plan::Linked>& out, std::vector<fx_plan::Linked> in) {
    std::erase_if(in, [](const fx_plan::Linked& i) { return i.name == "SV_IsFrontFace"; });
    return !in.empty() && fx_plan::links(out, in);
}

/// One part of one model as model.vert reads it (its D: 96 bytes, std430)
struct ModelDraw {
    float r[12];      // the world from the model's space, 3 rows of 4
    float base[4];    // the part's base colour factor
    float d[4];       // far, fade, the mask's cutoff, unused
    uint32_t e[4];    // tint 0xRRGGBBAA, flags (occlude, alpha mode << 2, textured 16), unused
};
static_assert(sizeof(ModelDraw) == 96, "model.vert's D");
inline ModelDraw model_draw(const world_models::Instance& in, const world_models::Part& p, bool textured) {
    ModelDraw d{};
    std::memcpy(d.r, in.transform, sizeof d.r);
    std::memcpy(d.base, p.color, sizeof d.base);
    d.d[0] = in.far_m, d.d[1] = in.fade_m, d.d[2] = p.cutoff;
    d.e[0] = in.color, d.e[1] = (uint32_t)in.occlude | p.alpha << 2 | (textured ? 16u : 0u);
    return d;
}

}  // namespace d3d::world_plan

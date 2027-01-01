// (longshot) Texture packs (gfx.textures) on this back end: a mod's images in place of the game's textures (d3d_texture_packs.cpp;
// docs/d3d12.md section 8.16, docs/dev/reference/architecture.md#texture-packs-replace-at-upload for the rules).
#pragma once

#include "d3d_internal.h"

namespace d3d {

struct PackImage;
/// What a texture has of the packs: the image that stands for it (null: none), and what it was looked up at. All under replay_mu
struct PackUse {
    PackImage* image = nullptr;
    uint32_t upload = ~0u;   // (the texture's uploads when it was last looked up)
    uint64_t table = 0;      // (the packs' table it was looked up in)
    PackUse() = default;
    PackUse(const PackUse&) = delete;
    PackUse& operator=(const PackUse&) = delete;
    ~PackUse();
};
/// What a texture is for the packs
struct PackAsk {
    uint64_t gpu = 0, size = 0;   // (its storage)
    uint32_t upload = 0;          // (how many times it was uploaded: its bytes may be others after each)
    int kind = 0, channels = 0;   // (packs::pack_format of its own format; kind 0: no pack's image stands for it)
    uint32_t width = 0, height = 0;
    int format = 0;               // (the NVN one, for the log)
};
/// Whether a pack has replaced a texture in this run. False with none, and nothing else here runs then
bool packs_on();
/// The pack's image for a texture a draw samples whole, its storage as it was last uploaded: looked up when it was uploaded again or
/// the packs changed since. null: none, or not on the GPU yet (the game's own is drawn). It is counted as read by the open list.
/// *views: its SRVs made before, *blocks: how it is held (packs::Held)
ID3D12Resource* pack_image(PackUse& u, const PackAsk& t, SrvCache** views, int* blocks);
/// The texture is the GPU's own content now, or goes: no image stands for it
void pack_let_go(PackUse& u);
/// After each present: the packs read again when they changed, the decoded images given to the GPU, a frame's share of them, and those
/// nothing uses let go. level: memory_level's
void packs_frame(int level);
uint64_t packs_held();       // the bytes of their images, decoded or on the GPU
std::string packs_line();    // (textures_line's: empty with no pack)

}  // namespace d3d

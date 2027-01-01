// (longshot) Texture packs replaced at upload: the rules (vk_texture.cpp uses them; no Vulkan here; tests/test_texture_pack.py).
// The why is docs/dev/reference/architecture.md#texture-packs-replace-at-upload; a pack's author reads docs/modding/textures.md.
//
// A texture in the renderer has no name: it is a GPU address and a descriptor, and the game moves its textures (the game
// side's texture compaction). So a texture is known by its bytes. The game side (game/game.h's game_texture_replacement,
// game/crates/longshot-game textures.rs) gives the renderer, for each texture a pack replaces, the size of its data in the
// game's file, the shape-free signature of those bytes and their full hash. At a texture's first whole upload the renderer
// looks it up in two stages: the signature (eight runs of 64 bytes, read where they are) for each replaced size near the
// storage's, and only on a candidate the full XXH64, which an ASTC texture has already (astc_reuse.h, reuse_upload). On a
// hit the texture gets an override: the pack's image, at its own size, used by sampled views only. The game's image stays
// what copies, render passes and storage views use, and the override goes as soon as the GPU writes the texture or the CPU
// writes its storage again: the texture is the game's own content then.
//
// UNVERIFIED (spike S5): that the uploaded storage is the BRTI's data byte for byte. kSlack lets a storage be longer than the
// file's data (padding past the last level), the hash then covering the file's size; a storage shorter than it is never
// a candidate. RX_VK_LOG_TEX_HASH=1's file (vk_texture.cpp pack_log_hash) is the run that settles it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "astc_reuse.h"

namespace mkwvk::texture_pack {

/// A storage this much longer than a replaced texture's data is still looked at (the data's size hashed)
constexpr uint64_t kSlack = 256ull << 10;
/// At most this many replaced sizes are tried for one storage (the nearest ones)
constexpr int kMaxSizes = 4;
/// astc_reuse::Hasher's pieces, as reuse_upload adds them
constexpr uint64_t kChunk = 64ull << 20;

/// Stage 1: texture_ahead::signature(0, 0, 0, 0, 0, size, storage) without a copy of the storage: read(offset, out) reads 64
/// bytes at offset into out (false: not readable, no signature: 0)
template <class Read>
uint64_t sample_signature(uint64_t size, Read&& read) {
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix(0), mix(0), mix(0), mix(0), mix(0), mix(size);
    if (size >= 64)
        for (int k = 0; k < 8; k++) {
            uint8_t run[64];
            if (!read((size - 64) / 7 * k, run)) return 0;
            for (int i = 0; i < 64; i += 8) {
                uint64_t w;
                std::memcpy(&w, run + i, 8);
                mix(w);
            }
        }
    return h ? h : 1;
}

/// Stage 2: the full hash of `size` bytes, as reuse_upload makes Texture::blocks_hash (Hasher over 64 MB pieces, the low bit
/// set). bytes(offset, n) gives n bytes from offset (null: not readable, no hash: 0)
template <class Bytes>
uint64_t full_hash(uint64_t size, Bytes&& bytes) {
    astc_reuse::Hasher h;
    for (uint64_t at = 0; at < size; at += kChunk) {
        const uint64_t n = std::min<uint64_t>(kChunk, size - at);
        const uint8_t* p = bytes(at, n);
        if (!p) return 0;
        h.add(p, n);
    }
    return h.h | 1;
}

/// One texture a pack replaces: its data's full hash, signature and size, the game side's id of the replacement (one for
/// these bytes and this image: game_texture_replacement_image takes it), and its names for the log (the game side's
/// strings, good for the process; may be null)
struct Wanted {
    uint64_t hash = 0, signature = 0, size = 0;
    int index = -1;
    const char* name = nullptr;
    const char* mod = nullptr;
};

struct Counts {
    int64_t looked = 0, signatures = 0, candidates = 0, hashed = 0, hashed_bytes = 0, hits = 0;
};

/// The textures the packs that are on replace
class Table {
public:
    /// A later one with the same size and hash takes the place of the one before (the pack lower in the list wins)
    void add(const Wanted& w) {
        if (!w.hash || !w.size) return;
        by_hash_[key(w.size, w.hash)] = w;
        sigs_.insert(key(w.size, w.signature));
        if (!std::binary_search(sizes_.begin(), sizes_.end(), w.size))
            sizes_.insert(std::upper_bound(sizes_.begin(), sizes_.end(), w.size), w.size);
    }
    bool empty() const { return by_hash_.empty(); }
    size_t size() const { return by_hash_.size(); }
    /// The replaced sizes worth a signature for a storage of `total` bytes: total itself, then the ones up to kSlack below it,
    /// nearest first, at most kMaxSizes. Returns how many
    int sizes_for(uint64_t total, uint64_t out[kMaxSizes]) const {
        int n = 0;
        auto it = std::upper_bound(sizes_.begin(), sizes_.end(), total);
        while (it != sizes_.begin() && n < kMaxSizes) {
            --it;
            if (total - *it > kSlack) break;
            out[n++] = *it;
        }
        return n;
    }
    bool candidate(uint64_t size, uint64_t signature) const { return signature && sigs_.count(key(size, signature)); }
    const Wanted* find(uint64_t size, uint64_t hash) const {
        const auto it = by_hash_.find(key(size, hash));
        return it == by_hash_.end() ? nullptr : &it->second;
    }

private:
    static uint64_t key(uint64_t size, uint64_t v) { return v ^ (size * 0x9E3779B97F4A7C15ull); }
    std::vector<uint64_t> sizes_;   // (sorted)
    std::unordered_set<uint64_t> sigs_;
    std::unordered_map<uint64_t, Wanted> by_hash_;
};

/// Both stages for a storage of `total` bytes. known: the full hash of all `total` bytes when the upload has it already (an
/// ASTC texture's blocks_hash), else 0. read(offset, out[64]) and bytes(offset, n) read the storage (sample_signature,
/// full_hash). The replacement, or null
template <class Read, class Bytes>
const Wanted* lookup(const Table& t, uint64_t total, uint64_t known, Read&& read, Bytes&& bytes, Counts* c = nullptr) {
    if (c) c->looked++;
    uint64_t sizes[kMaxSizes];
    const int n = t.sizes_for(total, sizes);
    for (int i = 0; i < n; i++) {
        const uint64_t size = sizes[i];
        if (c) c->signatures++;
        if (!t.candidate(size, sample_signature(size, read))) continue;
        if (c) c->candidates++;
        uint64_t h = size == total ? known : 0;
        if (!h) {
            h = full_hash(size, bytes);
            if (c) c->hashed++, c->hashed_bytes += (int64_t)size;
        }
        if (const Wanted* w = h ? t.find(size, h) : nullptr) {
            if (c) c->hits++;
            return w;
        }
    }
    return nullptr;
}

/// Whether a texture keeps its override: not once the GPU wrote it (render, copy, store: its image is the content then),
/// nor at an upload after its first (the CPU wrote its storage again)
inline bool keeps(bool gpu_written, bool uploaded_again) { return !gpu_written && !uploaded_again; }

/// What a texture must be for an override: one 2D layer, one sample, a colour format sampled as normalized 8-bit-or-less
/// data (format_ok: the caller's verdict on its sampled format)
inline bool replaceable(bool image_2d, uint32_t layers, uint32_t samples, bool cube, bool sparse, bool format_ok) {
    return image_2d && layers == 1 && samples == 1 && !cube && !sparse && format_ok;
}

/// Whether a view takes the override: a sampled one of the whole texture (every level from the first; a view of some levels
/// keeps the game's image, as the pack's image has its own levels)
inline bool view_takes(bool sampled, bool view_2d, uint32_t level0, uint32_t nlevels, uint32_t levels) {
    return sampled && view_2d && level0 == 0 && nlevels == levels;
}

/// The override image's levels: the whole chain down to 1 x 1
inline uint32_t chain_levels(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    for (uint32_t m = std::max(w, h); m > 1; m >>= 1) n++;
    return n;
}

/// The pack's images by their replacement's id: one for every texture with the bytes it replaces, made once and kept while one uses it;
/// unused ones go oldest first when the images held pass a budget. Img: users, bytes, last_frame, and busy() (a decode not
/// finished: never let go then)
template <class Img>
class Images {
public:
    Img* find(uint64_t hash) const {
        const auto it = by_hash_.find(hash);
        return it == by_hash_.end() ? nullptr : it->second.get();
    }
    Img* add(uint64_t hash, std::unique_ptr<Img> img) {
        Img* p = img.get();
        by_hash_[hash] = std::move(img);
        return p;
    }
    static void attach(Img* i) { i->users++; }
    static void detach(Img* i, uint64_t frame) {
        if (i->users > 0) i->users--;
        i->last_frame = frame;
    }
    uint64_t bytes() const {
        uint64_t n = 0;
        for (const auto& kv : by_hash_) n += kv.second->bytes;
        return n;
    }
    size_t count() const { return by_hash_.size(); }
    template <class Each>
    void each(Each&& f) {
        for (auto& kv : by_hash_) f(*kv.second);
    }
    /// The unused images `which` picks, taken out of the list whatever the budget (one being decoded never)
    template <class Which>
    std::vector<std::unique_ptr<Img>> drop(Which&& which) {
        std::vector<std::unique_ptr<Img>> out;
        for (auto it = by_hash_.begin(); it != by_hash_.end();) {
            Img& i = *it->second;
            if (i.users == 0 && !i.busy() && which(i)) {
                out.push_back(std::move(it->second));
                it = by_hash_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }
    /// The unused images to let go while what is held passes `budget`, oldest first (taken out of the list)
    std::vector<std::unique_ptr<Img>> trim(uint64_t budget) {
        std::vector<std::unique_ptr<Img>> out;
        uint64_t held = bytes();
        if (held <= budget) return out;
        std::vector<std::pair<uint64_t, uint64_t>> idle;   // (last_frame, hash)
        for (const auto& kv : by_hash_)
            if (kv.second->users == 0 && !kv.second->busy()) idle.push_back({kv.second->last_frame, kv.first});
        std::sort(idle.begin(), idle.end());
        for (const auto& [frame, hash] : idle) {
            if (held <= budget) break;
            auto it = by_hash_.find(hash);
            held -= std::min(held, it->second->bytes);
            out.push_back(std::move(it->second));
            by_hash_.erase(it);
        }
        return out;
    }

private:
    std::unordered_map<uint64_t, std::unique_ptr<Img>> by_hash_;
};

}  // namespace mkwvk::texture_pack

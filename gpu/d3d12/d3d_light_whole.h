// (longshot) The images a picture's light is multiplied by, where they are not there: the game's ambient occlusion (an R8 storage image, half
// the scene's size and less) and the mask that holds it beside the sun's shadows (8 bits a channel, cleared to ones and drawn with MIN:
// docs/dev/reference/ray-tracing.md, The light mask). Direct3D reads 0 where nothing is bound: no ambient light, or none at all. In a Series S's
// log they found no room as its memory ran out; every shade was black, and the game's exposure, which measures the picture, made what
// the sun lit white (https://github.com/yeetbot159/yeetshot/issues/83). One that is not there reads as ones: as if its pass found nothing in
// the light's way. No Direct3D here: tests/test_d3d12_light_whole.py runs it. Replay_mu's.
#pragma once
#include <cstdint>
#include <unordered_map>

namespace d3d {

struct LightImage {
    uint64_t gpu = 0;   // (0: none)
    int format = 0;     // (NVN's)
    uint32_t width = 0, height = 0;
    bool operator==(const LightImage&) const = default;
};

/// Whether an image a dispatch stores to is the ambient occlusion or a step of it: R8, in the screen's shape. A font's letters are R8 too
inline bool light_factor(const LightImage& i) {
    constexpr int kR8 = 1;
    const int64_t off = (int64_t)i.width * 9 - (int64_t)i.height * 16;
    return i.format == kR8 && i.width >= 160 && off < 32 && off > -32;
}

class LightWhole {
public:
    /// There is none of this one, as of this generation of the CPU's writes; whether that is news
    bool lost(const LightImage& i, uint32_t gen) {
        if (!i.gpu) return false;
        if (whole_.size() >= kMost) whole_.clear();   // (the reads there are 0 again, as before)
        const auto [it, fresh] = whole_.try_emplace(i.gpu, Entry{i, gen});
        const bool news = fresh || !(it->second.image == i);
        it->second = {i, gen};
        return news;
    }
    /// The game cleared a target there is none of: to ones it is whole, to anything else it is not any more. Whether that is news
    bool cleared(const LightImage& i, const float c[4], uint32_t gen) {
        if (!i.gpu) return false;
        if (c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1) return lost(i, gen);
        return whole_.erase(i.gpu) != 0;
    }
    /// A render target is made there
    void made(uint64_t gpu) { whole_.erase(gpu); }
    /// Whether this one is missing and whole, and since which generation
    bool holds(const LightImage& i, uint32_t* gen) const {
        const auto it = whole_.find(i.gpu);
        if (it == whole_.end() || !(it->second.image == i)) return false;
        return *gen = it->second.gen, true;
    }
    size_t size() const { return whole_.size(); }

private:
    static constexpr size_t kMost = 4096;
    struct Entry {
        LightImage image;
        uint32_t gen;
    };
    std::unordered_map<uint64_t, Entry> whole_;
};

}  // namespace d3d

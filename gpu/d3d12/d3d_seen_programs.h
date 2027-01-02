// (longshot) The compute programs play has dispatched, kept between runs (docs/d3d12.md section 3.9): where the console's driver keeps no
// pipelines on the disk, Precompile makes these first, then the draws' of earlier play, and the thousands never asked for here last. No
// D3D12 here: tests/test_d3d12_seen_programs.py runs it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

namespace d3d {

inline constexpr char kSeenFile[] = "longshot_d3d12_dispatched.bin";

class SeenPrograms {
public:
    static constexpr size_t kMost = 1u << 16;   // (the game has some 2,700 compute programs)
    static constexpr size_t kLeast = 100;       // (fewer say nothing: a first minute of play)

    SeenPrograms() = default;
    SeenPrograms(const SeenPrograms&) = delete;
    SeenPrograms& operator=(const SeenPrograms&) = delete;
    ~SeenPrograms() {
        if (f) fclose(f);
    }
    /// What the file at path has; add: new ones are added to it from now on. Keys are the game's code's, whatever the translator
    void open(const std::string& path, bool add) {
        size_t whole = 0;
        if (FILE* r = fopen(path.c_str(), "rb")) {
            uint64_t w = 0;
            if (fread(&w, 8, 1, r) == 1 && w == kMagic)
                for (whole = 1; whole <= kMost && fread(&w, 8, 1, r) == 1; whole++) keys.insert(w);
            fclose(r);
        }
        if (!add || whole > kMost) return;
        if (!(f = fopen(path.c_str(), whole ? "r+b" : "w+b"))) return;
        const uint64_t magic = kMagic;
        // (written after the last whole word: an end in the middle of one is written over)
        if (fseek(f, whole ? (long)(8 * whole) : 0, SEEK_SET) || (!whole && (fwrite(&magic, 8, 1, f) != 1 || fflush(f)))) fclose(f), f = nullptr;
    }
    /// One program dispatched. Only a new one is written
    void saw(uint64_t key) {
        if (!key || keys.size() >= kMost || !keys.insert(key).second || !f) return;
        if (fwrite(&key, 8, 1, f) != 1 || fflush(f)) fclose(f), f = nullptr;
    }
    bool has(uint64_t key) const { return keys.count(key) > 0; }
    size_t size() const { return keys.size(); }
    bool enough() const { return keys.size() >= kLeast; }

private:
    static constexpr uint64_t kMagic = 0x314E454553443344ull;   // ("D3DSEEN1")
    FILE* f = nullptr;
    std::unordered_set<uint64_t> keys;
};

}  // namespace d3d

// (longshot) What the preparation was making as the app ended (d3d_prepare.cpp; docs/d3d12.md section 3.9): kept in a small file, so
// that a program the app ends in, each time, does not end every preparation. After one such end the program is made last and alone;
// after two it is left to play. A player who closes the app meanwhile leaves the same trace: hence twice. No D3D12 here:
// tests/test_d3d12_prepare.py runs it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace d3d {

class PrepareJournal {
public:
    static constexpr int kSkip = 2;        // (this many ends: left to play)
    static constexpr size_t kBusy = 32, kMost = 512;

    PrepareJournal() = default;
    PrepareJournal(const PrepareJournal&) = delete;
    PrepareJournal& operator=(const PrepareJournal&) = delete;
    ~PrepareJournal() {
        if (f) fclose(f);
    }
    /// The file of an earlier preparation read, what it was making counted, and made again. stamp: what the counts are good for (a
    /// build that no longer ends there tries again). Without a file nothing is counted, and all else goes on
    void open(const std::string& path, uint64_t stamp) {
        std::vector<uint64_t> w;
        if (FILE* r = fopen(path.c_str(), "rb")) {
            w.resize(2 + kBusy + 2 * kMost);
            w.resize(fread(w.data(), 8, w.size(), r));
            fclose(r);
        }
        if (w.size() >= 2 + kBusy && w[0] == kMagic && w[1] == stamp) {
            for (size_t i = 2 + kBusy; i + 1 < w.size(); i += 2)
                if (w[i]) count[w[i]] = (int)std::min<uint64_t>(w[i + 1], kSkip);
            for (size_t i = 2; i < 2 + kBusy; i++)
                if (w[i] && (count.size() < kMost || count.count(w[i]))) count[w[i]]++;
        }
        std::memset(busy, 0, sizeof busy);
        if (!(f = fopen(path.c_str(), "wb"))) return;
        w.assign(2 + kBusy, 0);
        w[0] = kMagic, w[1] = stamp;
        for (const auto& [name, n] : count) w.push_back(name), w.push_back((uint64_t)n);
        if (fwrite(w.data(), 8, w.size(), f) != w.size() || fflush(f)) fclose(f), f = nullptr;
    }
    /// How many preparations ended while name was being made
    int ends(uint64_t name) const {
        const auto it = count.find(name);
        return it == count.end() ? 0 : it->second;
    }
    void begin(uint64_t name) {
        if (std::find(busy, busy + kBusy, name) == busy + kBusy) put(0, name);
    }
    void done(uint64_t name) { put(name, 0); }

private:
    static constexpr uint64_t kMagic = 0x31444E4552504433ull;   // ("3DPREND1")
    void put(uint64_t from, uint64_t to) {
        uint64_t* const at = std::find(busy, busy + kBusy, from);
        if (at == busy + kBusy) return;   // (more at once than there is room for: not one of them is counted)
        *at = to;
        if (f && (fseek(f, (long)(8 * (2 + (at - busy))), SEEK_SET) || fwrite(at, 8, 1, f) != 1 || fflush(f))) fclose(f), f = nullptr;
    }
    FILE* f = nullptr;
    uint64_t busy[kBusy]{};
    std::unordered_map<uint64_t, int> count;
};

}  // namespace d3d

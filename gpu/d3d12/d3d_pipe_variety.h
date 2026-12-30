// (longshot) Why a program's draws take more than one pipeline, counted by what sets each new one apart from the nearest the program
// had. A Series S made 2,463 pipelines of draws in one run, 31 minutes of its driver's work, and no log said of how many programs, or
// what a pipeline less would save. No Direct3D here: tests/test_d3d12_pipe_variety.py runs it.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace d3d {

/// What a pipeline is keyed by beside its program, each part as a hash
enum PipePart { kPipeTargets, kPipeVertices, kPipeBias, kPipeRaster, kPipeBlend, kPipeDepth, kPipeParts };
using PipeParts = std::array<uint64_t, kPipeParts>;

/// One thread
class PipeVariety {
public:
    /// A pipeline is made for a program (by whatever names it), for the first time with these parts
    void made(uint64_t program, const PipeParts& parts) {
        std::vector<PipeParts>& had = of_[program];
        int fewest = kPipeParts + 1, part = 0;
        for (const PipeParts& h : had) {
            int n = 0, last = 0;
            for (int i = 0; i < kPipeParts; i++)
                if (h[i] != parts[i]) n++, last = i;
            if (n < fewest) fewest = n, part = last;
        }
        if (!had.empty()) apart_[fewest > 1 ? kPipeParts : part]++;
        had.push_back(parts);
        made_++, told_ = false;
        if (had.size() > most_) most_ = had.size(), most_of_ = program;
    }
    /// All of the run so far; empty: none made since the last call
    std::string line() {
        if (told_) return {};
        told_ = true;
        static constexpr const char* names[kPipeParts + 1] = {"the targets", "the vertices", "the depth bias", "the rasterizer", "the blending",
                                                              "the depth and stencil", "several of these"};
        std::string out = std::to_string(made_) + " pipelines of " + std::to_string(of_.size()) + " programs, the most of one " +
                          std::to_string(most_) + "; the others differ by";
        for (int i = 0; i <= kPipeParts; i++) out += std::string(i ? ", " : " ") + names[i] + " " + std::to_string(apart_[i]);
        return out;
    }
    uint64_t most_of() const { return most_of_; }

private:
    std::unordered_map<uint64_t, std::vector<PipeParts>> of_;
    std::array<int64_t, kPipeParts + 1> apart_{};
    int64_t made_ = 0;
    size_t most_ = 0;
    uint64_t most_of_ = 0;
    bool told_ = true;
};

}  // namespace d3d

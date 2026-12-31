// The pipelines the game asked for on this console, as a file for the page where players share them (gpu/d3d12/d3d_drawshare.h; docs/d3d12.md
// section 3.9): they attach it to a comment. It lies beside launcher.log, new at every start of the app. Those that came with the package are left out: they are
// shared already. Hashes and state only: nothing of the game, and nothing of the player's but the console's name and YeetShot's version.
// Portable (no WinRT): xbox/app/test/test_app.cpp.
#pragma once
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

#include "../../gpu/d3d12/d3d_drawshare.h"

namespace longshot_xbox {

constexpr const char* kSharePage = "github.com/Yeetbot159/Yeetshot/issues/60";
constexpr const char* kShareFile = "pipelines_to_share.txt";
constexpr const char* kSharedPipelines = "longshot_d3d12_pipelines.txt";   // (in the package: what others shared)

struct PipelinesToShare {
    size_t asked = 0, fresh = 0;       // (what play asked for on this console, and those of them nobody shared yet)
    std::string text;                  // (the file; empty: none of them)
};

inline std::string share_bytes_of(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

// noted: longshot_d3d12_draws.bin of the shader cache; shared: the package's file; from: this console and version, for the file's first line
inline PipelinesToShare pipelines_to_share(const std::filesystem::path& noted, const std::filesystem::path& shared, const std::string& from) {
    namespace ds = d3d::drawshare;
    PipelinesToShare out;
    std::unordered_set<uint64_t> there;
    for (const d3d::DrawState& s : ds::read_parts(share_bytes_of(shared), d3d::DrawStates::kMost)) there.insert(ds::name_of(s));
    std::vector<d3d::DrawState> fresh;
    for (const d3d::DrawState& s : ds::noted(share_bytes_of(noted))) {
        out.asked++;
        if (!there.count(ds::name_of(s))) fresh.push_back(s);
    }
    out.fresh = fresh.size();
    if (!fresh.empty()) out.text = std::to_string(fresh.size()) + " pipelines of " + from + "\n" + ds::part(fresh.data(), fresh.size());
    return out;
}

// The file as it is to be: written when it is another, and gone when there is nothing to share. false: it could not be written
inline bool share_file_write(const std::filesystem::path& file, const PipelinesToShare& p) {
    std::error_code ec;
    if (p.text.empty()) return std::filesystem::remove(file, ec), !ec;
    if (share_bytes_of(file) == p.text) return true;
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << p.text;
    f.close();
    return f.good();
}

inline std::string share_said(const PipelinesToShare& p, bool written, const std::string& file) {
    if (!p.asked) return "There are no pipelines to share yet: play for a while with the D3D12 renderer, then press this again.";
    if (p.text.empty()) return "Every pipeline of this console is shared already. Play somewhere new, then press this again.";
    if (!written) return "The file could not be written: " + file + ".";
    return std::to_string(p.fresh) + " pipelines are in " + file + ". Attach that file to a comment at " + kSharePage + ", from a PC or a phone.";
}

}  // namespace longshot_xbox

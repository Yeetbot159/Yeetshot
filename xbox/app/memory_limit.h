// The memory the console lets the app have, and what keeps the game under it. Portable C++ (no WinRT), so a PC test checks it
// (xbox/app/test).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace longshot_xbox {

/// The limit the renderer is given (RX_D3D12_HARD_LIMIT_MB): the row's, and always 96 MB under what the console allows, past which
/// an allocation fails and the graphics driver may stop. console_mb 0: not known, taken as the 5 GB a game in developer mode has.
/// A row of 0 or less is no row's: the most there is, as 0 would be no limit at all
inline int limit_to_keep(int chosen_mb, uint64_t console_mb) {
    const int most = int(std::min<uint64_t>(console_mb > 1024 ? console_mb : 5120, 1u << 20)) - 96;
    return chosen_mb > 0 ? (std::min)(chosen_mb, most) : most;
}

/// How much the whole app may have committed before the game is told that nothing is free and lets go of the areas it left
/// (HOS_RESOURCE_ROOM_MB): 928 MB under the limit, for the load that goes past it
inline int room_for_game(int limit_mb) { return std::clamp(limit_mb - 928, 1024, 4096); }

/// How often the game's code that did not run lately is looked for (xbox/loader/pe_loader.h pel_demand_trim). The console counts a
/// module's code against the app's memory, where a PC counts none of it
constexpr int kCodeTrimEveryMs = 500;

/// How many pieces of 64 KB of code to look at now, with used_mb of the limit in use. With room none: code read again comes from the
/// USB drive, some ms a piece, on the thread that runs it. Nearer the limit more, up to all of the game's code within some 5 s
inline size_t code_to_look_at(uint64_t used_mb, uint64_t limit_mb) {
    if (!limit_mb || used_mb + 800 < limit_mb) return 0;
    if (used_mb + 500 < limit_mb) return 64;
    if (used_mb + 250 < limit_mb) return 256;
    return 1024;
}

/// The app's memory as the console counts it, with a count of one's own where the console's fails or stands still. A Series X's log had
/// 5,021 MB for minutes on end, in every one of a million counts, with 4,159 MB in the process: the renderer made nothing any more, and
/// the picture went black (https://github.com/yeetbot159/yeetshot/issues/34). Any thread
class ConsoleCount {
public:
    static constexpr uint64_t kStandsMs = 3000, kMovedBytes = 32ull << 20;
    /// `says`: the console's answer, in bytes (0: none). `own`: the process's private memory and the game's code in memory (0: not
    /// known). While the console's cannot be used: `own` and what the console last counted beside it
    uint64_t count(uint64_t says, uint64_t own, uint64_t now_ms) {
        std::lock_guard<std::mutex> one(m_);
        if (says && (says != says_ || !own)) {
            says_ = says, own_then_ = own, since_ = now_ms;
            beside_ = own && says > own ? says - own : 0;
            stands_ = false;
            return says;
        }
        if (says && !stands_) {   // (the same answer again: it is one that stands still when the process's own memory changed since)
            const uint64_t moved = own > own_then_ ? own - own_then_ : own_then_ - own;
            if (moved < kMovedBytes || now_ms - since_ < kStandsMs) return says;
            stands_ = true;
        }
        return own ? own + beside_ : says_;
    }

private:
    std::mutex m_;
    uint64_t says_ = 0, own_then_ = 0, beside_ = 0, since_ = 0;
    bool stands_ = false;
};

}  // namespace longshot_xbox

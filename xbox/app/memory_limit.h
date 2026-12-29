// The memory the console lets the app have, and what keeps the game under it. Portable C++ (no WinRT), so a PC test checks it
// (xbox/app/test).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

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

}  // namespace longshot_xbox

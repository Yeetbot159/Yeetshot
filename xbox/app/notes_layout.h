// Which of the Activity's messages the page shows, and where. Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
#pragma once
#include <algorithm>
#include <cstddef>
#include <vector>

namespace longshot_xbox {

struct NotePlace {
    size_t note;   // (its place in the list)
    float y, h;    // (from the top of the room)
};

/// The newest messages that fit whole in `room`, the oldest of them at the top. `heights`: each message's, wrapped, the
/// newest last. A long one, an error that ends in what to do, takes the lines it needs and pushes older ones out; the
/// newest is always there, cut only when it is higher than the room by itself.
inline std::vector<NotePlace> place_notes(const std::vector<float>& heights, float room, float gap) {
    std::vector<NotePlace> placed;
    float used = 0;
    for (size_t i = heights.size(); i-- > 0;) {
        const bool newest = placed.empty();
        const float h = newest ? std::min<float>(heights[i], room) : heights[i];
        if (!newest && used + gap + h > room) break;
        used += (newest ? 0 : gap) + h;
        placed.push_back({i, 0, h});
    }
    std::reverse(placed.begin(), placed.end());
    float y = 0;
    for (NotePlace& p : placed) p.y = y, y += p.h + gap;
    return placed;
}

}  // namespace longshot_xbox

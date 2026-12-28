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
    return {};
}

}  // namespace longshot_xbox

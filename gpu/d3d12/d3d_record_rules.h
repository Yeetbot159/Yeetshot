// (longshot) Recording the game's picture (d3d_record.cpp): which presents are taken, the buffers they come back in, and what the
// menu's row and the app's answer lead to. No Direct3D here: tests/test_d3d12_record.py runs it.
#pragma once

#include <algorithm>
#include <cstdint>

#include "d3d_record_abi.h"

namespace d3d {

/// Which presents are taken: `a_second` of them, evenly, and all of a game that runs no faster
class RecordPace {
public:
    explicit RecordPace(int a_second = longshot_record::kPicturesASecond) : period(1'000'000'000 / a_second) {}
    void begin() { next = INT64_MIN; }
    bool due(int64_t now) {
        // (a present a quarter of a period early is the one meant: a 30 fps game's are never that even)
        if (next != INT64_MIN && now + period / 4 < next) return false;
        next = next == INT64_MIN || now > next + period ? now + period : next + period;
        return true;
    }

private:
    int64_t period, next = INT64_MIN;
};

/// The buffers the pictures come back from the GPU in: each waits for the fence's value of its frame. When none is free the present
/// is left out of the recording: the game never waits for it
template <int N>
class RecordRing {
public:
    /// One that is free, or -1
    int take() const {
        for (int i = 0; i < N; i++)
            if (!due[i]) return i;
        return -1;
    }
    void sent(int i, uint64_t value) { due[i] = value; }   // (never 0)
    /// The oldest of those the GPU is done with, or -1
    int done(uint64_t completed) const {
        int at = -1;
        for (int i = 0; i < N; i++)
            if (due[i] && due[i] <= completed && (at < 0 || due[i] < due[at])) at = i;
        return at;
    }
    void free(int i) { due[i] = 0; }
    bool idle() const {
        return std::all_of(due, due + N, [](uint64_t d) { return !d; });
    }

private:
    uint64_t due[N]{};
};

/// The menu's row (Record gameplay) and the app's answer, at each present
class RecordRow {
public:
    enum class Do {
        nothing,
        start,
        record,
        stop,    // (the player switched it off)
        ended,   // (the recording ended by itself: the row is put back to Off)
    };
    Do step(bool row, int app) {
        using namespace longshot_record;
        if (!row) {
            held = false;
            if (!running) return Do::nothing;
            return running = false, Do::stop;
        }
        // (the row is changed by the game at a later frame: until it reads Off nothing begins again)
        if (held) return Do::nothing;
        if (!running) return running = true, Do::start;
        if (app == kStarting || app == kOn) return Do::record;
        return running = false, held = true, Do::ended;
    }
    /// The renderer ends it: no memory for it
    void end() { running = false, held = true; }

private:
    bool running = false, held = false;
};

/// The memory at its limit for about a second of presents: the recording ends, before the console closes the game
class RecordMemory {
public:
    void begin() { at_limit = 0; }
    bool gone(int level) { return (at_limit = level >= 3 ? at_limit + 1 : 0) >= 45; }

private:
    int at_limit = 0;
};

/// Where a picture of w x h lies in the recording's: whole, its shape kept, in the middle, on even pixels (the chroma's)
struct RecordPlace {
    int x, y, w, h;
};
inline RecordPlace record_place(uint32_t w, uint32_t h) {
    using namespace longshot_record;
    if (!w || !h) return {0, 0, 0, 0};
    uint64_t to_w = kWidth, to_h = ((uint64_t)h * kWidth + w / 2) / w;
    if (to_h > kHeight) to_h = kHeight, to_w = ((uint64_t)w * kHeight + h / 2) / h;
    const int pw = std::max(2, (int)to_w & ~1), ph = std::max(2, (int)to_h & ~1);
    return {((int)kWidth - pw) / 2 & ~1, ((int)kHeight - ph) / 2 & ~1, pw, ph};
}

}  // namespace d3d

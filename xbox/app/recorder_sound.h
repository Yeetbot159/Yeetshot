// (longshot) The game's sound as the recording takes it (recorder.cpp): mixed down to two channels at 48,000 Hz, and laid beside the
// picture by the clock. The game hands XAudio2 its sound some buffers ahead, stops in between, and may hand over none at all, while the
// video file wants one sound without a hole. No Windows here: xbox/app/test/test_app.cpp runs it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "speakers.h"

namespace longshot_xbox {

inline constexpr uint32_t kRecordRate = 48000;

/// 16-bit samples of `channels` (1, 2 or the game's 5.1) at `rate` as loud as they are played, for two speakers at kRecordRate. Empty:
/// a layout nobody knows
inline std::vector<int16_t> sound_to_stereo(const int16_t* in, uint32_t frames, uint32_t channels, uint32_t rate, float volume) {
    std::vector<int16_t> out;
    if (!in || !frames || !rate || (channels != 1 && channels != 2 && channels != 6)) return out;
    float matrix[6 * kMostSpeakers]{};
    if (channels == 6) speaker_matrix(2, 0, matrix);
    const auto at = [&](uint32_t frame, int side) -> float {
        const int16_t* const s = in + size_t((std::min)(frame, frames - 1)) * channels;
        if (channels == 1) return s[0];
        if (channels == 2) return s[side];
        float v = 0;
        for (int c = 0; c < 6; c++) v += s[c] * matrix[c + 6 * side];
        return v;
    };
    const uint32_t n = uint32_t((uint64_t(frames) * kRecordRate + rate / 2) / rate);
    out.resize(size_t(n) * 2);
    for (uint32_t i = 0; i < n; i++) {
        const double p = double(i) * rate / kRecordRate;
        const uint32_t k = uint32_t(p);
        const float part = float(p - k);
        for (int side = 0; side < 2; side++) {
            float v = at(k, side);
            if (part > 0) v += (at(k + 1, side) - v) * part;
            out[size_t(i) * 2 + size_t(side)] = int16_t(std::lround((std::clamp)(v * volume, -32768.0f, 32767.0f)));
        }
    }
    return out;
}

/// The recording's sound is one run of frames from its beginning. Where the next ones go: after those before, as they were handed over in
/// a row, unless the clock says another place by more than kSlack
class SoundClock {
public:
    static constexpr int64_t kSlack = kRecordRate / 12;   // (some 83 ms: the buffers the game is ahead by are not always as many)
    struct Place {
        int64_t silence;   // (frames of it that go in first)
        int64_t drop;      // (of the sound's own first frames, that are late: others are there already)
    };
    /// `frames` of sound heard from `heard` on (frames since the recording began; below 0: before it)
    Place place(int64_t heard, int64_t frames) {
        const int64_t off = heard - end_;
        Place p{0, 0};
        if (off > kSlack || (!end_ && off > 0)) p.silence = off;
        else if (off < -kSlack || (!end_ && off < 0)) p.drop = (std::min)(-off, frames);
        end_ += p.silence + frames - p.drop;
        return p;
    }
    /// The picture is at `now` and no sound came for a while: how much silence goes in, so that the file's two parts keep together (the
    /// writer waits for the one that is behind)
    int64_t quiet(int64_t now) {
        if (now - end_ < kRecordRate / 2) return 0;
        const int64_t n = now - kRecordRate / 4 - end_;
        return end_ += n, n;
    }
    int64_t end() const { return end_; }

private:
    int64_t end_ = 0;
};

}  // namespace longshot_xbox

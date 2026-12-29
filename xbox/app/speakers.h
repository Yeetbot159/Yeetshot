// (longshot) The game's sound on the console's speakers: how loud each of its channels (host/nn_audio.c: FL FR FC LFE BL BR)
// is on each of the console's. Given to XAudio2 in words, not left to it: the game puts what people say in the centre alone, and
// with 5.1 set by hand one player heard the music and nobody speak (issue 31). No Windows here: xbox/app/test/test_app.cpp runs it.
#pragma once

#include <cstdint>

namespace longshot_xbox {

inline constexpr uint32_t kFrontLeft = 0x1, kFrontRight = 0x2, kCentre = 0x4, kLow = 0x8, kBackLeft = 0x10, kBackRight = 0x20,
                          kSideLeft = 0x200, kSideRight = 0x400;   // (ksmedia.h SPEAKER_)
inline constexpr uint32_t kMostSpeakers = 8;

/// out[source + 6 * speaker], as IXAudio2Voice::SetOutputMatrix reads it, for `speakers` of them named by mask. false: not a
/// layout with a front pair, XAudio2's own is kept. A channel with no speaker goes to the front pair as loud as in the game's own
/// mix down to stereo (nn_audio.c render_frame)
inline bool speaker_matrix(uint32_t speakers, uint32_t mask, float (&out)[6 * kMostSpeakers]) {
    for (float& v : out) v = 0;
    if (speakers < 2 || speakers > kMostSpeakers) return false;
    if (!mask && speakers == 2) mask = kFrontLeft | kFrontRight;
    uint32_t named = 0;
    for (uint32_t m = mask; m; m &= m - 1) named++;
    if (named != speakers) return false;
    const auto at = [&](uint32_t speaker) {   // (its place: the speakers come in the order of their bits)
        if (!(mask & speaker)) return -1;
        int n = 0;
        for (uint32_t m = mask & (speaker - 1); m; m &= m - 1) n++;
        return n;
    };
    const int left = at(kFrontLeft), right = at(kFrontRight);
    if (left < 0 || right < 0) return false;
    const auto put = [&](int source, int speaker, float gain) { out[source + 6 * speaker] = gain; };
    put(0, left, 1), put(1, right, 1);
    if (at(kCentre) >= 0) put(2, at(kCentre), 1);
    else put(2, left, 0.7071f), put(2, right, 0.7071f);
    if (at(kLow) >= 0) put(3, at(kLow), 1);
    else put(3, left, 0.5f), put(3, right, 0.5f);
    const bool back = at(kBackLeft) >= 0 && at(kBackRight) >= 0, side = at(kSideLeft) >= 0 && at(kSideRight) >= 0;
    if (back) put(4, at(kBackLeft), 1), put(5, at(kBackRight), 1);
    else if (side) put(4, at(kSideLeft), 1), put(5, at(kSideRight), 1);
    else put(4, left, 0.7071f), put(5, right, 0.7071f);
    return true;
}

}  // namespace longshot_xbox

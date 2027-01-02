// (longshot) Recording the game's picture: what the Direct3D 12 renderer and the app that loads it say to each other, through the
// export LongshotRecord of the app's own dcomp.dll (xbox/app/dcomp_shim.h). The two come in one package, so nothing of this is in the
// game the player built. No Windows here: both sides' tests include it.
#pragma once

#include <cstdint>

namespace longshot_record {

/// The recording's picture: NV12 (the luma's rows, then the chroma's pairs, no padding), BT.709 of limited range
constexpr uint32_t kWidth = 1280, kHeight = 720, kBytes = kWidth * kHeight * 3 / 2;
constexpr int kPicturesASecond = 30;

enum Ask : int {
    kState = 0,     // (only the answer)
    kStart = 1,
    kPicture = 2,   // (with a Picture: copied before the call returns, which never waits for the encoder)
    kStop = 3,      // (the file is finished afterwards, on the app's thread)
};
enum State : int {
    kNone = 0,       // (this app has no recorder)
    kOff = 1,
    kStarting = 2,
    kOn = 3,
    kFailed = 4,     // (could not begin, or ended by itself: launcher.log says why)
};
struct Picture {
    uint32_t size;          // (sizeof this)
    uint32_t bytes;         // (kBytes)
    const uint8_t* nv12;
    int64_t at;             // (QueryPerformanceCounter as it was presented)
};

}  // namespace longshot_record

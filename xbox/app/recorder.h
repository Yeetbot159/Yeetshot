// (longshot) The video of the game's picture and sound (the menu's row Record gameplay): MP4, H.264 1280x720 at 30 a second and AAC, by
// the console's own encoders (Media Foundation). The renderer hands over the pictures (gpu/d3d12/d3d_record.cpp, through dcomp.dll's
// export LongshotRecord), platform.cpp the sound as the game plays it. All the work is on a thread of this file's: whoever hands something
// over only copies it, and when the encoder is behind it is left out. No WinRT: xbox/app/test/test_recorder.cpp records on a PC.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "../../gpu/d3d12/d3d_record_abi.h"

namespace longshot_xbox::recorder {

struct Setup {
    std::filesystem::path folder;    // (where the videos go, the player's drive)
    std::filesystem::path instead;   // (and where when that takes none: the app's own storage)
    std::function<void(const std::string&)> log;
    void* (*load)(const char* dll) = nullptr;   // (Media Foundation's DLLs are looked up as it first records: no part of the app's start)
    void* (*find)(void* module, const char* name) = nullptr;
};
void setup(Setup with);

/// What LongshotRecord answers (longshot_record::Ask, a State comes back). Any thread; never waits for the encoder
int ask(int what, const longshot_record::Picture* picture);

/// (any thread) A buffer of 16-bit sound as it goes to the speakers, behind `ahead` frames that are not heard yet. stream: whose it is
void sound(const void* stream, const int16_t* samples, uint32_t frames, uint32_t channels, uint32_t rate, float volume, uint64_t ahead);

/// The recording, if there is one, is ended and its file finished, for at most that long: the app is being suspended or closed
void finish(uint32_t most_ms);

}  // namespace longshot_xbox::recorder

// (longshot) A program whose translation ran out of memory (std::bad_alloc) is not one that does not translate: on a console at its
// memory limit six were taken for that in a player's log, and kept so in the program cache, their draws left out in every later run
// too. When d3d_shader.cpp's program_for tries one again. No Direct3D here: tests/test_d3d12_memory_failures.py runs it
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>

namespace d3d {

/// Whether a translation that threw e may be whole another time
inline bool out_of_memory(const std::exception& e) { return dynamic_cast<const std::bad_alloc*>(&e) != nullptr; }

/// Whether a program that ran out of memory at `failed_at`, its `tries`-th time, is translated again at `now` (nanoseconds): a
/// second after the first, twice as long after each, a minute at most (each try takes the memory the game is short of)
inline bool translate_again(size_t tries, int64_t failed_at, int64_t now) {
    int64_t wait = 1'000'000'000;
    for (size_t i = 1; i < tries && wait < 60'000'000'000; i++) wait *= 2;
    return now - failed_at >= (wait < 60'000'000'000 ? wait : 60'000'000'000);
}

}  // namespace d3d

// (longshot) Dynamic resolution on this back end: with Render resolution on Auto, the 3D's size follows the GPU's time. The controller is the
// Vulkan back end's (gpu/vk/drs.h); here are its measurements, about a second each, and the stop in use as any thread reads it. docs/d3d12.md
// section 9.1. No Direct3D in it: tests/test_d3d12_dynamic_resolution.py compiles it
#pragma once

#include <atomic>
#include <cstdint>

#include "../vk/drs.h"

namespace d3d {

/// A second or so of play, from counters that only grow
class DrsWindow {
public:
    struct Means {
        double gpu_ms = 0, draws = 0, fps = 0;
    };
    /// A present at now_ns, with the GPU's time and the draws counted so far. true: a window ended, in *out. One with a stop in it (a loading
    /// screen, a pause) is dropped: its rate says nothing about the GPU
    bool present(int64_t now_ns, int64_t gpu_ns, int64_t draws, Means* out) {
        if (!at || now_ns < at) return start(now_ns, gpu_ns, draws), false;
        const int64_t span = now_ns - at;
        if (++frames < 4 || span < kSecond) return false;
        *out = {(double)(gpu_ns - gpu) / (double)frames / 1e6, (double)(draws - drawn) / (double)frames, (double)frames * 1e9 / (double)span};
        start(now_ns, gpu_ns, draws);
        return span <= 3 * kSecond;
    }
    void forget() { at = 0; }

private:
    static constexpr int64_t kSecond = 1'000'000'000;
    int64_t at = 0, gpu = 0, drawn = 0, frames = 0;
    void start(int64_t now_ns, int64_t gpu_ns, int64_t draws) { at = now_ns, gpu = gpu_ns, drawn = draws, frames = 0; }
};

/// The stop in use, with the upscaler it is for: one thread stores it, any reads it
class DrsStop {
public:
    void set(int upscaler, int id) { v.store(id ? (uint32_t)upscaler << 8 | (uint32_t)id : 0, std::memory_order_release); }
    /// The Render resolution value of Auto now. 0: none (the whole size)
    int now(int upscaler) const {
        const uint32_t x = v.load(std::memory_order_acquire);
        return x && x >> 8 == (uint32_t)upscaler ? (int)(x & 0xff) : 0;
    }

private:
    std::atomic<uint32_t> v{0};
};

/// (any thread) Auto steps the size here: unless RX_D3D12_DRS=0, or HOS_RES_SCALE holds it
bool drs_allowed();
/// (any thread) and the rows ask for it now: the lists' GPU time is measured
bool drs_wanted();
/// (any thread) The Render resolution value Auto stands at for the upscaler drawn (d3d_settings.h upscaler_here); 0: the whole size
int drs_resolution(int upscaler);
/// (at each present of the game's, on its thread)
void drs_present();

}  // namespace d3d

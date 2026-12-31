// (longshot) The depth bias a pipeline is made with. D3D12 has it in the pipeline, and a console's driver takes it nowhere else: of 3,527
// pipelines a Series X made in one session (issue 42) 1,733 differed from another in the bias alone, 358 of one program, each some
// tenths of a second of the driver's work with what it draws missing until then. No device in here: tests/test_d3d12_draws_held.py
#pragma once

#include <cmath>

namespace d3d {

/// x to that many significant bits, the nearest: 5 leave a whole number up to 32 as it is, and move no value by more than 1/32 of it, so
/// that a bias twice another's stays so. bits < 1: x as it is
inline float bias_rounded(float x, int bits) {
    if (bits < 1 || bits > 23 || x == 0.0f || !std::isfinite(x)) return x;
    int e = 0;
    const float m = std::frexp(x, &e);   // (0.5 to 1)
    return std::ldexp(std::nearbyint(std::ldexp(m, bits)), e - bits);
}

}  // namespace d3d

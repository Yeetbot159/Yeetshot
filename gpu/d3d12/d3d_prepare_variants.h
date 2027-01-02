// (longshot) Which variants of a graphics program Precompile translates (docs/d3d12.md section 3.9, d3d_prepare.cpp): by what its vertex
// stage reads, as its header says. A draw's vertex formats are part of its program's key (graphics_key), and the shader list does not say
// them. What the game does was counted in the draws players sent (3,506 programs of Direct3D, 22,811 of Vulkan; tests/test_d3d12_variants.py
// counts the former again): attribute 6, and 7 where it is read, are the bone indices, integers; a model with bones stores attributes 1
// and 2 packed, whichever it reads, and never as floats; one without them has both packed or neither, and a lone one as floats. The rest
// is made only where a draw is known to have asked for it. No Direct3D here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace d3d {

/// prepare_program's `inputs` (d3d_shader.h): 1 attribute 6 as integers, 2 attributes 6 and 7, and this bit 1 and 2 as RGB10A2SN
constexpr int kVariantSnorm = 4;

struct PrepareVariants {
    struct One {
        int inputs;
        bool always;   // (else: where a noted or shared draw's program is this one)
    } of[6];
    size_t n = 0;
};

/// reads: a bit for each generic attribute the vertex stage reads (0: a compute or mesh program, or none). Those always made come first
constexpr PrepareVariants prepare_variants_of(uint32_t reads) {
    const int bones = reads >> 6 & 1 ? (reads >> 7 & 1 ? 2 : 1) : 0;
    const bool one = (reads & 6u) != 0, both = (reads & 6u) == 6u;
    PrepareVariants v{};
    for (const bool always : {true, false})
        for (const int snorm : {0, kVariantSnorm})
            for (int b = 0; b <= bones; b++) {
                if (snorm && !one) continue;
                const bool made = bones ? b == bones && (snorm != 0) == one : !snorm || both;
                if (made == always) v.of[v.n++] = {snorm | b, always};
            }
    return v;
}

}  // namespace d3d

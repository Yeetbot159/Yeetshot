/* (longshot) The scene's camera as the game writes it for its scene draws: the block their vertex stage's uniform buffer 0 holds
   (NVN binding 0; the Vulkan back end's uniform buffer 3), read for the temporal upscalers' inputs. The block's first kBytes:
     - 0x30: the view-projection, row major, this frame's jitter in it (the camera the scene is drawn with)
     - 0x70: the projection alone, row major; its w row (0, 0, -1, 0) at 0xa0 (a perspective one), and in its third column the
       offset sead's projection gave the frustum: 2 * offset at 0x78 and 0x88, which moves the picture by -that (the jitter)
     - 0x120: the size of the target the block is drawn into, two floats
   An OpenGL-style projection, depth -1 to 1: P[2][2] = -(f + n) / (f - n) and P[2][3] = -2fn / (f - n), its planes and field of
   view taken from those. The Vulkan back end reads the same block in gpu/vk/vk_temporal.cpp temporal_note_scene_draw and
   gpu/vk/vk_fsr3_inputs.cpp note_scene_draw; the Direct3D 12 back end's gpu/d3d12/d3d_temporal.cpp through this. Plain C++, no
   renderer's types: tests/test_scene_camera.py compiles it as it is. */
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace mkwvk::scene_camera {

constexpr uint32_t kBytes = 0x230;   // (the block as far as it is read)

struct Camera {
    float current[16]{};      // the view-projection (0x30), this frame's jitter in it
    float projection[16]{};   // the projection (0x70)
    float jitter[2]{};        // the projection's offset in clip space, as it moves the picture: -P[0][2], -P[1][2]
    float near_z = 0.0f, far_z = 0.0f, fov_y = 0.0f;   // (0: the projection does not read as a plain perspective one)
};

/// The camera in a block (c: its first kBytes as floats) a draw into a target of width x height reads. false: it is not the scene
/// camera's: the size at 0x120 is not the target's, or the projection's w row is not (0, 0, -1, 0)
inline bool parse(const float* c, uint32_t width, uint32_t height, Camera* k) {
    if (c[0x120 / 4] != (float)width || c[0x124 / 4] != (float)height || c[0xa0 / 4] != 0.0f || c[0xa4 / 4] != 0.0f ||
        c[0xa8 / 4] != -1.0f || c[0xac / 4] != 0.0f)
        return false;
    std::memcpy(k->current, c + 0x30 / 4, sizeof k->current);
    std::memcpy(k->projection, c + 0x70 / 4, sizeof k->projection);
    k->jitter[0] = -c[0x78 / 4], k->jitter[1] = -c[0x88 / 4];
    const float p11 = c[0x84 / 4], p22 = c[0x98 / 4], p23 = c[0x9c / 4];
    const float n = p23 / (p22 - 1.0f), f = p23 / (p22 + 1.0f);
    const bool plain = std::isfinite(n) && n > 0.0f && p11 > 0.0f && (!std::isfinite(f) || f > n);
    k->near_z = plain ? n : 0.0f, k->far_z = plain ? (std::isfinite(f) ? f : 1e9f) : 0.0f;
    k->fov_y = plain ? 2.0f * std::atan(1.0f / p11) : 0.0f;
    return true;
}

}  // namespace mkwvk::scene_camera

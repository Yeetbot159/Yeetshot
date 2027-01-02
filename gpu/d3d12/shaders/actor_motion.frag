#version 450
// (longshot) Actor motion on the Direct3D 12 back end (actor_motion.vert): where the draw is what the scene shows (its depth within
// pc.tolerance float steps of the scene's, or pc.depth_step, what the scene's own format rounds it by), the motion from where it is now (the pixel, the jitter taken off) to where it was, in render
// pixels, as gpu/vk/shaders/dlss_prep.comp makes the camera's
layout(binding = 0) uniform sampler2D scene_depth;
layout(push_constant) uniform P {
    uint nbones, sets;
    uint formats;
    uint tolerance;
    vec2 size, jitter;
    float depth_step;
} pc;
layout(location = 0) in vec4 before;
layout(location = 0) out vec2 motion;

void main() {
    const vec2 uv = gl_FragCoord.xy / pc.size;
    const float shown = textureLod(scene_depth, uv, 0.0).r;
    const uint scene = floatBitsToUint(shown), here = floatBitsToUint(gl_FragCoord.z);
    if (max(scene, here) - min(scene, here) > pc.tolerance && abs(shown - gl_FragCoord.z) > pc.depth_step) discard;
    if (before.w <= 1e-6) discard;
    const vec2 now = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - pc.jitter;
    const vec2 then = before.xy / before.w;
    const vec2 px = vec2(then.x - now.x, now.y - then.y) * 0.5 * pc.size;
    if (!all(lessThan(abs(px), vec2(16384.0)))) discard;
    motion = px;
}

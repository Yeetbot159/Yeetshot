#version 450
// (longshot) Actor motion on the Direct3D 12 back end (d3d_actor_motion.h): a skinned draw of the scene drawn again, its vertices skinned
// with this frame's bones and with the frame before's, so each pixel it covers gets its own motion and not that of what is behind it.
// What gpu/vk/shaders/dlss_actor.vert does, with the vertices from the input assembler. The game skins in model space and adds the
// object's origin: world = sum(weight * bone * p) + origin.
layout(std140, binding = 0) uniform Poses { vec4 row[10 + 2 * 3 * 280]; } c;   // (d3d_actor_motion.h constants)
layout(push_constant) uniform P {
    uint nbones, sets;
    uint formats;      // (dlss_actor.h: 8 << set: one bone, 32 << set: two, else four; 128 << set: no weight, it weighs 1)
    uint tolerance;
    vec2 size, jitter;
    float depth_step;
} pc;
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 weights0;
layout(location = 2) in uvec4 joints0;
layout(location = 3) in vec4 weights1;
layout(location = 4) in uvec4 joints1;
layout(location = 0) out vec4 before;

vec3 skinned(uint at, uint joint, vec4 p) {
    const uint b = at + joint * 3u;
    return vec3(dot(c.row[b], p), dot(c.row[b + 1u], p), dot(c.row[b + 2u], p));
}
vec4 camera(uint at, vec4 p) { return vec4(dot(c.row[at], p), dot(c.row[at + 1u], p), dot(c.row[at + 2u], p), dot(c.row[at + 3u], p)); }

void main() {
    const vec4 p = vec4(position, 1.0);
    vec3 now = vec3(0.0), then = vec3(0.0);
    for (uint s = 0u; s < pc.sets && s < 2u; s++) {
        const uint n = (pc.formats & (8u << s)) != 0u ? 1u : (pc.formats & (32u << s)) != 0u ? 2u : 4u;   // (the rest read as 0, 0, 1)
        const uvec4 j = s == 0u ? joints0 : joints1;
        const vec4 w = (pc.formats & (128u << s)) != 0u ? vec4(1.0) : s == 0u ? weights0 : weights1;
        for (uint k = 0u; k < n; k++) {
            if (w[k] <= 0.0 || j[k] >= pc.nbones) continue;
            now += w[k] * skinned(10u, j[k], p);
            then += w[k] * skinned(10u + 3u * pc.nbones, j[k], p);
        }
    }
    const vec4 clip = camera(0u, vec4(now + c.row[8].xyz, 1.0));
    before = camera(4u, vec4(then + c.row[9].xyz, 1.0));
    gl_Position = vec4(clip.xy, (clip.z + clip.w) * 0.5, clip.w);   // (the game's clip space: y up as Direct3D's, depth -1 to 1)
}

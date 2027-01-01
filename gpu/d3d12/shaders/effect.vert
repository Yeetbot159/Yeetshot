#version 450
// (longshot) A mod's output effect's full-screen pass on this back end (gpu/d3d12/d3d_effects.cpp): one triangle over the picture
// and, with UV, the effect template's uv (docs/modding/gfx.md): 0 to 1 across the picture, 0 at its top left. As the Vulkan back
// end's gpu/vk/shaders/fx.vert, its y turned over: Direct3D's clip space goes up. Made with and without uv, as Direct3D 12 links
// the stages by their registers, and a pass that reads no uv has none for it.
#ifdef UV
layout(location = 0) out vec2 uv;
#endif
void main() {
    const vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
#ifdef UV
    uv = p;
#endif
    gl_Position = vec4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}

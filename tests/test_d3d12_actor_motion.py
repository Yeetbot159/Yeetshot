"""Direct3D 12: the motion of what moves by itself, for the temporal upscalers (gpu/d3d12/d3d_actor_motion.h): which draws are a skinned
model's, how many bones it uses, what is kept of a frame's, which draw of the frame before each one is, and the constant buffer its shader
reads. Then actor_motion.vert's own skinning, its GLSL run here as C++ on that buffer, against the sum written out. No GPU, driver or game file;
xbox/app/test/test_renderer.cpp looks at the pixels:

python -I -B tests/test_d3d12_actor_motion.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

vert = (ROOT / "gpu/d3d12/shaders/actor_motion.vert").read_text(encoding="utf-8")
body = vert[vert.index("vec3 skinned("):]
# (GLSL's swizzles as members of the small vectors below)
SHADER = re.sub(r"\.(xyz|xy)\b", r".\1()", body).replace("void main()", "void vertex_main()")

made = (ROOT / "gpu/d3d12/d3d_actor_motion_gpu.inc").read_text(encoding="utf-8")
# (a draw on a list after a copy made the B580 fault: each is taken as the game's draws are, on a list of its own then)
if not re.search(r"const bool taken = take_all\(\[&\] \{.*?\n        \}, 1\);", made, re.S):
    raise SystemExit("FAIL: actor motion is drawn on a command list that holds a copy")
# (an indirect draw's arguments are the GPU's: what the op stream gives in their place is no draw of the model)
if "if (temporal_on && a.indexed && !a.indirect && " not in (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8"):
    raise SystemExit("FAIL: an indirect draw is noted as a skinned draw")

# The pipeline of a vertex format, its function cut out of the source: with the console's memory full the driver's compiler writes to the null
# it is given, so it is not asked then, and the vertex format is not given up
PIPELINE = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>
#define NEED(c) do { if (!(c)) printf("FAIL line %d: %s\n", __LINE__, #c), std::exit(1); } while (0)
using UINT = unsigned;
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16G16_FLOAT };
enum { D3D12_COLOR_WRITE_ENABLE_ALL = 15, D3D12_FILL_MODE_SOLID = 3, D3D12_CULL_MODE_NONE = 1, TRUE = 1, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE = 3 };
struct Bytes { const void* p; size_t n; };
struct D3D12_INPUT_ELEMENT_DESC { const char* SemanticName; UINT SemanticIndex; DXGI_FORMAT Format; UINT InputSlot, AlignedByteOffset; };
struct D3D12_GRAPHICS_PIPELINE_STATE_DESC {
    void* pRootSignature;
    Bytes VS, PS;
    struct { struct { int RenderTargetWriteMask; } RenderTarget[8]; } BlendState;
    UINT SampleMask;
    struct { int FillMode, CullMode, DepthClipEnable; } RasterizerState;
    struct { const D3D12_INPUT_ELEMENT_DESC* p; UINT n; } InputLayout;
    int PrimitiveTopologyType;
    UINT NumRenderTargets;
    DXGI_FORMAT RTVFormats[8];
    struct { UINT Count; } SampleDesc;
};
struct ID3D12PipelineState { UINT of; };
template <class T> struct Ref { T* p = nullptr; T* get() const { return p; } T** put() { return &p; } };
struct Stage { std::vector<uint8_t> dxil; };
struct { struct { std::vector<Stage> stages{{std::vector<uint8_t>(3000)}}; } p; } actor_vertex, actor_fragment;
struct { void* get() { return nullptr; } } root_graphics;
struct ActorInputs { uint32_t at[5]{}; DXGI_FORMAT format[5]{}; uint64_t key = 0; };
struct Waiting { explicit Waiting(const char*) {} };
bool room = true, driver = true;
size_t asked = 0;
int compiled = 0;
size_t pipeline_bytes(size_t dxil) { return dxil * 10; }
bool memory_there(size_t bytes, int ms) { asked = bytes; NEED(!ms); return room; }   // (replay_mu is held: never waited for)
bool device_ok(int hr, const char*) { return hr >= 0; }
void debug_messages() {}
#define IID_PPV_ARGS(x) x
struct Device {
    int CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d, ID3D12PipelineState** out) {
        NEED(room && d->InputLayout.n == 5);
        compiled++;
        if (!driver) return -1;
        return *out = new ID3D12PipelineState{(UINT)compiled}, 0;
    }
};
struct { Device* dev = new Device; } dev;
@PIPELINE@
int main() {
    ActorInputs a, b, c;
    a.key = 1, b.key = 2, c.key = 3;
    int left = 2;
    room = false;
    NEED(!actor_pipeline(a, &left) && !compiled && asked == 60000);   // (no memory: the driver is not asked)
    room = true, left = 2;
    ID3D12PipelineState* const made = actor_pipeline(a, &left);       // (asked again the next frame)
    NEED(made && compiled == 1 && actor_pipeline(b, &left) && compiled == 2);
    NEED(!actor_pipeline(c, &left) && compiled == 2);                 // (this frame's share is made)
    room = false;
    NEED(actor_pipeline(a, &left) == made && compiled == 2);          // (held: nothing to make)
    room = true, left = 2, driver = false;
    NEED(!actor_pipeline(c, &left) && compiled == 3 && !actor_pipeline(c, &left) && compiled == 3);   // (refused: not asked each frame)
}
""".replace("@PIPELINE@", block(made, "ID3D12PipelineState* actor_pipeline(const ActorInputs& in, int* few_left) {"))

PROGRAM = r"""
#include "gpu/d3d12/d3d_actor_motion.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
using namespace d3d::actor_motion;
#define NEED(c) do { if (!(c)) printf("FAIL line %d: %s\n", __LINE__, #c), std::exit(1); } while (0)

// what the shader is made of
using uint = unsigned;
struct vec2 { float x, y; };
struct vec3 { float x = 0, y = 0, z = 0; vec3(float a) : x(a), y(a), z(a) {} vec3(float a, float b, float c) : x(a), y(b), z(c) {} };
struct vec4 {
    float v[4]{};
    vec4() = default;
    explicit vec4(float a) : v{a, a, a, a} {}
    vec4(float a, float b, float c, float d) : v{a, b, c, d} {}
    vec4(vec3 a, float d) : v{a.x, a.y, a.z, d} {}
    vec4(vec2 a, float c, float d) : v{a.x, a.y, c, d} {}
    float operator[](uint i) const { return v[i]; }
    vec3 xyz() const { return {v[0], v[1], v[2]}; }
    vec2 xy() const { return {v[0], v[1]}; }
};
struct uvec4 { uint v[4]{}; uint operator[](uint i) const { return v[i]; } };
vec3 operator+(vec3 a, vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
vec3 operator*(float k, vec3 a) { return {k * a.x, k * a.y, k * a.z}; }
vec3& operator+=(vec3& a, vec3 b) { return a = a + b; }
float dot(vec4 a, vec4 b) { return a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2] + a.v[3] * b.v[3]; }
struct { vec4 row[kMaxRows]; } c;
Push pc;
vec3 position(0);
vec4 weights0, weights1, before, gl_Position;
uvec4 joints0, joints1;
@SHADER@

nvn_va_st at(int fmt, uint32_t offset, uint32_t stream = 0) { nvn_va_st a{}; a.fmt = (uint32_t)fmt & 0xff, a.offset = offset & 0x7ffff, a.stream = stream & 31; return a; }
struct Attributes { nvn_va_st a[16]{}; };
Attributes model_of(int pos, int w0, int j0, int w1 = 0, int j1 = 0) {
    Attributes x;
    x.a[0] = at(pos, 0), x.a[4] = at(w0, 12), x.a[6] = at(j0, 16), x.a[5] = at(w1, 25), x.a[7] = at(j1, 26);
    return x;
}
Layout got;
bool skinned(const Attributes& x, int n = 8) { got = Layout{}; return skinned_layout(x.a, n, &got); }
bool close(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main() {
    namespace da = dlss_actor;
    // the draws it takes, and what it says of them
    NEED(skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI)) && got.sets == 1 && !got.formats && got.weights[0] == 12 && got.joints[0] == 16);
    NEED(skinned(model_of(NVN_FORMAT_RGBA16F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8UI)) && got.formats == (da::kHalfPosition | da::kByteJoints));
    NEED(skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI, NVN_FORMAT_R8, NVN_FORMAT_R8UI)) && got.sets == 2);
    NEED(got.formats == (da::kSingle << 1 | da::kByteJoints << 1) && got.weights[1] == 25 && got.joints[1] == 26 && influences(got.formats, 0) == 4 && influences(got.formats, 1) == 1);
    NEED(skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI, NVN_FORMAT_R8, NVN_FORMAT_R8UI), 7) && got.sets == 1);
    NEED(skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RG8, NVN_FORMAT_RG8UI)) && got.formats == (da::kPair | da::kByteJoints) && influences(got.formats, 0) == 2);
    NEED(skinned(model_of(NVN_FORMAT_RGB32F, 0, NVN_FORMAT_R16UI)) && got.formats == (da::kSingle | da::kNoWeight) && !got.weights[0]);
    // those it leaves: no joints, a weight alone at the first set, a second stream, a position of another kind, too few attributes
    NEED(!skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, 0)) && !skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_R8, NVN_FORMAT_R8UI)));
    NEED(!skinned(model_of(NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI)) && !skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI), 6));
    for (const int i : {0, 4, 6}) {
        Attributes x = model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI);
        x.a[i].stream = 1;
        NEED(!skinned(x));
    }

    // the bones of a palette a model uses: its own vertices' alone, a joint without a weight left out, and a restart index
    std::map<uint64_t, std::vector<uint8_t>> memory;
    const auto read = [&](uint64_t from, void* to, size_t n) {
        auto it = --memory.upper_bound(from);
        NEED(from - it->first + n <= it->second.size());   // (never past what the game bound)
        std::memcpy(to, it->second.data() + (from - it->first), n);
    };
    Model m;
    NEED(skinned(model_of(NVN_FORMAT_RGB32F, NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA16UI, NVN_FORMAT_R8, NVN_FORMAT_R16UI)));
    m.layout = got, m.vbuf = 0x1000, m.stride = 28, m.vsize = 6 * 28, m.ibuf = 0x9000, m.itype = 1, m.count = 4, m.base_vertex = 1;
    std::vector<uint8_t>& v = memory[0x1000] = std::vector<uint8_t>(6 * 28);
    const auto vertex = [&](int i, int set, int k, int weight, uint16_t joint) {
        v[(size_t)(i * 28 + (set ? 25 : 12) + k)] = (uint8_t)weight, std::memcpy(&v[(size_t)(i * 28 + (set ? 26 : 16) + 2 * k)], &joint, 2);
    };
    memory[0x9000] = {1, 0, 2, 0, 0xFF, 0xFF, 3, 0};   // (vertices 2 to 4)
    m.restart = 0xFFFF;
    vertex(0, 0, 0, 255, 90), vertex(5, 0, 0, 255, 91);   // (not drawn)
    vertex(2, 0, 3, 10, 12), vertex(3, 0, 1, 0, 77), vertex(3, 0, 2, 1, 20);
    NEED(bones_used(m, read) == 21);
    vertex(4, 1, 0, 9, 41);
    NEED(bones_used(m, read) == 42);
    m.count = 3, m.restart = ~0u;
    NEED(bones_used(m, read) == 0);   // (vertex 0xFFFF is past the stream)
    m.ibuf = 0;
    NEED(!m.valid() && bones_used(m, read) == 0);
    m.ibuf = 0x9000, m.count = 2;
    NEED(m.valid() && bones_used(m, read) == 21);

    // three vertices of a stream far apart: those alone are read, in pieces
    Model wide = m;
    const uint32_t far_off[3] = {0, 30000, 900000};
    wide.itype = 2, wide.count = 3, wide.base_vertex = 0, wide.ibuf = 0xA000, wide.vbuf = 0x10000000, wide.vsize = 900001 * 28;
    size_t most_read = 0, all_read = 0;
    const auto sparse = [&](uint64_t from, void* to, size_t n) {
        if (from == wide.ibuf) return void(std::memcpy(to, far_off, n));
        NEED(from >= wide.vbuf && from + n <= wide.vbuf + wide.vsize);
        most_read = std::max(most_read, n), all_read += n, std::memset(to, 0, n);
        for (const uint32_t i : {0u, 30000u, 900000u, 500000u}) {
            const uint64_t at = wide.vbuf + i * 28ull;
            const uint16_t joint = i == 500000 ? 99 : (uint16_t)(i / 30000 + 3);   // (500000 is not drawn)
            if (at >= from && at + 28 <= from + n) ((uint8_t*)to)[at - from + 12] = 255, std::memcpy((uint8_t*)to + (at - from) + 16, &joint, 2);
        }
    };
    NEED(bones_used(wide, sparse) == 34 && most_read <= 65536 && all_read <= 6 * 65536);
    NEED(bones_used(m, read) == 21);

    // each model's bones are read once, again when it was away or told nothing, and another reading of its bytes is another model
    int reads = 0;
    uint16_t joint_now = 4;
    const auto counted = [&](uint64_t from, void* to, size_t n) {
        if (from == m.ibuf) return void((reads++, read(from, to, n)));
        std::memset(to, 0, n);
        if (joint_now) std::memcpy((uint8_t*)to + 16, &joint_now, 2), std::memset((uint8_t*)to + 12, 255, 4);
    };
    m.count = 1;   // (one vertex)
    BonesKnown known;
    NEED(known.of(m, 100, counted) == 5 && known.of(m, 101, counted) == 5 && reads == 1);
    joint_now = 8;
    for (int64_t t = 102; t < 200; t++) NEED(known.of(m, t, counted) == 5);
    NEED(reads == 1 && known.of(m, 240, counted) == 9 && reads == 2);
    Model other_way = m;
    other_way.layout.pos += 4, joint_now = 0;
    NEED(known.of(other_way, 240, counted) == 0 && reads == 3);
    joint_now = 8;
    for (int64_t t = 241; t <= 270; t++) NEED(known.of(other_way, t, counted) == 0);
    NEED(reads == 3 && known.of(other_way, 271, counted) == 9 && reads == 4);
    for (const auto& change : std::vector<void (*)(Model&)>{[](Model& x) { x.stride += 4; }, [](Model& x) { x.itype ^= 1; }, [](Model& x) { x.layout.pos += 4; },
                                                            [](Model& x) { x.layout.weights[1]++; }, [](Model& x) { x.layout.formats ^= 1; }}) {
        Model x = m;
        change(x);
        NEED(!da::same_model(x.key(0), m.key(0)));
    }
    m.count = 2;

    // what a frame keeps: a model in one pose once (its depth draw and its colour draw), its copies each, and no more than its room
    const auto pose = [](float x, float turn, uint32_t n) {
        std::vector<float> f(pose_bytes(n) / 4);
        f[0] = x;
        for (uint32_t b = 0; b < n; b++) {
            float* const r = &f[4 + b * 12];
            r[0] = r[5] = std::cos(turn), r[1] = -std::sin(turn), r[4] = std::sin(turn), r[10] = 1, r[3] = (float)b * 0.125f;
        }
        return f;
    };
    const auto bytes = [](const std::vector<float>& f) { return (const uint8_t*)f.data(); };
    const int depth = 0, other = 0;
    Frame was, now;
    NEED(was.add(m, &depth, bytes(pose(0, 0, 3)), 3) && !was.add(m, &depth, bytes(pose(0, 0, 3)), 3));
    NEED(was.add(m, &depth, bytes(pose(5, 0, 3)), 3) && was.add(m, &other, bytes(pose(0, 0, 3)), 3) && was.actors.size() == 3);
    NEED((was.actors[0].key & 255) == 0 && (was.actors[1].key & 255) == 1 && da::same_model(was.actors[0].key, was.actors[1].key));
    NEED(close(was.actors[1].place[0], 5.125f) && !std::memcmp(was.pose(was.actors[1]), pose(5, 0, 3).data(), pose_bytes(3)));
    std::vector<float> dirty = pose(0, 0, 3);
    dirty[3] = 7;   // (the four bytes of nothing after an origin)
    NEED(!was.add(m, &depth, bytes(dirty), 3) && !was.add(m, &depth, bytes(dirty), 0) && !was.add(m, &depth, bytes(dirty), kMaxBones + 1));
    Frame turned;   // (at one origin, the bones alone apart: two things)
    NEED(turned.add(m, &depth, bytes(pose(0, 0, 3)), 3) && turned.add(m, &depth, bytes(pose(0, 0.5f, 3)), 3));
    Frame full;
    for (uint32_t i = 0; i < kMaxActors; i++) NEED(full.add(m, &depth, bytes(pose((float)i + 1, 0, 1)), 1));
    NEED(!full.add(m, &depth, bytes(pose(-1, 0, 1)), 1));
    Frame crowd;   // (the console's memory: a frame's poses stop at 1 MB, and the smaller that still fits is kept)
    int held = 0;
    for (int i = 0; i < 200; i++) held += crowd.add(m, &depth, bytes(pose((float)i + 1, 0, kMaxBones)), kMaxBones);
    NEED(held == (int)((1u << 20) / pose_bytes(kMaxBones)) && crowd.poses.size() <= 1u << 20 && crowd.poses.capacity() <= 1u << 20);
    NEED(crowd.add(m, &depth, bytes(pose(-1, 0, 1)), 1));

    // a present without an upscale: its draws are not the next one's; and another view's draws of an actor are not the scene's
    Frame gone;
    gone.begin(7), gone.add(m, &depth, bytes(pose(0, 0, 3)), 3), gone.begin(7), gone.add(m, &other, bytes(pose(1, 0, 3)), 3);
    NEED(gone.actors.size() == 2);
    gone.add(m, &depth, bytes(pose(5, 0, 2)), 2), gone.only(&depth);
    NEED(gone.actors.size() == 2 && gone.actors[1].nbones == 2 && !std::memcmp(gone.pose(gone.actors[1]), bytes(pose(5, 0, 2)), pose_bytes(2)));
    gone.begin(8);
    NEED(gone.actors.empty() && gone.poses.empty() && gone.at == 8);

    // two steps of the scene's depth format
    NEED(depth_step(NVN_FORMAT_DEPTH32F) == 0 && depth_step(NVN_FORMAT_DEPTH32F_STENCIL8) == 0 && depth_step(NVN_FORMAT_DEPTH16) == 2.0f / 65535);
    NEED(depth_step(NVN_FORMAT_DEPTH24) == 2.0f / 16777215 && depth_step(NVN_FORMAT_DEPTH24_STENCIL8) == 2.0f / 16777215);

    // which draw of the frame before each is: by place whatever the order, never another model's, nor one of other bones or too far off
    was.clear();
    Model rock = m;
    rock.base_vertex = 2;
    was.add(m, &depth, bytes(pose(0, 0, 3)), 3), was.add(m, &depth, bytes(pose(5, 0, 3)), 3), was.add(rock, &depth, bytes(pose(20, 0, 3)), 3);
    now.add(m, &depth, bytes(pose(5.1f, 0.1f, 3)), 3), now.add(m, &depth, bytes(pose(0.1f, 0.1f, 3)), 3), now.add(m, &depth, bytes(pose(20, 0, 3)), 3);
    now.add(rock, &depth, bytes(pose(20, 0, 2)), 2);
    NEED((pairs(now.actors, was.actors, reach(1 / 60.0)) == std::vector<int>{1, 0, -1, -1}));
    NEED((pairs(now.actors, {}, 1) == std::vector<int>{-1, -1, -1, -1}) && pairs({}, was.actors, 1).empty());
    NEED(close(reach(0), 1) && close(reach(1 / 40.0), 1.5f) && close(reach(9), 2));

    // the shader, on what constants() lays out: each kind of weights, against the sum
    float current[16], previous[16];
    for (int i = 0; i < 16; i++) current[i] = (float)((i * 7) % 5) * 0.25f + (i % 5 == 0), previous[i] = (float)((i * 3) % 7) * 0.125f + (i % 5 == 0);
    const uint32_t n = 6;
    const std::vector<float> here = pose(2, 0.3f, n), there = pose(3, -0.2f, n);
    std::vector<float> rows;
    constants(current, previous, bytes(here), bytes(there), n, &rows);
    NEED(rows.size() == (kHeadRows + 6 * n) * 4);
    std::memcpy((void*)c.row, rows.data(), rows.size() * 4);
    position = vec3(0.5f, -1, 2);
    const float p4[4] = {0.5f, -1, 2, 1};
    weights0 = vec4(0.4f, 0.1f, 0.2f, 0.1f), joints0 = {{5, 0, 3, 1}}, weights1 = vec4(0.2f, 0, 0, 1), joints1 = {{2, 0, 0, 1}};
    for (const uint32_t formats : {0u, da::kPair, da::kSingle, da::kSingle | da::kNoWeight, da::kSingle << 1, da::kPair << 1}) {
        pc = {n, formats >> 1 & (da::kSingle | da::kPair) && !(formats & (da::kSingle | da::kPair)) ? 2u : 1u, formats, kTolerance, {640, 360}, {0, 0}, 0};
        vertex_main();
        float clip[2][4]{};
        for (int when = 0; when < 2; when++) {
            const std::vector<float>& f = when ? there : here;
            float world[4] = {f[0], f[1], f[2], 1};
            for (int set = 0; set < (int)pc.sets; set++)
                for (uint32_t k = 0; k < influences(formats, set); k++) {
                    const float w = formats & da::kNoWeight << set ? 1 : set ? weights1[k] : weights0[k];
                    const float* const b = &f[4 + (set ? joints1[k] : joints0[k]) * 12];
                    for (int r = 0; r < 3; r++)
                        for (int q = 0; q < 4; q++) world[r] += w * b[r * 4 + q] * p4[q];
                }
            for (int r = 0; r < 4; r++)
                for (int q = 0; q < 4; q++) clip[when][r] += (when ? previous : current)[r * 4 + q] * world[q];
        }
        for (int r = 0; r < 4; r++) NEED(close(before[(uint)r], clip[1][r]));
        NEED(close(gl_Position[0], clip[0][0]) && close(gl_Position[1], clip[0][1]) && close(gl_Position[3], clip[0][3]));
        NEED(close(gl_Position[2], (clip[0][2] + clip[0][3]) / 2));
    }
    puts("ok: the skinned draws, their poses, their pairs and their motion");
}
""".replace("@SHADER@", SHADER.replace("clip.z", "clip[2]").replace("clip.w", "clip[3]"))

with tempfile.TemporaryDirectory() as d:
    for name, program in (("pipeline", PIPELINE), ("actors", PROGRAM)):
        src, exe = Path(d) / f"{name}.cpp", Path(d) / name
        src.write_text(program, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-I", str(ROOT), str(src), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print((r.stdout + r.stderr).strip(), end="")
        if r.returncode:
            raise SystemExit(r.returncode)
print()

"""Direct3D 12: what the mods' world layer (gfx.world: lines, boxes, circles, billboards, texts and models in the 3D scene) decides
without the GPU (gpu/d3d12/d3d_world_plan.h): which images and meshes are kept under its most (48 MB on a console, whose game and
renderer share 5 GB), how many quads a frame draws, how an upload is spread over frames, the shaders' push block, and the stages'
link; and that the gameplay upscale draws it, whichever upscaler runs. Lists, quads and shaders are the Vulkan back end's
(tests/test_gfx_world.py). What it draws is checked by xbox/app/test/test_renderer.cpp. No GPU, driver or game file:

python -I -B tests/test_d3d12_world.py
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MAIN = r'''
#include <cstdio>
#include "gpu/d3d12/d3d_world_plan.h"
using namespace d3d::world_plan;
static int failures = 0;
static void check(bool ok, int line, const char* what) {
    if (!ok) printf("line %d: %s\n", line, what), failures++;
}
#define CHECK(...) check((__VA_ARGS__), __LINE__, #__VA_ARGS__)

static const uint8_t texels[4]{};
static GameWorldDraw image(uint64_t id, uint32_t w, uint32_t h) {
    GameWorldDraw d{};
    d.shape = GAME_WORLD_BILLBOARD, d.size = 1, d.image = texels, d.image_w = w, d.image_h = h, d.image_id = id;
    return d;
}
static GameWorldDraw line() {
    GameWorldDraw d{};
    d.shape = GAME_WORLD_LINE;
    return d;
}

int main() {
    constexpr uint64_t MB = 1ull << 20;
    const auto always = [](uint64_t, bool, uint64_t) { return true; };
    CHECK(kept_most(true) == 48 * MB && kept_most(false) == 1024 * MB);
    CHECK(quads_most(true) * sizeof(world_layer::Quad) <= 2 * MB && quads_most(false) == (size_t)MKWVK_WORLD_ITEMS);
    CHECK(parts_most(true) * sizeof(ModelDraw) <= MB && frame_bytes(true) <= 8 * MB);
    CHECK(image_bytes(1, 1) == 65536 && image_bytes(1024, 1024) == 4 * MB);

    // everything fits: the game side's own list, not a copy
    Kept k;
    GameWorldDraw draws[6] = {line(), image(1, 1024, 1024), image(2, 2048, 2048), image(1, 1024, 1024), image(3, 1024, 1024), line()};
    GameWorldList g{7, 6, draws};
    keep(&g, nullptr, 48 * MB, always, k);
    CHECK(k.draws.draws == draws && k.draws.count == 6 && k.draws.generation == 7 && !k.models.count && k.bytes == 24 * MB && !k.images_left);
    // one that has no room is left out, with each place it stands at; smaller ones after it and the shapes stay, an image counts once
    draws[5] = image(2, 2048, 2048);
    keep(&g, nullptr, 8 * MB, always, k);
    CHECK(k.draws.count == 4 && k.bytes == 8 * MB && k.images_left == 1 && k.draws.draws != draws);
    CHECK(k.draws.draws[0].shape == GAME_WORLD_LINE && k.draws.draws[1].image_id == 1 && k.draws.draws[2].image_id == 1 && k.draws.draws[3].image_id == 3);
    // a text or an unnamed image takes nothing; a side past Direct3D's is left out; no memory now is a refusal, asked once an image
    GameWorldDraw odd[4] = {image(4, 1024, 1024), image(0, 1024, 1024), image(5, 20000, 1), image(4, 1024, 1024)};
    odd[1].text = "a";
    const GameWorldList o{8, 4, odd};
    int asked = 0;
    keep(&o, nullptr, 48 * MB, [&](uint64_t id, bool mesh, uint64_t bytes) { return asked++, CHECK(id == 4 && !mesh && bytes == 4 * MB), false; }, k);
    CHECK(asked == 1 && k.draws.count == 1 && k.draws.draws[0].text && k.images_left == 2 && !k.bytes);
    keep(nullptr, nullptr, 48 * MB, always, k);
    CHECK(!k.draws.count && !k.models.count && !k.bytes);
    const GameWorldList broken{9, 4, nullptr};
    keep(&broken, nullptr, 48 * MB, always, k);
    CHECK(!k.draws.count);

    // the meshes get what the images leave
    GameModelTexture t{2048, 2048, texels};
    GameModelMesh small{}, large{}, bad{};
    small.id = 1, small.vertex_count = 1000, small.index_count = 3000;
    large.id = 2, large.vertex_count = 1000, large.index_count = 3000, large.texture_count = 1, large.textures = &t;
    bad.id = 3, bad.texture_count = 1;
    CHECK(mesh_bytes(small) == 65536 && mesh_bytes(large) == 65536 + 16 * MB && mesh_bytes(bad) == 0);
    small.vertex_count = 100000;
    CHECK(mesh_bytes(small) == 100000 * 32 + 3000 * 4);
    GameWorldModel placed[4]{};
    placed[0].mesh = &large, placed[1].mesh = &small, placed[2].mesh = &large, placed[3].mesh = &small;
    const GameWorldModelList models{7, 4, placed};
    keep(&g, &models, 48 * MB, always, k);
    CHECK(k.models.models == placed && k.models.count == 4 && k.bytes == 24 * MB + mesh_bytes(small) + mesh_bytes(large));
    keep(&g, &models, 30 * MB, always, k);
    CHECK(k.draws.count == 6 && k.models.count == 2 && k.models.models[0].mesh == &small && k.models.models[1].mesh == &small && k.meshes_left == 1);

    // the quads a frame draws
    std::vector<world_layer::Quad> quads(10);
    std::vector<world_layer::Group> groups{{0, 0, 4}, {1, 4, 4}, {2, 8, 2}};
    CHECK(!cut(quads, groups, 10) && groups.size() == 3);
    CHECK(cut(quads, groups, 6) == 4 && quads.size() == 6 && groups.size() == 2 && groups[1].count == 2 && groups[0].count == 4);
    CHECK(cut(quads, groups, 4) == 2 && groups.size() == 1 && groups[0].count == 4);

    // an upload of 16 MB over frames of 8: whole rows, at most a band at once, all of them in the end and none twice
    const uint64_t row = 8192, all = 2048;
    uint64_t done = 0;
    int frames = 0;
    for (; done < all && frames < 10; frames++) {
        uint64_t budget = frame_bytes(true);
        while (const uint64_t n = next_rows(done, all, row, budget)) CHECK(n * row <= kBandBytes), done += n, budget -= n * row;
    }
    CHECK(done == all && frames == 2);
    CHECK(!next_rows(0, 10, 4096, 4095) && next_rows(8, 10, 4096, MB) == 2 && !next_rows(0, 10, 0, MB));

    // the push block, where gpu/vk/shaders/world.vert's P has each
    float vp[16], proj[16]{}, p[kPushFloats];
    for (int i = 0; i < 16; i++) vp[i] = (float)(100 + i);
    proj[0] = 0.5f, proj[5] = 1, proj[10] = -1.25f, proj[11] = -3, proj[14] = -1;
    const float jitter[2] = {0.25f, -0.5f};
    const world_depth::Model depth = world_depth::model_of(proj);
    CHECK(depth.ok);
    push_block(p, vp, proj, jitter, depth, 1280, 720, 640, 360);
    CHECK(!std::memcmp(p, vp, 64) && p[16] == 0.25f && p[17] == -0.5f && p[18] == 1280 && p[19] == 720 && p[20] == 0.5f && p[21] == 1);
    CHECK(p[22] == 1.125f && p[23] == -1.5f && p[24] == 640 && p[25] == 360 && p[26] == 720 / 1080.0f && p[27] == 0);

    // a model's part as model.vert's D has it
    world_models::Instance in;
    for (int i = 0; i < 12; i++) in.transform[i] = (float)i;
    in.color = 0x11223344, in.occlude = 1, in.far_m = 50, in.fade_m = 5;
    world_models::Part part;
    part.color[1] = 0.5f, part.alpha = GAME_MODEL_MASK, part.cutoff = 0.25f;
    const ModelDraw d = model_draw(in, part, true);
    CHECK(d.r[11] == 11 && d.base[1] == 0.5f && d.d[0] == 50 && d.d[1] == 5 && d.d[2] == 0.25f && d.e[0] == 0x11223344 && d.e[1] == (1u | 1u << 2 | 16u));
    CHECK(model_draw(in, part, false).e[1] == (1u | 1u << 2));

    // the stages: what the fragment one reads comes from the vertex one in the same register, but for the side a face is seen from
    using L = d3d::fx_plan::Linked;
    const std::vector<L> out{{"TEXCOORD", 0, 0}, {"TEXCOORD", 1, 1}};
    CHECK(stages_link(out, {{"TEXCOORD", 1, 1}, {"SV_IsFrontFace", 0, 5}}));
    CHECK(!stages_link(out, {{"TEXCOORD", 1, 2}}) && !stages_link(out, {{"TEXCOORD", 2, 1}}) && !stages_link(out, {}));
    printf(failures ? "FAILED\n" : "ok\n");
    return failures != 0;
}
'''


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


failures = 0


def need(ok, what):
    global failures
    if not ok:
        print("FAILED:", what)
        failures += 1


draw, world, temporal, present = (read("gpu/d3d12/" + f) for f in ("d3d_draw.cpp", "d3d_world.cpp", "d3d_temporal.cpp", "d3d_present.cpp"))
stub = block(draw, "bool upscale_stub(const State& s) {")
# (Vulkan's order, vk_draw.cpp finish_upscale_picture: the world, then the Sharpness row; on each of the three ways out)
after = re.findall(r"world_draw\(out\.t, out_view, scene, (true|false)\)[;,]\s*sharpen_upscale\(out\.t, out_view\)", stub)
need(after == ["true", "false", "false"], "the layer is not drawn before the sharpening on each way out of the gameplay upscale: %s" % after)
need(stub.count("sharpen_upscale(") == len(after), "a way out of the gameplay upscale does not draw the layer")
need(0 < stub.find("temporal_world_scene(in.t, out.t)") < stub.find("temporal_upscale(s.prog"), "the scene is asked for after XeSS or FSR took it")
need(len(re.findall(r"if \(\(temporal_on \|\| world_on[^\n]*\n\s*temporal_note_scene\(", draw)) == 2, "a scene's draws are not noted for the layer alone")
need(present.find("effects_present(world_drawn);") < present.find("world_present();"), "the list is not asked for at a present")
need('env_int("RX_VK_WORLD", 1) == 0' in world and "kill_switch()) return;" in block(world, "void world_present() {"), "RX_VK_WORLD=0 does not turn it off")
need("memory_room(" in block(world, "bool upload(Layer& s, Tex& t"), "a texture is made without asking for its memory")
need("memory_room(" in block(world, "bool upload(Layer& s, Mesh& g"), "a mesh is made without asking for its memory")
need("memory_room(" in block(world, "bool make_depth("), "the models' depth is made without asking for its memory")
# (the camera and depth are the frame's own: taken by the frame that draws the layer, and by no later one)
scene = block(temporal, "WorldScene temporal_world_scene(")
need("k.layered != now" in scene and "target_live(" in scene, "the layer may be drawn with an earlier frame's camera or a depth that is gone")

with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(MAIN, encoding="utf-8")
    cxx = os.environ.get("CXX") or next((c for c in ("g++", "clang++") if shutil.which(c)), None)
    if not cxx:
        sys.exit("no C++ compiler (g++ or clang++)")
    subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-I", str(ROOT), str(src), "-o", str(exe)], check=True)
    failures += subprocess.run([str(exe)]).returncode
sys.exit(bool(failures))

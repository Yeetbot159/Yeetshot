"""Direct3D 12: what the mods' output and screen effects decide without the GPU (gpu/d3d12/d3d_effects_plan.h): an effect's stop for its GPU
time, its state as its mod is told it, the register each input of a pass is read from, the params the renderer writes, the most memory
its images take (48 MB on a console, whose game and renderer share 5 GB), and the vertex stage each shader links with. Its rules are
the Vulkan back end's, and the present asks for them (gpu/d3d12/d3d_present.cpp, d3d_api.cpp). No GPU, driver or game file:

python -I -B tests/test_d3d12_effects.py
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
#include <cassert>
#include <cstdio>
#include "gpu/d3d12/d3d_effects_plan.h"
#include "gpu/vk/shaders/fx_load_comp_spv.h"
#include "gpu/vk/shaders/fx_store_comp_spv.h"
using namespace d3d::fx_plan;

static GameOutStep step(uint32_t size, float v, uint32_t format) {
    GameOutStep o{};
    o.size = size, o.format = format, o.ninputs = 1, o.scale = 1.0f;
    if (size == GAME_OUT_SIZE_SCALE) o.scale = v;
    if (size == GAME_OUT_SIZE_LINES) o.lines = (uint32_t)v, o.max_scale = 0.5f;
    return o;
}
static void put(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    if (b.size() < at + 4) b.resize(at + 4);
    std::memcpy(&b[at], &v, 4);
}
// a DXIL container of two parts, the second a signature of these
static std::vector<uint8_t> container(const char part[5], const std::vector<Linked>& e) {
    std::vector<uint8_t> b(40);
    std::memcpy(&b[0], "DXBC", 4);
    put(b, 28, 2), put(b, 32, 40), put(b, 36, 56);
    b.resize(56), std::memcpy(&b[40], "SFI0", 4), put(b, 44, 8);
    b.resize(64), std::memcpy(&b[56], part, 4);
    const size_t body = 64;
    put(b, body, (uint32_t)e.size()), put(b, body + 4, 8);
    const size_t names = 8 + 32 * e.size();
    b.resize(body + names);
    for (size_t i = 0; i < e.size(); i++) {
        put(b, body + 8 + 32 * i + 4, (uint32_t)(b.size() - body));
        put(b, body + 8 + 32 * i + 8, e[i].index), put(b, body + 8 + 32 * i + 20, e[i].reg);
        b.insert(b.end(), e[i].name.begin(), e[i].name.end()), b.push_back(0);
    }
    put(b, 60, (uint32_t)(b.size() - body));
    return b;
}

int main() {
    // the budget: no stop before 8 samples, then by the average; one slow frame stops nothing, three in a row do
    Time t;
    for (int i = 0; i < 7; i++) assert(!measured(t, 3000, 2000));
    assert(measured(t, 3000, 2000));
    t = {};
    for (int i = 0; i < 100; i++) assert(!measured(t, 1900, 2000));
    t = {};
    for (int i = 0; i < 20; i++) measured(t, 100, 2000);
    assert(!measured(t, 17000, 2000) && !measured(t, 100, 2000));
    t = {};
    assert(!measured(t, 17000, 2000) && !measured(t, 17000, 2000) && measured(t, 17000, 2000));
    t = {};
    for (int k = 0; k < 4; k++) {   // (a slow frame now and then)
        for (int i = 0; i < 60; i++) assert(!measured(t, 100, 2000));
        assert(!measured(t, 17000, 2000));
    }
    assert(budget_exempt("system/crt") && !budget_exempt("systematic") && !budget_exempt("") && !budget_exempt(nullptr));
    // when it is drawn, and what its mod is told
    assert(drawn_now(GAME_OUT_ALWAYS, true) && drawn_now(GAME_OUT_ALWAYS, false));
    assert(drawn_now(GAME_OUT_WORLD, true) && !drawn_now(GAME_OUT_WORLD, false));
    assert(!drawn_now(GAME_OUT_NO_WORLD, true) && drawn_now(GAME_OUT_NO_WORLD, false));
    assert(state_of(false, false, false, true, 97, 100) == MKWVK_FX_RUNNING);
    assert(state_of(false, false, false, true, 96, 100) == MKWVK_FX_WAITING);
    assert(state_of(false, false, false, true, 0, 2) == MKWVK_FX_WAITING && state_of(false, false, false, false, 99, 100) == MKWVK_FX_WAITING);
    assert(state_of(true, true, true, true, 99, 100) == MKWVK_FX_STOPPED && state_of(false, true, true, true, 99, 100) == MKWVK_FX_WAITING);
    assert(state_of(false, false, true, true, 99, 100) == MKWVK_FX_UNSUPPORTED);
    // a screen effect: drawn before the upscale or after it, one pass over the picture; two images of its size on each side, however many
    // effects there are
    for (const int point : {MKWVK_FX_BEFORE_UPSCALE, MKWVK_FX_AFTER_UPSCALE, MKWVK_FX_BEFORE_HUD}) assert(!point_why(point, false));
    assert(point_why(MKWVK_FX_AFTER_DRAW, false) && point_why(MKWVK_FX_OUTPUT, false) && point_why(MKWVK_FX_BEFORE_UPSCALE, true));
    const GameOutStep one = screen_step();
    assert(one.ninputs == 1 && source_of(one.inputs[0], 0) == -1 && !one.nfills && !images_bytes({one}, 1280, 720));
    assert(screen_bytes(1280, 720) == 2 * 1280 * 720 * 4 && screen_bytes(2560, 1440) < images_most(true) && screen_bytes(3840, 2160) > images_most(true));

    // the shaders of the picture before the upscale: each has one constant, off, and nothing else of it changes as it is turned on
    for (const auto& [words, n] : {std::pair{FX_LOAD_COMP_SPV, std::size(FX_LOAD_COMP_SPV)}, std::pair{FX_STORE_COMP_SPV, std::size(FX_STORE_COMP_SPV)}}) {
        const std::vector<uint32_t> on = constant_on(words, n);
        size_t changed = 0;
        assert(on.size() == n);
        for (size_t k = 0; k < n; k++)
            if (on[k] != words[k]) assert((words[k] & 0xFFFF) == 49 && (on[k] & 0xFFFF) == 48 && words[k] >> 16 == on[k] >> 16), changed++;
        assert(changed == 1);
    }
    // the inputs
    assert(register_of(1, 0) == 0 && register_of(0b1011, 1) == 1 && register_of(0b1011, 3) == 2 && register_of(0b1000, 3) == 0);
    assert(source_of({GAME_OUT_FROM_PREVIOUS, 0, 0, 0}, 0) == -1 && source_of({GAME_OUT_FROM_PREVIOUS, 0, 0, 0}, 3) == 2);
    assert(source_of({GAME_OUT_FROM_PICTURE, 0, 0, 0}, 3) == -1 && source_of({GAME_OUT_FROM_STEP, 1, 0, 0}, 3) == 1);
    // the params the renderer writes; the mod's own stay, and none is written past the block
    GameOutStep o = step(GAME_OUT_SIZE_OUTPUT, 0, GAME_OUT_RGBA8);
    const GameOutFill fills[] = {{GAME_FILL_SOURCE_SIZE, 0}, {GAME_FILL_OUTPUT_SIZE, 16}, {GAME_FILL_FINAL_VIEWPORT_SIZE, 32}, {GAME_FILL_HDR, 48},
                                 {GAME_FILL_PAPER_WHITE, 52}, {GAME_FILL_PEAK_NITS, 56}, {GAME_FILL_WORLD_DRAWN, 60}, {GAME_FILL_OUTPUT_SIZE, 120}};
    for (const GameOutFill& f : fills) o.fills[o.nfills++] = f;
    alignas(4) uint8_t raw[MKWVK_FX_PARAM_BYTES + 16];
    std::memset(raw, 0x5A, sizeof raw);
    fill(raw, o, {400, 200}, {1000, 500}, {2000, 1000}, true);
    float v[16];
    std::memcpy(v, raw, sizeof v);
    const float want[16] = {400, 200, 1 / 400.0f, 1 / 200.0f, 1000, 500, 1 / 1000.0f, 1 / 500.0f, 2000, 1000, 1 / 2000.0f, 1 / 1000.0f, 0, 80, 80, 1};
    for (int i = 0; i < 16; i++) assert(v[i] == want[i]);
    for (size_t i = 64; i < sizeof raw; i++) assert(raw[i] == 0x5A);
    fill(raw, o, {0, 0}, {0, 0}, {0, 0}, false);
    std::memcpy(v, raw, sizeof v);
    assert(v[2] == 1.0f && v[15] == 0.0f);   // (no division by none)
    assert(split_at(-1.0f, 1280) == 0 && split_at(0.0f, 1280) == 0 && split_at(0.5f, 1280) == 640 && split_at(1.0f, 1280) == 1280);
    // the images: the last pass has none; the largest a player's own rows ask for fit a console at 4K, a mod's largest do not
    const GameOutStep last = step(GAME_OUT_SIZE_OUTPUT, 0, GAME_OUT_RGBA16F);
    assert(images_bytes({last}, 3840, 2160) == 0);
    assert(images_bytes({step(GAME_OUT_SIZE_LINES, 240, GAME_OUT_RGBA8), last}, 1280, 720) == 427 * 240 * 4);
    assert(images_bytes({step(GAME_OUT_SIZE_SCALE, 2, GAME_OUT_RGBA16F), step(GAME_OUT_SIZE_SCALE, 0.5f, GAME_OUT_RGBA32F), last}, 1000, 500) ==
           2000ull * 1000 * 8 + 500 * 250 * 16);
    assert(images_most(true) == 48ull << 20 && images_most(false) == 512ull << 20);
    assert(images_bytes({step(GAME_OUT_SIZE_LINES, 720, GAME_OUT_RGBA8), last}, 3840, 2160) + 3840ull * 2160 * 4 < images_most(true));
    assert(images_bytes({step(GAME_OUT_SIZE_SCALE, 4, GAME_OUT_RGBA32F), last}, 1280, 720) > images_most(true));
    assert(sides_fit({step(GAME_OUT_SIZE_SCALE, 4, GAME_OUT_RGBA8), last}, 3840, 2160) && !sides_fit({step(GAME_OUT_SIZE_SCALE, 4, GAME_OUT_RGBA8), last}, 5120, 1440));
    // the stages' link
    const std::vector<Linked> with = {{"SV_Position", 0, 1}, {"TEXCOORD", 0, 0}}, without = {{"SV_Position", 0, 0}};
    const std::vector<Linked> read = signature(container("OSG1", with), "OSG1");
    assert(read.size() == 2 && read[1].name == "TEXCOORD" && read[1].reg == 0 && read[0].reg == 1);
    assert(signature(container("OSG1", with), "ISG1").empty() && signature({}, "ISG1").empty());
    std::vector<uint8_t> cut_ = container("OSG1", with);
    for (size_t n = cut_.size(); n--;) cut_.resize(n), (void)signature(cut_, "OSG1");   // (a container cut short anywhere: read no further)
    assert(links(with, {{"TEXCOORD", 0, 0}}) && !links(without, {{"TEXCOORD", 0, 0}}) && !links(with, {{"TEXCOORD", 0, 1}}) && links(without, {}));
    assert(!links(with, {{"SV_Position", 0, 0}}) && links(without, {{"SV_Position", 0, 0}}));
    assert(cut("abc", 8) == 3 && cut("ab\xC3\xA9", 3) == 2 && cut("ab\xC3\xA9", 4) == 4);
    puts("ok");
}
'''


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


cxx = shutil.which(os.environ.get("CXX", "")) or shutil.which("g++") or shutil.which("clang++")
need(cxx, "no C++ compiler")
with tempfile.TemporaryDirectory() as d:
    (Path(d) / "t.cpp").write_text(MAIN, encoding="utf-8")
    exe = Path(d) / "t.exe"
    subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-O1", "-I", str(ROOT), "-I", str(ROOT / "gpu/render"), str(Path(d) / "t.cpp"), "-o", str(exe)],
                   check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    need(r.returncode == 0 and r.stdout.strip() == "ok", "the effects' plan: " + (r.stderr.strip() or r.stdout))

read = lambda f: (ROOT / f).read_text(encoding="utf-8")   # noqa: E731
# the numbers are the Vulkan back end's
vk, plan = read("gpu/vk/vk_effects.cpp"), read("gpu/d3d12/d3d_effects_plan.h")
for name in ("kSamples", "kSpikes"):
    theirs, here = (re.search(r"\b%s = (\d+)" % name, x) for x in (vk, plan))
    need(theirs and here and theirs[1] == here[1], f"{name} is not the Vulkan back end's")
# the present: the list read before the picture is, the effects in the copy's place, the made frame's too, and the menu over them
present = block(read("gpu/d3d12/d3d_present.cpp"), "void present(const nvn_tex* t, const int crop[4]) {")
at = [present.find(x) for x in ("effects_present(world_drawn)", "effects_draw(", "target_state(src, D3D12_RESOURCE_STATE_COPY_SOURCE)", "menu_frame(")]
need(-1 not in at and at == sorted(at), "the present does not draw the output effects in the copy's place, under the menu")
# a screenshot then is of what they drew, without the overlays
need("after = shots_take(src, r, number, in)" in block(present, "const auto drew_effects = [&](ID3D12Resource* in) {") and
     at[1] < present.find("drew_effects(buffers[i].get())") < at[3], "a screenshot is not taken between the output effects and the menu")
# (in HDR10: of the picture under its pass)
hdr = block(read("gpu/d3d12/d3d_hdr.cpp"), "bool hdr_draw(")
need(-1 < hdr.find("effects_draw(") < hdr.find("effects_drew(under.im.res.get())") < hdr.find("builtin_dispatch("),
     "in HDR10 a screenshot is not taken between the output effects and the HDR pass")
need("effects_draw(" in block(read("gpu/d3d12/d3d_present.cpp"), "bool present_between("), "a made frame is shown without the output effects")
# with the console's memory full, neither Mesa nor the driver's compiler is asked: both write to the null a refused allocation gives them
effects = read("gpu/d3d12/d3d_effects.cpp")
made = block(effects, "ID3D12PipelineState* pipeline(Fx& s, FxPass& p, DXGI_FORMAT format) {")
need(0 < made.find("if (!memory_there(pipeline_bytes(p.dxil.size()), 2000)) return nullptr;") < made.find("CreateGraphicsPipelineState("),
     "an effect's pipeline is made with no memory left")
need(effects.count("CreateGraphicsPipelineState(&") == 1, "another pipeline is made, past the guard")
made = block(effects, "bool translate(Fx& s, const uint32_t* words, size_t n, uint32_t declared, FxPass& p, std::string& why) {")
need(0 < made.find("const MayRunOut ") < made.find("builtin_stage(") < made.find("catch (const std::bad_alloc&)"), "an effect is translated with no memory left")
# the screen effects: after the Sharpness row on each way out of the gameplay upscale, and before frame generation takes the picture
draw = block(read("gpu/d3d12/d3d_draw.cpp"), "bool upscale_stub(const State& s) {")
ways = re.findall(r"sharpen_upscale\(out\.t, out_view\)[;,]\s*picture_watch_scene\(in\.t, out\.t\)[;,]\s*effects_screen\(out\.t, out_view, (true|false)\);", draw)
need(ways == ["true", "false", "false"] and draw.count("sharpen_upscale(") == 3, "a way out of the gameplay upscale has no screen effects after the sharpening: %s" % ways)
need(not re.search(r"framegen_scene\(out\.t\);(?=[^}]*effects_screen)", draw), "frame generation takes the picture before the screen effects are on it")
screen = block(effects, "void effects_screen(const nvn_tex& out, const nvn_view* view, bool kept) {")
need(screen.find("screen_on.load(") < screen.find("lock_guard"), "a frame with no screen effect takes the effects' lock")
need("for (const int point : {MKWVK_FX_AFTER_UPSCALE, MKWVK_FX_BEFORE_HUD})" in screen, "beforeHud's effects do not come after afterUpscale's")
# those before it: in the input of whichever upscaler runs, so before the first of them reads it, and never over themselves
first = draw.find("if (gameplay) effects_scene(in.t, in_view);")
need(0 < first < min(draw.find(x) for x in ("temporal_upscale(", "easu_upscale(", "stub_program(")), "an upscaler reads the scene before its effects are in it")
scene = block(effects, "void effects_scene(const nvn_tex& in, const nvn_view* view) {")
need(scene.find("scene_on.load(") < scene.find("lock_guard") < scene.find("s.scene_in->writes == s.scene_writes") < scene.find("screen(s, s.scene,"),
     "the effects before the upscale are drawn over a picture that has them, or take the lock with none on")
# (kept finite, as Vulkan's: what a mod's shader divides by 0 does not stay in the game's picture)
need("FX_STORE_COMP_SPV" in block(effects, "const char* screen(Fx& s,"), "the picture goes back without the pass that keeps it finite")
# a console's players have them off with one switch, as on Vulkan
need('env_int("RX_VK_FX", 1) == 0' in read("gpu/d3d12/d3d_effects.cpp"), "RX_VK_FX=0 does not turn them off")
print("PASS: the mods' effects on Direct3D 12 are judged, filled and kept small as the Vulkan back end's")

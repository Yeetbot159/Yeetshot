"""The images a picture's light is multiplied by read as all of the light where they are not there, not as none (gpu/d3d12/d3d_light_whole.h,
d3d_texture.cpp texture_srv). With the memory full a Series S's log had the game's ambient occlusion (R8, 640x360 and 320x180) "not bound:
no render target of it". Nothing bound reads 0: no ambient light at all, every shade black, and the game, which measures a dark picture,
brightened the rest to white (issue 83). The mask that holds it beside the sun's shadows is cleared to ones and drawn with MIN: made only after its
clear it began as zeros, and the whole scene was black but for what glows:
- an R8 storage image in the screen's shape there was no room for, or whose dispatch was left out, is whole until one is made or written there;
- a colour target of 8 bits a channel there was no room for is whole once the game cleared it to ones, and not any more once to anything else;
- any texel of it is 1, not the first alone: what stands in for it is as large as it (ones_size), as a fetch past the edge reads 0, and its view says
  1 in every channel (light_map);
- one made there later begins with ones; any other begins with zeros, as before; another image at the address is not meant;
- these images find room where larger ones do not (d3d_pressure.h pressure_room_mb);
- RX_D3D12_LIGHT_WHOLE=0 has the reads of 0 back.
No GPU, driver or game file:

python -I -B tests/test_d3d12_light_whole.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

CPP = r"""
#include "d3d_light_whole.h"
#include "d3d_pressure.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
using namespace d3d;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
int main() {
    constexpr int R8 = 1, RGBA8 = 0x25;
    const LightImage ao{0x10000501a00, R8, 640, 360}, half{0x10000551e00, R8, 320, 180}, mask{0x5000, RGBA8, 1280, 720};
    CHECK(light_factor(ao) && light_factor(half) && light_factor({1, R8, 427, 240}));
    CHECK(!light_factor({1, R8, 512, 512}) && !light_factor({1, R8, 64, 36}) && !light_factor(mask));   // (a font's letters, a small one)
    LightWhole w;
    uint32_t gen = 7;
    CHECK(!w.holds(ao, &gen) && !w.holds(mask, &gen) && gen == 7);
    CHECK(w.lost(ao, 5) && w.holds(ao, &gen) && gen == 5);
    CHECK(!w.lost(ao, 9) && w.holds(ao, &gen) && gen == 9);          // (each picture: news once)
    CHECK(!w.holds({ao.gpu, RGBA8, 640, 360}, &gen) && !w.holds({ao.gpu, R8, 320, 180}, &gen));
    w.made(ao.gpu);
    CHECK(!w.holds(ao, &gen));
    const float ones[4] = {1, 1, 1, 1}, none[4] = {0, 0, 0, 0}, red[4] = {1, 0, 0, 1};
    CHECK(w.cleared(mask, ones, 3) && w.holds(mask, &gen) && gen == 3);
    CHECK(!w.cleared(mask, ones, 4) && w.cleared(mask, none, 5) && !w.holds(mask, &gen));
    CHECK(!w.cleared(mask, red, 6) && !w.holds(mask, &gen));
    CHECK(!w.cleared({0, RGBA8, 1280, 720}, ones, 6));                // (no target there)
    for (uint64_t i = 0; i < 100000; i++) w.lost({0x100000 + i, R8, 640, 360}, 1);   // (bounded)
    CHECK(w.size() <= 4096);
    // (the logs': 5,005 to 5,051 MB in use of 5,024, a pipeline being made or not; the screen's own take 4.0 MB, the occlusion 0.3)
    for (int making : {0, 1})
        for (uint64_t bytes : {4ull << 20, 640 * 360ull}) {
            const uint64_t room = pressure_room_mb(5024, making, true, bytes);
            CHECK(room >= 5051 + 4 && room < 5024 + kPastLimitMb / 2);
        }
    // (its view says 1 by itself, whatever texel is fetched: D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING, 0 to 3 a channel, 4 reads 0, 5 reads 1)
    const auto map = [](uint32_t r, uint32_t g, uint32_t b, uint32_t alpha) { return r | g << 3 | b << 6 | alpha << 9 | 1u << 12; };
    CHECK(light_map(false, map(0, 1, 2, 3)) == map(5, 5, 5, 5) && light_map(false, map(1, 0, 4, 5)) == map(5, 5, 4, 5));
    CHECK(light_map(true, map(0, 1, 2, 3)) == map(5, 1, 2, 5) && light_map(true, map(0, 0, 0, 5)) == map(5, 5, 5, 5));
    for (const LightImage& i : {ao, half, mask}) CHECK((ones_size(i.width, i.height, false) == OnesSize{i.width, i.height, false}));
    CHECK((ones_size(1280, 720, true) == OnesSize{1280, 720, true}) && ones_size(1280, 720, true) != ones_size(1280, 720, false));
    CHECK(ones_size(4096, 4096, true) == OnesSize{} && ones_size(0, 720, true) == OnesSize{} && ones_size(1u << 31, 1u << 31, false) == OnesSize{});
    CHECK(pressure_room_mb(5024, 1, true, 16 << 20) == 4976);         // (a large one leaves the compiler its room)
    std::puts("ok");
}
"""
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t"
    src.write_text(CPP, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/d3d12"), str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    if r.stdout.strip() != "ok":
        sys.exit(r.stdout or "failed")

texture, replay, draw = ((ROOT / "gpu/d3d12" / f).read_text(encoding="utf-8") for f in ("d3d_texture.cpp", "d3d_replay.cpp", "d3d_draw.cpp"))


def order(text, what, *parts):
    at = -1
    for part in parts:
        at = text.find(part, at + 1)
        if at < 0:
            sys.exit(f"{what}: no {part!r} after the one before it")


srv = block(texture, "bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,")
order(srv, "texture_srv", "light_whole_srv(t, vf, map, dim, at)", 'refused("render targets of another shape or format there"',
      "light_whole_srv(t, vf, map, dim, at)", "tex_make(")
order(block(texture, "bool light_whole_srv("), "light_whole_srv", 'env_int("RX_D3D12_LIGHT_WHOLE", 1)', "light_whole.holds(", "storage_written_since(", "ones_srv(t, false, light_map(")
order(block(texture, "bool ones_srv("), "ones_srv", "ones_size(t->d.width, t->d.height, compared)", "view(own)", "view(OnesSize{})")
order(block(texture, "Target* target_for(const nvn_tex* t) {"), "target_for", "light_begins(t)", "ClearRenderTargetView(x->view", "light_whole.made(t->gpu)")
order(block(texture, "bool texture_uav("), "texture_uav", 'why = "no render target of it"', "light_unmade(t)")
order(block(replay, "void clear_color(Queue& q, const nvn_p_clear_color& c) {"), "clear_color", "light_cleared(q.unmade[c.index], c.rgba)")
order(block(draw, "struct LeftOut {"), "LeftOut", "args_unwritten(s, *p)", "light_left_out(s, *p)")
print("the light's images read as whole where they are not there, and find room first")

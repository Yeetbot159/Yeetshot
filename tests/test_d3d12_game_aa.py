"""Direct3D 12: the menu's Anti-aliasing row (game/mods/graphics, game_aa) works, as on Vulkan (tests/test_dlss_game_aa.py). Off
leaves the game's own anti-aliasing out: its weights dispatch does not run and its image is cleared in its place, so the pass after
it blends nothing. Its other two programs always run, and so does the weights dispatch when its image is not the one expected.
Compiles d3d_draw.cpp's own function with stand-ins; no GPU, driver or game file:

python -I -B tests/test_d3d12_game_aa.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
CUT = "static bool game_aa_left_out(const State& s, const Program& p) {"

FIXTURE = r'''
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
enum { NVN_FORMAT_RGBA8 = 37 };
enum D3D12_RESOURCE_STATES { D3D12_RESOURCE_STATE_RENDER_TARGET = 4 };
struct ImageDescriptor {};
struct Stage { struct { std::vector<ImageDescriptor> image_descriptors{ImageDescriptor{}}; } info; };
struct Program { uint64_t key = 0; std::vector<Stage> stages{Stage{}}; };
struct State {};
struct nvn_tex { struct { int format = NVN_FORMAT_RGBA8; } d; };
struct nvn_view { int level = 2; };
struct Target { bool depth = false, drawn = false, e5 = true; } weights;
struct Attachment { Target* t = nullptr; int view = 0; uint32_t level = 0; };
std::vector<std::string> events;
struct ID3D12GraphicsCommandList {
    void ClearRenderTargetView(int view, const float* c, unsigned rects, const void* r) {
        events.push_back(view == 9 && !c[0] && !c[1] && !c[2] && !c[3] && !rects && !r ? "clear" : "another clear");
    }
} list;
bool off = false, bound = true, has_target = true, has_list = true;
int format = NVN_FORMAT_RGBA8;
bool game_aa_off() { return off; }
uint32_t handle_of(const State&, const Stage&, const ImageDescriptor&, uint32_t) { return bound ? 0x500003u : 0u; }
bool texture_of(int id, nvn_tex* t, nvn_view* v, bool* has_view) {
    if (id != 3) return false;
    t->d.format = format, v->level = 2, *has_view = true;
    return true;
}
Target* target_for(const nvn_tex*) { return has_target ? &weights : nullptr; }
Attachment target_view(Target* t, const nvn_view* v) { return {t, 9, v ? (uint32_t)v->level : 0u}; }
void target_level_state(Target* t, uint32_t level, uint32_t n, D3D12_RESOURCE_STATES to) {
    events.push_back(t == &weights && level == 2 && n == 1 && to == D3D12_RESOURCE_STATE_RENDER_TARGET ? "state" : "another state");
}
void target_rendered(Target*) { events.push_back("written"); }
ID3D12GraphicsCommandList* cmd() { return has_list ? &list : nullptr; }
void logf(const char*, ...) {}
/* PRODUCTION */
int main() {
    Program edges, sums, blend, other;
    edges.key = 0x26fe0c70ab9fc547ull, sums.key = 0x685adb41edc19de7ull;
    blend.key = 0x6637ac1d052d22d4ull, other.key = 0x9dc98871eb7fc101ull;
    const State s;
    for (const Program* p : {&edges, &sums, &blend, &other}) NEED(!game_aa_left_out(s, *p) && events.empty());   // (Game's own)
    off = true;
    for (const Program* p : {&edges, &blend, &other}) NEED(!game_aa_left_out(s, *p) && events.empty());
    NEED(game_aa_left_out(s, sums));
    NEED((events == std::vector<std::string>{"state", "written", "clear"}));
    NEED(weights.drawn && !weights.e5);   // (the GPU's content from here on, as after the dispatch)
    events.clear();
    off = false;   // (back at once)
    NEED(!game_aa_left_out(s, sums) && events.empty());
    off = true;
    // (nothing to clear as expected: the dispatch runs as the game has it)
    format = 38;
    NEED(!game_aa_left_out(s, sums) && events.empty());
    format = NVN_FORMAT_RGBA8, bound = false;
    NEED(!game_aa_left_out(s, sums) && events.empty());
    bound = true, has_target = false;
    NEED(!game_aa_left_out(s, sums) && events.empty());
    has_target = true, weights.depth = true;
    NEED(!game_aa_left_out(s, sums) && events.empty());
    weights.depth = false, sums.stages.clear();
    NEED(!game_aa_left_out(s, sums) && events.empty());
    puts("PASS: the Anti-aliasing row on Direct3D 12");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    draw = (ROOT / "gpu/d3d12/d3d_draw.cpp").read_text(encoding="utf-8")
    if CUT not in draw:
        raise SystemExit("RED: d3d_draw.cpp runs the game's anti-aliasing whatever the Anti-aliasing row says")
    one = block(draw, "static bool dispatch_one(const State& s, uint64_t indirect = 0) {")
    if "game_aa_left_out(s, *p)" not in one or one.index("game_aa_left_out(s, *p)") > one.index("compute_pipeline(*p"):
        raise SystemExit("RED: a dispatch does not ask game_aa_left_out before its pipeline")
    with tempfile.TemporaryDirectory(prefix="longshot-d3d12-aa-") as tmp:
        src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        src.write_text(FIXTURE.replace("/* PRODUCTION */", block(draw, CUT)), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=60)


if __name__ == "__main__":
    main()

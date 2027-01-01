"""Direct3D 12: the menu's Anisotropic filtering row (game/mods/graphics, anisotropic_filtering) reaches the samplers, as on Vulkan
(gpu/vk/vk_draw.cpp sampler_make): at least so many times for a linear filter with mip levels, the game's own where it asks for more.
Not for a texture that shows one level (the game's pictures it reads back: a slanted filter there takes texels across an object's
edge), nor for a min / max sampler. A change of the row makes a stage's kept sampler table anew. The Xbox modes start with the game's own.
And what the upscaler that draws adds to the mip bias of the game's world materials (docs/dev/reference/upscalers.md, texture LOD bias).

Compiles the back end's own functions with stand-ins; no GPU, driver or game file:

python -I -B tests/test_d3d12_anisotropy.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"

FIXTURE = r'''
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "d3d_settings.h"
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
typedef unsigned UINT;
enum { NVN_MAG_FILTER_NEAREST, NVN_MAG_FILTER_LINEAR };
enum { NVN_MIN_FILTER_NEAREST, NVN_MIN_FILTER_LINEAR, NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST, NVN_MIN_FILTER_LINEAR_MIPMAP_NEAREST,
       NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR, NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR };
enum { NVN_COMPARE_MODE_NONE, NVN_SAMPLER_REDUCTION_MIN = 1 };
enum D3D12_FILTER_TYPE { D3D12_FILTER_TYPE_POINT, D3D12_FILTER_TYPE_LINEAR };
enum D3D12_FILTER_REDUCTION_TYPE { D3D12_FILTER_REDUCTION_TYPE_STANDARD, D3D12_FILTER_REDUCTION_TYPE_COMPARISON,
                                   D3D12_FILTER_REDUCTION_TYPE_MINIMUM, D3D12_FILTER_REDUCTION_TYPE_MAXIMUM };
enum D3D12_COMPARISON_FUNC { D3D12_COMPARISON_FUNC_NEVER, D3D12_COMPARISON_FUNC_LESS_EQUAL };
#define D3D12_ENCODE_ANISOTROPIC_FILTER(r) (0x55 | (r) << 7)   /* (d3d12.h's) */
#define D3D12_ENCODE_BASIC_FILTER(mi, ma, mp, r) ((mi) << 4 | (ma) << 2 | (mp) | (r) << 7)
enum { D3D12_FILTER_MIN_MAG_MIP_LINEAR = 0x15, D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR = 0x95, D3D12_MAX_MAXANISOTROPY = 16 };
constexpr float D3D12_MIP_LOD_BIAS_MIN = -16, D3D12_MIP_LOD_BIAS_MAX = 15.99f, D3D12_FLOAT32_MAX = 3.402823466e+38f;
struct D3D12_SAMPLER_DESC { int Filter, AddressU, AddressV, AddressW; float MipLODBias; UINT MaxAnisotropy;
                            D3D12_COMPARISON_FUNC ComparisonFunc; float BorderColor[4], MinLOD, MaxLOD; };
struct nvn_samp_par { int magf = 1, minf = NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR, cmp_mode = 0, cmp_func = 0, reduction = 0, ws = 0, wt = 0,
                      wr = 0; float aniso = 1, lod_bias = 0, lod_min = 0, lod_max = 1000, border[4]{}; };
D3D12_COMPARISON_FUNC compare_func(int) { return D3D12_COMPARISON_FUNC_LESS_EQUAL; }
int wrap(int w) { return w; }
float finite_or_0(float f) { return std::isfinite(f) ? f : 0; }
D3D12_SAMPLER_DESC default_sampler() { D3D12_SAMPLER_DESC d{}; d.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR, d.MaxAnisotropy = 1; return d; }
nvn_samp_par game[8];
bool sampler_of(int id, nvn_samp_par* p) { return id < 8 ? *p = game[id], true : false; }
struct Stage {} stage;
std::atomic<int> memos_now{16};
uint64_t sampler_generation() { return 7; }
int border_mode() { return 0; }
struct { uint64_t resets = 0; } samplers;
int made = 0;
std::vector<D3D12_SAMPLER_DESC> last;
uint32_t sampler_table(const D3D12_SAMPLER_DESC* d, uint32_t n) { last.assign(d, d + n); return (uint32_t)++made; }
/* PRODUCTION */
int main() {
    using d3d::anisotropy_times;
    NEED(anisotropy_times(0) == 0 && anisotropy_times(1) == 2 && anisotropy_times(2) == 4 && anisotropy_times(3) == 8 &&
         anisotropy_times(4) == 16 && anisotropy_times(99) == 16);
    const auto h = [](uint32_t id) { return id << 20 | 5u; };
    game[1].aniso = 2;                                        // (its levels linear, twice)
    game[2].minf = NVN_MIN_FILTER_LINEAR_MIPMAP_NEAREST;      // (its worlds' other: nearest levels, once)
    game[3].minf = NVN_MIN_FILTER_LINEAR;                     // (no levels)
    game[4].minf = NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST;     // (pixels kept)
    game[5].reduction = NVN_SAMPLER_REDUCTION_MIN;
    game[6].aniso = 8;
    std::vector<D3D12_SAMPLER_DESC> s;
    const auto of = [&](uint32_t id, bool several, uint32_t times) {
        samplers_of({sampler_key(h(id), false, several && times)}, times, 0, s);
        return s[0];
    };
    for (uint32_t id = 1; id <= 6; id++) {   // (the row at the game's own: nothing changes, whatever the texture)
        D3D12_SAMPLER_DESC own; sampler_desc(game[id], false, 0, &own);
        const D3D12_SAMPLER_DESC a = of(id, true, 0), b = of(id, false, 16);   // (nor a texture of one level at 16x)
        NEED(!memcmp(&a, &own, sizeof a) && !memcmp(&b, &own, sizeof b));
    }
    NEED(of(1, true, 0).MaxAnisotropy == 2 && of(1, true, 16).MaxAnisotropy == 16 && of(1, true, 16).Filter == 0x55);
    NEED(of(2, true, 0).MaxAnisotropy == 1 && of(2, true, 8).MaxAnisotropy == 8 && of(2, true, 8).Filter == 0x55);
    NEED(of(3, true, 16).MaxAnisotropy == 1 && of(4, true, 16).MaxAnisotropy == 1 && of(5, true, 16).MaxAnisotropy == 1);
    NEED(of(6, true, 4).MaxAnisotropy == 8);                  // (the game asks for more)
    samplers_of({0u, sampler_key(0, true, false)}, 16, 0, s);    // (no texture: the default samplers)
    NEED(s[0].Filter == D3D12_FILTER_MIN_MAG_MIP_LINEAR && s[1].Filter == D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR);
    // (a stage's kept table: taken again while nothing moved, made anew for another anisotropy)
    const std::vector<uint32_t> keys{sampler_key(h(1), false, true)};
    const uint32_t first = stage_samplers(stage, keys, 4, 0, s);
    NEED(stage_samplers(stage, keys, 4, 0, s) == first && made == 1 && last[0].MaxAnisotropy == 4);
    NEED(stage_samplers(stage, keys, 16, 0, s) != first && made == 2 && last[0].MaxAnisotropy == 16);
    // (the upscaler's mip bias, over the game's own where that is below 0 and nowhere else; part of what the kept table was made of)
    game[1].lod_bias = -0.5f, game[2].lod_bias = 0.25f, game[3].lod_bias = NAN, game[4].lod_bias = -15.5f;
    const auto biased = [&](uint32_t id) { samplers_of({sampler_key(h(id), false, false)}, 0, -1.25f, s); return s[0].MipLODBias; };
    NEED(biased(1) == -1.75f && biased(2) == 0.25f && biased(3) == 0 && biased(4) == -16 && biased(5) == 0);
    NEED(stage_samplers(stage, keys, 16, -1.25f, s) && made == 3 && last[0].MipLODBias == -1.75f);
    NEED(stage_samplers(stage, keys, 16, -1.25f, s) && made == 3);
    NEED(stage_samplers(stage, keys, 16, 0, s) && made == 4 && last[0].MipLODBias == -0.5f);
    // (and its size: the game's -0.5 is for three quarters of the output. Auto is the full size on this back end)
    namespace ur = mkwvk::upscaler_rows;
    const auto adds = [](int drawing, int dlss, int percent, int offset) {
        LsSettings v{};
        v.dlss = dlss, v.dlss_lod_offset_centi = offset;
        for (int k = 0; k < ur::kValues; k++) if (ur::percent(k) == percent) v.resolution = k;
        return d3d::settings_lod_bias(v, drawing);
    };
    const auto near_to = [](float a, float b) { return std::abs(a - b) < 0.001f; };
    NEED(near_to(adds(ur::FSR3, ur::FSR3, 0, 0), std::log2(1 / 0.75f) - 1) && near_to(adds(ur::FSR3, ur::FSR3, 50, 0), std::log2(0.5f / 0.75f) - 1));
    NEED(near_to(adds(ur::FSR3, ur::FSR3, 50, 1), std::log2(0.5f / 0.75f)) && near_to(adds(ur::FSR3, ur::FSR3, 50, 51), std::log2(0.5f / 0.75f) - 0.5f));
    NEED(adds(ur::GAME, ur::GAME, 50, 0) == 0 && adds(ur::XESS_AA, ur::XESS_AA, 50, 0) == 0 && adds(ur::XESS, ur::XESS, 0, 0) == 0);
    // (XeSS: the share its own row draws at, as it runs here while it draws)
    NEED(near_to(adds(ur::XESS, ur::XESS, 50, 0), std::log2(0.5f / 0.75f)));
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="g++")
    a = ap.parse_args()
    draw = (D3D / "d3d_draw.cpp").read_text(encoding="utf-8")
    assert "anisotropy_times(" in (D3D / "d3d_settings.h").read_text(encoding="utf-8"), \
        "the Anisotropic filtering row does not reach the samplers"
    tables = block(draw, "bool stage_tables(const State& s, const Stage& st, Tables* t) {")
    assert "const uint32_t aniso = settings_anisotropy();" in tables and "const float bias = upscale_lod_bias(temporal_drawing());" in tables
    assert "sampler_key(h, d.is_depth, aniso && several)" in tables and "stage_samplers(st, skeys, aniso, bias, samps)" in tables
    assert "view_levels(" in block(draw, "bool texture_view(const State&, uint32_t h,"), "a texture of one level is not told apart"
    modes = re.findall(r'\{\{"quality_preset".*?\}\}', (ROOT / "xbox" / "app" / "profiles.cpp").read_text(encoding="utf-8"), re.S)
    assert len(modes) == 2 and all('{"anisotropic_filtering", "0"}' in m for m in modes), "the Xbox modes start at the menu's 16x"
    code = "\n".join([
        block((D3D / "d3d_pipeline.cpp").read_text(encoding="utf-8"),
              "void sampler_desc(const nvn_samp_par& p, bool compare, uint32_t min_aniso, D3D12_SAMPLER_DESC* out) {"),
        "int64_t st_samps_memo = 0, st_samps_asked = 0;",
        between(draw, "struct SampAsked {", "/// A sampler register's key"),
        between(draw, "uint32_t sampler_key(", "\n") , block(draw, "void samplers_of("), block(draw, "uint32_t stage_samplers(")])
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        src.write_text(FIXTURE.replace("/* PRODUCTION */", code), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Werror", f"-I{D3D}", str(src), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout + r.stderr
    print("d3d12 anisotropy: ok")


if __name__ == "__main__":
    main()

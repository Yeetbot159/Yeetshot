"""HDR10 out on the Direct3D 12 back end, the parts that need no GPU:

- the HDR row's rules (gpu/d3d12/d3d_hdr_rules.h): SDR until the display is in its HDR10 mode and again when it leaves it; what could
  not be made is not tried again until the row was Off; the menu's line for each; the rows' values kept to what the rows offer
- the app's half (xbox/app/hdr_mode.h): the TV's HDR10 mode of the size and refresh it has now and no other, an old answer of the
  console's does not count, and the TV is given back once as the app ends, whatever the renderer still asks
- the two halves' numbers for what the screen shows are the same, and the pass's push constants are hdr_encode.comp's
- the overlays' colours (d3d_ui_paint_gpu.inc hdr10_of, its HLSL run as C++): the paper white where ST 2084 puts it, white without a
  tint, black black, and the constants of the pass the picture goes through

    python -I -B tests/test_d3d12_hdr.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
cxx = p.parse_args().cxx


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def cut(text, first, last, what):
    i = text.find(first)
    j = text.find(last, i)
    if i < 0 or j < 0:
        sys.exit("FAIL: %s is not where this check looks for it" % what)
    return text[i:j + len(last)]


hlsl = cut(read("gpu/d3d12/d3d_ui_paint_gpu.inc"), '#define KHDR10_OF R"(', '\n)"', "the overlays' HDR10 colours")
hlsl = hlsl.split('R"(', 1)[1][:-2]
screens = cut(read("xbox/app/dcomp_shim.h"), "enum class HdrScreen", "};", "the app's HdrScreen")

# the pass's push constants, name by name
glsl = cut(read("gpu/vk/shaders/hdr_encode.comp"), "uniform P {", "}", "hdr_encode.comp's push constants")
names = re.findall(r"(\w+)(?=[,;])", re.sub(r"//[^\n]*", "", glsl))
ours = cut(read("gpu/d3d12/d3d_hdr_rules.h"), "struct HdrPush {", "}", "HdrPush")
mine = re.findall(r"(\w+)(?:\[\d\])?(?=[,;])", ours)
if [n for n in names if not n.startswith("pad")] != [n for n in mine if n != "pad"]:
    sys.exit("FAIL: HdrPush's fields %s are not hdr_encode.comp's %s" % (mine, names))

CPP = r"""
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>
#include "gpu/d3d12/d3d_hdr_rules.h"
namespace longshot_xbox::dcomp { @SCREENS@ }

@MODE@

int bad;
#define CHECK(x) do { if (!(x)) printf("FAIL line %d: %s\n", __LINE__, #x), bad++; } while (0)

// ---- as much HLSL as hdr10_of has ----
struct float3 { float x, y, z; float3(float v) : x(v), y(v), z(v) {} float3(float a, float b, float c) : x(a), y(b), z(c) {} };
template <class F> float3 each(float3 a, float3 b, F f) { return {f(a.x, b.x), f(a.y, b.y), f(a.z, b.z)}; }
float3 operator+(float3 a, float3 b) { return each(a, b, [](float p, float q) { return p + q; }); }
float3 operator*(float3 a, float3 b) { return each(a, b, [](float p, float q) { return p * q; }); }
float3 operator/(float3 a, float3 b) { return each(a, b, [](float p, float q) { return p / q; }); }
float3 pow(float3 a, float3 b) { return each(a, b, [](float p, float q) { return std::pow(p, q); }); }
float3 max(float3 a, float3 b) { return each(a, b, [](float p, float q) { return std::max(p, q); }); }
float3 step(float3 a, float3 b) { return each(a, b, [](float p, float q) { return q >= p ? 1.0f : 0.0f; }); }
float3 saturate(float3 a) { return each(a, a, [](float p, float) { return std::clamp(p, 0.0f, 1.0f); }); }
float3 lerp(float3 a, float3 b, float3 t) { return a * (float3(1) + t * -1.0f) + b * t; }
float dot(float3 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
@HLSL@

double nits(double e) {   // (ST 2084 the other way)
    const double p = std::pow(e, 1 / 78.84375);
    return 10000 * std::pow(std::max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125);
}

int main() {
    {   // the row
        using d3d::HdrScreen;
        using d3d::HdrRow;
        HdrScreen tv = HdrScreen::offered;
        int want = -1;
        const auto ask = [&](bool w) { return want = w, tv; };
        HdrRow row;
        CHECK(!row.present(false, d3d::kHdrFine, ask) && want == 0 && row.offered() && row.why() == d3d::kHdrFine);
        CHECK(!row.present(true, d3d::kHdrFine, ask) && want == 1 && row.why() == d3d::kHdrFine);      // (the console, asked just now)
        CHECK(!row.present(true, d3d::kHdrOsOff, ask) && row.why() == d3d::kHdrOsOff);                 // (a PC with HDR off in Windows)
        tv = HdrScreen::asked;
        CHECK(!row.present(true, d3d::kHdrFine, ask) && row.why() == d3d::kHdrFine);
        tv = HdrScreen::on;
        CHECK(row.present(true, d3d::kHdrFine, ask) && row.why() == d3d::kHdrFine && row.on());
        CHECK(!row.present(false, d3d::kHdrFine, ask) && want == 0 && !row.on());                       // (the row Off, the TV still in it)
        CHECK(row.present(true, d3d::kHdrFine, ask));
        row.broken();
        CHECK(!row.on() && row.why() == d3d::kHdrNoDisplay);
        for (int i = 0; i < 3; i++)   // (the TV is let go too)
            CHECK(!row.present(true, d3d::kHdrFine, ask) && want == 0 && row.why() == d3d::kHdrNoDisplay);
        CHECK(!row.present(false, d3d::kHdrFine, ask) && row.why() == d3d::kHdrFine);
        CHECK(row.present(true, d3d::kHdrFine, ask) && want == 1);
        for (const HdrScreen s : {HdrScreen::refused, HdrScreen::none}) {
            tv = s;
            CHECK(!row.present(true, d3d::kHdrFine, ask) && row.why() == d3d::kHdrNoDisplay && row.offered() == (s != HdrScreen::none));
        }
    }
    {   // the rows' values, and a part of a larger picture
        LsSettings s{};
        s.hdr_paper_white = 200, s.hdr_peak_brightness = 1000, s.hdr_contrast = 150;
        const d3d::HdrPush p = d3d::hdr_push(s, 64, 72, 1280, 720, 2048, 1440);
        CHECK(p.uv[0] == 64 / 2048.0f && std::fabs(p.uv[1] - 0.05f) < 1e-6f && p.uv[2] == 1344 / 2048.0f && std::fabs(p.uv[3] - 0.55f) < 1e-6f);
        CHECK(p.white == 200 && p.peak == 1000 && p.contrast == 1.5f && p.mode == 0 && p.exposure == 1 && sizeof p == 48);
        s = {};   // (rows never filled: no division by a white of 0 in the pass)
        const d3d::HdrPush none = d3d::hdr_push(s, 0, 0, 1, 1, 0, 0);
        CHECK(none.white == 80 && none.peak == 400 && none.contrast == 0.5f);
    }
    {   // the app: the numbers, the mode, the answers
        using namespace longshot_xbox;
        using Tv = dcomp::HdrScreen;
        CHECK(int(Tv::none) == int(d3d::HdrScreen::none) && int(Tv::offered) == int(d3d::HdrScreen::offered) && int(Tv::asked) == int(d3d::HdrScreen::asked) &&
              int(Tv::on) == int(d3d::HdrScreen::on) && int(Tv::refused) == int(d3d::HdrScreen::refused));
        const hdr::Mode now{3840, 2160, 59.94, false, true};
        const std::vector<hdr::Mode> modes{{3840, 2160, 59.94, false, true}, {1920, 1080, 59.94, true, true}, {3840, 2160, 119.88, true, true},
                                           {3840, 2160, 60.0, true, true}, {3840, 2160, 59.94, true, false}, {3840, 1600, 59.94, true, true}, {3840, 2160, 59.9401, true, true}};
        CHECK(hdr::pick(modes, now) == 6 && hdr::pick({modes.begin(), modes.end() - 1}, now) == -1 && hdr::pick({}, now) == -1);
        hdr::Screen s;
        CHECK(s.now() == Tv::none && !s.want(false) && !s.wanted());
        CHECK(s.want(true) && !s.want(true) && s.wanted());   // (asked at each present: the console once)
        const int first = s.asked(Tv::asked);
        CHECK(s.now() == Tv::asked && s.want(false));
        const int second = s.asked(Tv::offered);
        CHECK(!s.ended(first, Tv::on) && s.now() == Tv::offered);   // (the first wish's answer comes after the second)
        CHECK(s.ended(second, Tv::refused) && s.now() == Tv::refused);
        CHECK(s.want(true) && s.close() && !s.wanted() && !s.close() && !s.want(true) && !s.wanted());
    }
    for (const float white : {80.0f, 200.0f, 400.0f}) {   // the overlays' colours
        const float3 w = hdr10_of(float3(1), white), k = hdr10_of(float3(0), white), grey = hdr10_of(float3(0.5f), white);
        CHECK(std::fabs(nits(w.x) - white) < white * 0.002 && std::fabs(w.x - w.y) < 2e-4 && std::fabs(w.x - w.z) < 2e-4);
        CHECK(k.x < 1e-4 && k.y < 1e-4 && k.z < 1e-4);
        CHECK(std::fabs(nits(grey.y) - 0.21404 * white) < white * 0.001);
        const float3 red = hdr10_of(float3(1, 0, 0), white);
        CHECK(std::fabs(nits(red.x) - 0.6274 * white) < white * 0.002 && std::fabs(nits(red.y) - 0.0691 * white) < white * 0.002 &&
              std::fabs(nits(red.z) - 0.0164 * white) < white * 0.002);
    }
    if (!bad) printf("ok\n");
    return bad != 0;
}
"""
mode = read("xbox/app/hdr_mode.h").replace("#pragma once", "").replace('#include "dcomp_shim.h"', "")
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
    src, exe = Path(d, "t.cpp"), Path(d, "t.exe")
    src.write_text(CPP.replace("@SCREENS@", re.sub(r"/\*.*?\*/", "", screens)).replace("@MODE@", mode)
                   .replace("@HLSL@", hlsl), encoding="utf-8")
    r = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-I%s" % ROOT, str(src), "-o", str(exe)],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit("FAIL: it does not compile:\n" + r.stderr[-4000:])
    if r.stderr.strip():
        print(r.stderr.strip()[-1500:])
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout.strip())
    sys.exit(r.returncode)

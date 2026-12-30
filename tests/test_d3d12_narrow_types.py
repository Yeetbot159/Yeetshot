"""Direct3D 12, the console's: what its driver has not is not asked of it, and what it refuses is named.

The Xbox's Direct3D has no native 16-bit shader operations. Every shader that read a byte or a half was translated with 8 and
16-bit types, which flag its DXIL as needing them, and the driver refused its pipeline: the title screen's text and compute passes
of the first scene were left out. This checks that the translator is given those types only where the device has them (what it makes
without them: tests/narrow_types), that a refused pipeline's log line names what is missing, that the pipeline store stays off on
the console's driver (it lost the device with it on), and that the shader cache goes to the folder the app names. No GPU:

python -I -B tests/test_d3d12_narrow_types.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
D3D = ROOT / "gpu" / "d3d12"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()


def text(name):
    return (D3D / name).read_text(encoding="utf-8")


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


shader = text("d3d_shader.cpp")
profile = shader[shader.index("const Shader::Profile& profile()"):shader.index("Shader::HostTranslateInfo host_info()")]
statements = [s.strip() for s in re.sub(r"//[^\n]*", "", profile).split(";")]
for field in ("support_int8", "support_int16", "support_uniform_and_storage_buffer_8bit", "support_storage_buffer_8bit",
              "support_uniform_and_storage_buffer_16bit", "support_storage_buffer_16bit"):
    sets = [s for s in statements if re.search(rf"\bq\.{field}\s*=", s)]
    need(len(sets) == 1 and sets[0].endswith("= dev.caps.fp16"),
         f"{field} is not the device's Native16BitShaderOpsSupported: {sets}")
need("Native16BitShaderOpsSupported" in text("d3d_device.cpp"), "the device is not asked for native 16-bit operations")
stamp = shader[shader.index("uint64_t translator_stamp()"):]
need("caps.fp16" in stamp[:stamp.index("\n}\n")], "programs translated for a device with 16-bit types are kept for one without")

store = text("d3d_pipestore.cpp")
opened = store[store.index("file_tried = true;"):]
need('dev.name.rfind("SraKmd", 0) == 0 ? 0 : 1' in store[store.index("int store_mode()"):store.index("file_tried = true;")] and
     opened.index("if (!store_mode()) return") < opened.index("trial_state() != StoreTrial::kWorks)") < opened.index("cache_file("),
     "the pipeline store opens on the console's driver, which was not found to take it")

draw = text("d3d_draw.cpp")
need(draw.count("tell_needs(") == 3, "a refused graphics or compute pipeline does not say what its shaders need")

cachefile = text("d3d_cachefile.cpp")
at = cachefile.index("std::string cache_file(const char* name)")
function = cachefile[at:cachefile.index("\n}", at) + 2]

PROGRAM = r"""
#include "d3d_dxil_features.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
namespace mkwvk { std::string game_sub_path(const char* sub, const char* name) { return std::string("game/") + sub + "/" + name; } }
@FUNCTION@
using namespace d3d;
#define NEED(c) do { if (!(c)) return printf("FAIL line %d: %s\n", __LINE__, #c), 1; } while (0)
static void put(std::vector<uint8_t>& o, uint64_t v, int n) { for (int i = 0; i < n; i++) o.push_back(uint8_t(v >> (8 * i))); }
int main(int argc, char**) {
    // a container: its head, two parts' offsets, a part of another kind, then the features
    std::vector<uint8_t> c;
    for (char b : {'D', 'X', 'B', 'C'}) c.push_back(uint8_t(b));
    c.resize(28);
    put(c, 2, 4), put(c, 40, 4), put(c, 52, 4);
    for (char b : {'P', 'S', 'V', '0'}) c.push_back(uint8_t(b));
    put(c, 4, 4), put(c, 0x40000, 4);
    for (char b : {'S', 'F', 'I', '0'}) c.push_back(uint8_t(b));
    put(c, 8, 4), put(c, kNeedsNative16 | kNeedsInt64, 8);
    NEED(dxil_features(c.data(), c.size()) == (kNeedsNative16 | kNeedsInt64));
    NEED(dxil_features(c.data(), c.size() - 1) == 0 && dxil_features(c.data(), 30) == 0 && dxil_features(nullptr, 0) == 0);
    c[36] = 0xff, c[37] = 0xff, c[38] = 0xff, c[39] = 0xff;   // (a part said to be past the end)
    NEED(dxil_features(c.data(), c.size()) == 0);
    c[0] = 'x';
    NEED(dxil_features(c.data(), c.size()) == 0);
    NEED(dxil_feature_names(0) == "nothing special" && dxil_feature_names(0x2) == "nothing special");
    NEED(dxil_feature_names(kNeedsNative16 | kNeedsInt64) == "64-bit integers, native 16-bit operations");
    NEED(dxil_feature_names(0x100000000ull) == "others 0x100000000");
    // (the shader cache: the app's folder when it names one, else the game's)
    NEED(cache_file("a.bin") == (argc > 1 ? "game/cache/a.bin" : "S:\\state\\cache/a.bin"));
    return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
    src.write_text(PROGRAM.replace("@FUNCTION@", function), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", str(D3D), str(src), "-o", str(exe)], check=True)
    for args, folder in (([], "S:\\state\\cache"), (["game"], "")):
        r = subprocess.run([str(exe), *args], env=dict(os.environ, RX_D3D12_CACHE_DIR=folder), capture_output=True, text=True, timeout=30)
        need(r.returncode == 0, r.stdout + r.stderr)
print("narrow types, refused pipelines and the console's caches ok")

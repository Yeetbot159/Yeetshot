"""Direct3D 12's AMD FSR 3.1 (gpu/d3d12/d3d_fsr3.cpp) against what it takes over from the Vulkan back end: each pass's constant buffers,
textures and images are the ones its shader binds, the constants are laid out as gpu/vk/vk_fsr3.cpp's (which has them from AMD's), and
the passes run in that file's order. The picture itself: xbox/app/test/test_renderer.cpp. No compiler, GPU or game file:

python -I -B tests/test_d3d12_fsr3.py
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HERE = (ROOT / "gpu/d3d12/d3d_fsr3.cpp").read_text(encoding="utf-8")
VULKAN = (ROOT / "gpu/vk/vk_fsr3.cpp").read_text(encoding="utf-8")


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def bound(array):
    """The bindings a shader declares: constant buffers, sampled textures, storage images and samplers"""
    path = ROOT / "gpu/vk/shaders" / (array.lower().removesuffix("_spv") + "_spv.h")
    text = path.read_text(encoding="utf-8")
    words = [int(w, 16) for w in re.findall(r"0x[0-9a-fA-F]+", text[text.index("{"):])]
    need(words[0] == 0x07230203, f"{path.name} is not SPIR-V")
    types, variables, bindings = {}, {}, set()
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xFFFF
        a = words[i + 1:i + n]
        if op == 71 and a[1] == 33:   # (OpDecorate Binding)
            bindings.add(a[0])
        elif op == 25:                # (OpTypeImage: Sampled is 2 for a storage image)
            types[a[0]] = "image" if a[6] == 2 else "texture"
        elif op == 26:
            types[a[0]] = "sampler"
        elif op == 30:
            types[a[0]] = "constants"
        elif op == 32:                # (OpTypePointer)
            types[a[0]] = types.get(a[2])
        elif op == 59:                # (OpVariable)
            variables[a[1]] = types.get(a[0])
        i += n
    kinds = [variables[v] for v in bindings]
    return tuple(kinds.count(k) for k in ("constants", "texture", "image", "sampler"))


def fields(source, name):
    """A struct's fields in order, with their types and sizes"""
    body = re.search(r"struct " + name + r" \{(.*?)\};", source, re.S).group(1)
    out = []
    for line in re.sub(r"//.*", "", body).split(";"):
        kind, _, names = line.strip().partition(" ")
        out += [(kind, n.strip()) for n in names.split(",") if n.strip()]
    return out


table = re.findall(r'PASS\("(\w+)", (\w+), (\d+), (\d+), (\d+)\)', HERE)
need(len(table) == 7, "the seven passes' table is not found")
for name, array, constants, textures, images in table:
    got = bound(array)
    need(got[:3] == (int(constants), int(textures), int(images)) and got[3] <= 2,
         f"{name} binds {got} constant buffers, textures, images and samplers: not the table's {(constants, textures, images)}")
for struct in ("Constants", "SpdConstants"):
    need(fields(HERE, struct) == fields(VULKAN, struct), f"{struct} is not gpu/vk/vk_fsr3.cpp's")

order = re.findall(r"run\((k\w+)", HERE[HERE.index("static bool execute("):])
need(order == ["kPrepareInputs", "kLumaPyramid", "kShadingChangePyramid", "kShadingChange", "kPrepareReactivity", "kLumaInstability",
               "kAccumulate"], f"the passes' order: {order}")
# (nothing draws the game before the trial's picture is right: state 2 is given there alone)
need(re.findall(r"made\.store\(([^)]*)\)", HERE).count("right ? 2 : 3") == 1 and "made.store(2)" not in HERE,
     "the passes are ready without their trial")

# ---- its frame generation (gpu/d3d12/d3d_fsr3fi.cpp, d3d_framegen.h's pace) against gpu/vk/vk_fsr3fi.cpp
FI = (ROOT / "gpu/d3d12/d3d_fsr3fi.cpp").read_text(encoding="utf-8")
FI_VULKAN = (ROOT / "gpu/vk/vk_fsr3fi.cpp").read_text(encoding="utf-8")
table = re.findall(r'PASS\("(\w+)", (\w+), (\d+), (\d+), (\d+), (\d+)\)', FI)
need(len(table) == 17, "frame generation's seventeen passes' table is not found")
for name, array, *counts in table:
    c, t, i, s = map(int, counts)
    got = bound(array)
    # (a storage buffer, the counters, is counted with the constant buffers here: it is one of the table's images)
    need(got[0] + got[2] == c + i and got[1] == t and got[2] <= i and got[3] >= s,
         f"{name} binds {got} buffers, textures, images and samplers: not the table's {(c, t, i, s)}")
for struct in ("Constants", "PyramidConstants", "OfConstants", "OfSpdConstants"):
    need(fields(FI, struct) == fields(FI_VULKAN, struct), f"frame generation's {struct} is not gpu/vk/vk_fsr3fi.cpp's")
need(re.findall(r"made\.store\(([^)]*)\)", FI).count("right ? 2 : 3") == 1 and "made.store(2)" not in FI,
     "frame generation is ready without its trial")
# (the console's driver has no 16-bit arithmetic: no pass of either may ask for it, nor unpack halves, which Mesa makes of it)
for array in re.findall(r"(FSR3_\w+_SPV), \d", HERE + FI):
    text = (ROOT / "gpu/vk/shaders" / (array.lower().removesuffix("_spv") + "_spv.h")).read_text(encoding="utf-8")
    words = [int(w, 16) for w in re.findall(r"0x[0-9a-fA-F]+", text[text.index("{"):])]
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xFFFF
        need(not (op == 17 and words[i + 1] in (9, 22)) and not (op == 12 and words[i + 4] == 62), f"{array} needs 16-bit arithmetic")
        i += n

compiler = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++")
if compiler:   # (when each frame is shown)
    with tempfile.TemporaryDirectory() as d:
        source = Path(d) / "pace.cpp"
        source.write_text("""#define FRAMEGEN_PACE_ONLY
#include "d3d_framegen.h"
#include <cstdio>
int main() {
    const long long hz60 = 16666667, ms = 1000000;
    const auto is = [&](long long work, bool was, bool on, unsigned made, unsigned game) {
        const d3d::FramegenPace p = d3d::framegen_pace(work, hz60, was);
        if (p.on == on && p.made == made && p.game == game) return true;
        printf("a frame of %lld us, %s: %d, %u and %u refreshes\\n", work / 1000, was ? "on" : "off", p.on, p.made, p.game);
        return false;
    };
    // (60 a second or nearly: off; 30: one refresh each; 20: two and one; 15: two each; it does not come and go round 36 a second)
    const bool ok = is(16 * ms, false, false, 0, 0) & is(22 * ms, true, false, 0, 0) & is(27 * ms, false, false, 0, 0) & is(27 * ms, true, true, 1, 1) &
                    is(33 * ms, false, true, 1, 1) & is(36 * ms, true, true, 1, 1) & is(50 * ms, true, true, 2, 1) & is(66 * ms, true, true, 2, 2) &
                    is(400 * ms, true, true, 4, 4) & is(0, true, false, 0, 0) &
                    // (a GPU that needs 30 ms, the game itself 10: on, and it stays on; both quick: off)
                    is(d3d::framegen_work(10 * ms, 30 * ms), false, true, 1, 1) & is(d3d::framegen_work(10 * ms, 30 * ms), true, true, 1, 1) &
                    is(d3d::framegen_work(10 * ms, 12 * ms), true, false, 0, 0);
    return ok ? 0 : 1;
}
""", encoding="utf-8")
        exe = Path(d) / "pace.exe"
        built = subprocess.run([compiler, "-std=c++20", "-I", str(ROOT / "gpu/d3d12"), str(source), "-o", str(exe)], capture_output=True, text=True)
        need(not built.returncode, "the pace does not build: " + built.stderr[-1500:])
        ran = subprocess.run([str(exe)], capture_output=True, text=True)
        need(not ran.returncode, "the pace: " + ran.stdout)
print("PASS: AMD FSR 3.1 on Direct3D 12: its passes' bindings, constants, order and trial, and its frame generation's and pace")

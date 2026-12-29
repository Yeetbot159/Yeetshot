"""Direct3D 12's AMD FSR 3.1 (gpu/d3d12/d3d_fsr3.cpp) against what it takes over from the Vulkan back end: each pass's constant buffers,
textures and images are the ones its shader binds, the constants are laid out as gpu/vk/vk_fsr3.cpp's (which has them from AMD's), and
the passes run in that file's order. The picture itself: xbox/app/test/test_renderer.cpp. No compiler, GPU or game file:

python -I -B tests/test_d3d12_fsr3.py
"""
from pathlib import Path
import re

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
print("PASS: AMD FSR 3.1 on Direct3D 12: its passes' bindings, constants, order and trial")

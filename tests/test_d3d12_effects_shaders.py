"""Direct3D 12: the vertex stages of the mods' output effects (gpu/d3d12/shaders/effect_vert_spv.h, without uv, and effect_uv_vert_spv.h)
are made from the effect.vert beside them. No GPU, driver or game file:

python -I -B tests/test_d3d12_effects_shaders.py [--write [--glslang glslangValidator]]     (--write: makes them again)
"""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess

SHADERS = Path(__file__).resolve().parents[1] / "gpu" / "d3d12" / "shaders"
SOURCE = SHADERS / "effect.vert"
OP_DECORATE, LOCATION = 71, 30
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--write", action="store_true")
p.add_argument("--glslang", default="glslangValidator")
a = p.parse_args()

# (by its lines: a checkout may have made their ends Windows')
digest = hashlib.sha256("\n".join(SOURCE.read_text(encoding="utf-8").splitlines()).encode()).hexdigest()
for name, defines in (("effect_vert", []), ("effect_uv_vert", ["-DUV"])):
    header = SHADERS / f"{name}_spv.h"
    if a.write:
        subprocess.run([a.glslang, "-V", "--target-env", "vulkan1.0", *defines, "--vn", f"{name.upper()}_SPV", "-o", str(header), str(SOURCE)],
                       check=True)
        made = header.read_text(encoding="utf-8")
        header.write_text("// %s sha256 %s (tests/test_d3d12_effects_shaders.py --write)\n%s" % (SOURCE.name, digest, made),
                          encoding="utf-8", newline="\n")
    held = header.read_text(encoding="utf-8")
    if digest not in held.splitlines()[0]:
        raise SystemExit(f"FAIL: {header.name} is of another {SOURCE.name}: run this with --write")
    words = [int(x, 16) for x in re.findall(r"0x([0-9a-f]{8})", held.split("{", 1)[1])]
    if len(words) < 100 or words[0] != 0x07230203:
        raise SystemExit(f"FAIL: {header.name} holds no SPIR-V")
    at, located = 5, 0
    while at < len(words):
        n, op = words[at] >> 16, words[at] & 0xFFFF
        located += op == OP_DECORATE and words[at + 2] == LOCATION
        at += n
    if located != len(defines):
        raise SystemExit(f"FAIL: {header.name} gives {located} outputs beside the position, not {len(defines)}")
print("PASS: the output effects' vertex stages are their source's")

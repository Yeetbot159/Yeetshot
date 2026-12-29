"""Direct3D 12: the scaled texture copy's shader in the renderer (gpu/d3d12/shaders/scaled_copy_comp_spv.h) is made from the
scaled_copy.comp beside it. No GPU, driver or game file:

python -I -B tests/test_d3d12_scaled_copy_shader.py [--write [--glslang glslangValidator]]     (--write: makes it again)
"""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess

SHADERS = Path(__file__).resolve().parents[1] / "gpu" / "d3d12" / "shaders"
SOURCE, HEADER = SHADERS / "scaled_copy.comp", SHADERS / "scaled_copy_comp_spv.h"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--write", action="store_true")
p.add_argument("--glslang", default="glslangValidator")
a = p.parse_args()

# (by its lines: a checkout may have made their ends Windows')
digest = hashlib.sha256("\n".join(SOURCE.read_text(encoding="utf-8").splitlines()).encode()).hexdigest()
if a.write:
    subprocess.run([a.glslang, "-V", "--target-env", "vulkan1.2", "--vn", "SCALED_COPY_COMP_SPV", "-o", str(HEADER), str(SOURCE)],
                   check=True)
    made = HEADER.read_text(encoding="utf-8")
    HEADER.write_text("// scaled_copy.comp sha256 %s (tests/test_d3d12_scaled_copy_shader.py --write)\n%s" % (digest, made),
                      encoding="utf-8", newline="\n")
header = HEADER.read_text(encoding="utf-8")
if digest not in header.splitlines()[0]:
    raise SystemExit("FAIL: scaled_copy_comp_spv.h is of another scaled_copy.comp: run this with --write")
words = [int(x, 16) for x in re.findall(r"0x([0-9a-f]{8})", header.split("{", 1)[1])]
if len(words) < 100 or words[0] != 0x07230203:
    raise SystemExit("FAIL: scaled_copy_comp_spv.h holds no SPIR-V")
print("PASS: the scaled copy's shader is its source's (%d words)" % len(words))

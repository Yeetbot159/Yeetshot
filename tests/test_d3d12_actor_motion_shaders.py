"""Direct3D 12: actor motion's two shaders in the renderer (gpu/d3d12/shaders/actor_motion_vert_spv.h and _frag_spv.h) are made from the
sources beside them, and both read the same push constants. No GPU, driver or game file:

python -I -B tests/test_d3d12_actor_motion_shaders.py [--write [--glslang glslangValidator]]     (--write: makes them again)
"""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess

SHADERS = Path(__file__).resolve().parents[1] / "gpu" / "d3d12" / "shaders"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--write", action="store_true")
p.add_argument("--glslang", default="glslangValidator")
a = p.parse_args()

pushed = set()
for stage in ("vert", "frag"):
    source, header = SHADERS / f"actor_motion.{stage}", SHADERS / f"actor_motion_{stage}_spv.h"
    text = "\n".join(source.read_text(encoding="utf-8").splitlines())   # (by its lines: a checkout may have made their ends Windows')
    digest = hashlib.sha256(text.encode()).hexdigest()
    if a.write:
        subprocess.run([a.glslang, "-V", "--target-env", "vulkan1.2", "--vn", f"ACTOR_MOTION_{stage.upper()}_SPV", "-o", str(header), str(source)],
                       check=True)
        made = header.read_text(encoding="utf-8")
        header.write_text("// %s sha256 %s (tests/test_d3d12_actor_motion_shaders.py --write)\n%s" % (source.name, digest, made),
                          encoding="utf-8", newline="\n")
    held = header.read_text(encoding="utf-8")
    if digest not in held.splitlines()[0]:
        raise SystemExit(f"FAIL: {header.name} is of another {source.name}: run this with --write")
    words = [int(x, 16) for x in re.findall(r"0x([0-9a-f]{8})", held.split("{", 1)[1])]
    if len(words) < 100 or words[0] != 0x07230203:
        raise SystemExit(f"FAIL: {header.name} holds no SPIR-V")
    block = re.search(r"uniform P \{(.*?)\}", text, re.S)[1]
    pushed.add(re.sub(r"//.*", "", block).replace("\n", " ").replace(" ", ""))
if len(pushed) != 1:
    raise SystemExit("FAIL: the two stages read other push constants")
print("PASS: actor motion's shaders are their sources'")

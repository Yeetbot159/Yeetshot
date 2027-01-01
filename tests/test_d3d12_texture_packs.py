"""Texture packs on the Direct3D 12 back end (gpu/d3d12/d3d_texture_packs_plan.h, d3d_texture_packs.cpp): a mod's images in place of the
game's textures, which only the Vulkan back end drew:
- which formats an image stands for, and the view it is sampled by;
- its levels, halved to the largest side a console holds, an sRGB image's averaged as light;
- its blocks (BC1, BC3, BC4, BC5), read back as a GPU reads them;
- the memory: on a console no more than RX_D3D12_TEX_PACKS_MB (96) of them, and none decoded without the room for it;
- where the back end takes them: a draw's or a dispatch's textures, never a copy's or an upscaler's, and never the GPU's own content.
tests/test_d3d12_texture_packs.cpp has the checks. No GPU, driver or game file (xbox/app/test/test_renderer.cpp draws with some):

python -I -B tests/test_d3d12_texture_packs.py [--cxx g++]
"""
import argparse
from pathlib import Path
import re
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
D3D12 = ROOT / "gpu/d3d12"
text = {n: (D3D12 / n).read_text(encoding="utf-8") for n in ("d3d_texture.cpp", "d3d_draw.cpp", "d3d_texture_packs.cpp")}

# (the numbers of dxgiformat.h, which is not on every machine)
FORMATS = """
UNKNOWN=0 R16G16B16A16_FLOAT=10 R10G10B10A2_UNORM=24 R11G11B10_FLOAT=26 R8G8B8A8_TYPELESS=27 R8G8B8A8_UNORM=28
R8G8B8A8_UNORM_SRGB=29 R8G8B8A8_UINT=30 R8G8B8A8_SNORM=31 R32_FLOAT=41 R8G8_UNORM=49 R16_UNORM=56 R8_UNORM=61
BC1_TYPELESS=70 BC1_UNORM=71 BC1_UNORM_SRGB=72 BC2_UNORM=74 BC2_UNORM_SRGB=75 BC3_TYPELESS=76 BC3_UNORM=77
BC3_UNORM_SRGB=78 BC4_TYPELESS=79 BC4_UNORM=80 BC5_TYPELESS=82 BC5_UNORM=83 BC5_SNORM=84 B5G6R5_UNORM=85
B5G5R5A1_UNORM=86 B8G8R8A8_UNORM=87 B8G8R8A8_UNORM_SRGB=91 BC6H_UF16=95 BC7_UNORM=98 BC7_UNORM_SRGB=99
B4G4R4A4_UNORM=115
"""


def order(cut, what, *parts):
    at = -1
    for part in parts:
        at = cut.find(part, at + 1)
        if at < 0:
            sys.exit(f"{what}: no {part!r} after the one before it")


texture = text["d3d_texture.cpp"]
order(block(texture, "bool texture_srv(const nvn_tex* t, const nvn_view* v, D3D12_SRV_DIMENSION dim, D3D12_CPU_DESCRIPTOR_HANDLE at, int id,"),
      "texture_srv", "if (!tex_refresh(x)) return false;", "if (drawn && packs_on() && pack_srv(x, t, v, vf, dim, at)) return true;", "flat_wanted(")
order(block(texture, "bool pack_srv(Tex* x,"), "pack_srv", "if (x->gpu_wrote) {", "pack_let_go(x->pack);", "return false;", "x->layers != 1",
      "pack_image(x->pack", "vf.swap_rb = false;", "packs::pack_mapping(mapping(t->d, v, vf), as.channels)")
order(block(texture, "bool tex_refresh(Tex* x) {"), "tex_refresh", "x->upload_gen = x->checked_gen = gen;", "x->uploads++;")
order(block(texture, "void textures_frame(int64_t present) {"), "textures_frame", "packs_frame(hlevel);", "tex_bytes + packs_held()")
# (one caller alone says that a shader of the game's samples the texture)
told = [(f.name, c) for f in sorted(D3D12.glob("*.cpp")) for c in re.findall(r"\btexture_srv\([^;{]*, true\);", f.read_text(encoding="utf-8"))]
if len(told) != 1 or told[0][0] != "d3d_draw.cpp":
    sys.exit(f"texture_srv with a pack's images: {told}, not d3d_draw.cpp's texture_view alone")
block(text["d3d_draw.cpp"], "bool texture_view(").index(told[0][1])
module = text["d3d_texture_packs.cpp"]
order(block(module, "PackImage* next_image(uint32_t* side) {"), "next_image", "decoded_bytes >= most().decoded", "packs::side_now(", "if (!*side) return nullptr;",
      "packs::one_more(images.bytes(), most())", "return nullptr;")
thread = block(module, "void decode_thread() {")
if "img->" in thread[thread.index("if (said"):]:
    sys.exit("decode_thread: an image is read after the lock is let go, when the replay may have freed it")
order(block(module, "bool texture_made(PackImage& img) {"), "texture_made", "memory_room(", "CreateCommittedResource(")

with tempfile.TemporaryDirectory() as d:
    (Path(d) / "dxgiformat.h").write_text("#pragma once\nenum DXGI_FORMAT {" + ", ".join("DXGI_FORMAT_" + f for f in FORMATS.split()) + "};\n", encoding="utf-8")
    exe = Path(d) / "t.exe"
    made = subprocess.run([a.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", d, "-I", str(D3D12), str(ROOT / "tests/test_d3d12_texture_packs.cpp"),
                           "-o", str(exe)], capture_output=True, text=True)
    if made.returncode:
        sys.exit(made.stdout + made.stderr)
    ran = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(ran.stdout)
    if ran.returncode:
        sys.exit(ran.stderr or 1)
print("Direct3D 12 texture packs: ok")

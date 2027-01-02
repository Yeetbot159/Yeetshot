"""Direct3D 12 on a Series S: what the renderer must do for the game to be seen and not only heard, read from its source (no GPU,
driver or game file). The console gives an app feature level 11_0, shader model 6.4 and no GPU upload heap, and shows the picture
through a composition swapchain:
- the swapchain is resized with the flags it was made with (others fail ResizeBuffers, and nothing is ever presented);
- the device falls back to feature level 11_0;
- heap indexing is asked of the root signature only from shader model 6.6 on, and below it a table takes its place: in the root
  signatures, set whenever one is, and in the shaders, with the real DXIL hash;
- the storage ring and the guest page table do not need a GPU upload heap;
- whoever takes a pool opened in parts says how many bytes it needs in one piece (a mesh draw's arguments among them);
- a renderer that did not start is said on the screen.

python -I -B tests/test_d3d12_xbox.py
"""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


def need(ok, what):
    if not ok:
        raise SystemExit(what)


present = read("gpu/d3d12/d3d_present.cpp")
flags = block(present, "UINT swap_flags(bool proxy) {")
need("if (uwp) return 0;" in flags, "d3d_present.cpp: swap_flags gives the Xbox's composition swapchain flags")
need(len(re.findall(r"d\.Flags = (?!swap_flags\()", present)) == 0, "d3d_present.cpp: a swapchain made without swap_flags")
resize = block(present, "bool swap_resize(UINT w, UINT h, DXGI_FORMAT f) {")
need(re.search(r"ResizeBuffers\([^;]*swap_flags\(", resize), "d3d_present.cpp: swap_resize does not use swap_flags")
failed = resize[resize.index("ResizeBuffers"):resize.index("return false")]
need("buffers_get()" in failed, "d3d_present.cpp: a resize that failed leaves no buffers to present")

device = read("gpu/d3d12/d3d_device.cpp")
need(device.index("D3D_FEATURE_LEVEL_12_0, IID") < device.index("D3D_FEATURE_LEVEL_11_0, IID"),
     "d3d_device.cpp: no device of feature level 11_0 where 12_0 is refused")
fake, indexed = device.index('getenv("RX_D3D12_FAKE_SHADER_MODEL")'), device.index("heap_indexed = dev.caps.shader_model_minor >= 6;")
need(fake < indexed, "d3d_device.cpp: heap_indexed is read before the shader model is known")

draw = read("gpu/d3d12/d3d_draw.cpp")
root = block(draw, "ID3D12RootSignature* make_root(bool compute) {")
uses = [line for line in root.splitlines() if "HEAP_DIRECTLY_INDEXED" in line]
need(uses and all("if (dev.caps.heap_indexed)" in line for line in uses),
     "d3d_draw.cpp: make_root asks for heap indexing below shader model 6.6")
need("if (!dev.caps.heap_indexed) {" in root and "kPointerSpace" in root, "d3d_draw.cpp: make_root has no table for guest pointers")
for kind in ("Graphics", "Compute"):
    use = block(draw, "void %s_root_use(ID3D12GraphicsCommandList* l) {" % kind.lower())
    need("Set%sRootDescriptorTable(" % kind in use, "d3d_draw.cpp: the %s root is set without the pointers' table" % kind.lower())
    need(draw.count("Set%sRootSignature(" % kind) == 1, "d3d_draw.cpp: a %s root signature set past %s_root_use" % (kind, kind.lower()))
heap = block(draw, "D3D12_HEAP_PROPERTIES shared_heap() {")
need("D3D12_HEAP_TYPE_CUSTOM" in heap and "D3D12_MEMORY_POOL_L0" in heap, "d3d_draw.cpp: shared_heap needs a GPU upload heap")
need(draw.count("= shared_heap();") == 2, "d3d_draw.cpp: the storage ring or the page table is not in shared_heap's memory")


def arguments(text, name):
    """How many arguments each call of name in text has (commas inside brackets of their own are not between two of them)."""
    counts = []
    for call in re.finditer(r"\b%s\(" % name, text):
        depth, commas, at = 1, 0, call.end()
        while depth:
            depth += {"(": 1, ")": -1}.get(text[at], 0)
            commas += text[at] == "," and depth == 1
            at += 1
        counts.append(commas + 1)
    return counts


calls = arguments(re.sub(r"//[^\n]*", "", draw), "inplace_buffer")
need(len(calls) >= 4 and all(n >= 4 for n in calls),
     "d3d_draw.cpp: inplace_buffer is not told how many bytes are needed: a pool opened in parts may end inside them")
need("inplace_buffer(a.ibuf, &at, &avail, indirect::kIndexRoom)" in draw,
     "d3d_draw.cpp: an indirect draw's indices end where the open part of their pool does")

shader = read("gpu/d3d12/d3d_shader.cpp")
to_dxil = block(shader, "bool to_dxil(const std::vector<uint32_t>& spirv, dxil_spirv_shader_stage stage, Stage& st, std::string& why) {")
need(to_dxil.index("pointers_to_table(") < to_dxil.index("m.convert("), "d3d_shader.cpp: pointers reach Mesa below shader model 6.6")
need(to_dxil.index("dxil.data() + 4, 1, 16") < to_dxil.index("dxil_hash("), "d3d_shader.cpp: the BYPASS hash is kept below 6.6")
stamped = re.search(r"^STAMPED = \((.*?)\)", read("gpu/d3d12/build.py"), re.M | re.S).group(1)
for name in ("d3d_pointer_table.h", "d3d_dxil_hash.h"):
    need(name in stamped, "build.py: %s is not stamped: the program cache would keep shaders made without it" % name)

# (the Fog page: the snapshot kept, applied at each present, and no import the console may lack)
api, fog = read("gpu/d3d12/d3d_api.cpp"), read("gpu/d3d12/d3d_fog.cpp")
need("return settings_taken(now, at_start);" in api, "d3d_api.cpp: the game's settings snapshot is dropped, so the Fog page does nothing")
shown = block(api, "void api_present(const nvn_tex* t, const int crop[4]) {")
need("fog_present();" in shown and shown.index("fog_present();") < shown.index("present(t, crop);"),
     "d3d_api.cpp: the fog's settings are not applied at the present")
need(fog.index("#define WriteProcessMemory") < fog.index('#include "../vk/settings/fog_settings.h"'),
     "d3d_fog.cpp: WriteProcessMemory is imported: the renderer would not load on a console without it")

need("hos_uwp->message(" in read("host/uwp/display_uwp.c").split("the renderer did not start")[1][:400],
     "display_uwp.c: a renderer that did not start is not said on the screen")
print("the Direct3D 12 renderer draws and presents within a Series S's limits")

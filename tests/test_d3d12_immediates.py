"""A mesh draw's header and an indirect draw's 1s are the same words on a driver without WriteBufferImmediate (d3d_draw.cpp
Immediates): copied from the template there, written by the command processor elsewhere. And the breadcrumbs, which are written
with it alone, are off without it. The struct is taken from the source and run over made-up buffers."""
import os
import re
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read(name):
    with open(os.path.join(ROOT, "gpu", "d3d12", name), encoding="utf-8") as f:
        return f.read()


draw = read("d3d_draw.cpp")
struct = re.search(r"^struct Immediates \{.*?^\};", draw, re.S | re.M).group(0)
template = re.search(r"^constexpr uint32_t kHeaderTemplate\[10\].*$", draw, re.M).group(0)
ones_at = re.search(r"^constexpr uint64_t kOnesAt = \d+;", draw, re.M).group(0)

PROGRAM = """
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
typedef unsigned UINT;
typedef uint64_t D3D12_GPU_VIRTUAL_ADDRESS;
struct D3D12_WRITEBUFFERIMMEDIATE_PARAMETER { uint64_t Dest; uint32_t Value; };
struct ID3D12Resource {
    uint32_t w[64];
    uint64_t GetGPUVirtualAddress() { return (uint64_t)(uintptr_t)w; }
};
template <class T> struct Ref { T* p; T* get() const { return p; } };
int immediates, copied;
struct ID3D12GraphicsCommandList {
    void WriteBufferImmediate(UINT n, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER* w, const void*) {
        immediates++;
        for (UINT i = 0; i < n; i++) *(uint32_t*)(uintptr_t)w[i].Dest = w[i].Value;
    }
    void CopyBufferRegion(ID3D12Resource* to, uint64_t at, ID3D12Resource* from, uint64_t off, uint64_t bytes) {
        copied++;
        memcpy((char*)to->w + at, (char*)from->w + off, bytes);
    }
};
ID3D12GraphicsCommandList* list6(ID3D12GraphicsCommandList* l) { return l; }
void list_copied() {}
struct { struct { bool write_immediate; } caps; } dev;
struct { Ref<ID3D12Resource> consts; } fb;
constexpr uint32_t kBatchSlots = 4;
namespace Shader::Backend::SPIRV { constexpr uint32_t MESH_FALLBACK_HEADER_WORDS = 8; }
%s
%s
%s
int main() {
    ID3D12Resource consts{}, out[2][2];
    memcpy(consts.w, kHeaderTemplate, sizeof kHeaderTemplate);
    fb.consts.p = &consts;
    memset(out, 0xcd, sizeof out);
    for (int with = 0; with < 2; with++) {
        dev.caps.write_immediate = with;
        static Immediates im;
        ID3D12GraphicsCommandList l;
        im.header(&out[with][0]), im.ones(&out[with][1], 48), im.send(&l);
        im.send(&l);   // (nothing is left to send twice)
        if (!with && (immediates || copied != 3)) return printf("without it: %%d immediate, %%d copies\\n", immediates, copied), 1;
    }
    if (immediates != 1 || copied != 3) return printf("with it: %%d immediate, %%d copies\\n", immediates, copied), 1;
    if (memcmp(out[0], out[1], sizeof out[0])) return puts("the two routes write different words"), 1;
    const uint32_t* a = out[0][1].w + 12;   // (the counts, copied in by the draw itself, are left alone)
    if (a[0] != 0xcdcdcdcd || a[1] != 1 || a[2] != 1 || a[3] != 0xcdcdcdcd || a[4] != 1 || a[5] != 1) return puts("the 1s"), 1;
    return 0;
}
""" % (template, ones_at, struct)

with tempfile.TemporaryDirectory() as d:
    src, exe = os.path.join(d, "t.cpp"), os.path.join(d, "t")
    with open(src, "w", encoding="utf-8") as f:
        f.write(PROGRAM)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-o", exe, src], check=True)
    r = subprocess.run([exe], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout

make = re.search(r"^void crumbs_make\(.*?^\}", read("d3d_crumbs.cpp"), re.S | re.M).group(0)
assert -1 < make.find("!dev.caps.write_immediate") < make.find("crumbs_on = true"), "the breadcrumbs ask for WriteBufferImmediate"
device = read("d3d_device.cpp")
assert -1 < device.find("dev.caps.write_immediate =") < device.find("    diag_device_made();"), "asked before the breadcrumbs are made"
print("ok")

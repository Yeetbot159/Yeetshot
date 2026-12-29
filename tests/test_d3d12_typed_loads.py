"""Direct3D 12: a storage image of a format the device's own word covers is bound, whatever is said of the format alone.

A Series S has TypedUAVLoadAdditionalFormats, and its R16G16B16A16_FLOAT images were "not bound: no typed UAV of that format here"
(issue 30). Direct3D promises the loads of a fixed list of formats with that cap; gpu/d3d12/d3d_texture.cpp uav_support, cut from its
source, over a device that denies them:
- with the cap the list's formats load, those outside it when the driver says so, or when it denies the list's too (its word is
  worth nothing then: a Series S's);
- without the cap nothing is added, and a format with no typed UAV gets no loads;
- a removed device is not remembered as one without formats.
No GPU, driver or game file:

python -I -B tests/test_d3d12_typed_loads.py [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()
SOURCE = (ROOT / "gpu" / "d3d12" / "d3d_texture.cpp").read_text(encoding="utf-8")
LISTED = [f"R32G32B32A32_{t}" for t in ("FLOAT", "UINT", "SINT")] + [f"R16G16B16A16_{t}" for t in ("FLOAT", "UINT", "SINT")] + \
    [f"R8G8B8A8_{t}" for t in ("UNORM", "UINT", "SINT")] + [f"R16_{t}" for t in ("FLOAT", "UINT", "SINT")] + \
    [f"R8_{t}" for t in ("UNORM", "UINT", "SINT")]
OTHERS = ["R16G16_FLOAT", "R11G11B10_FLOAT", "R32_FLOAT", "R16G16B16A16_UNORM"]
TEST = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#define NEED(x) do { if (!(x)) { printf("FAIL: line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define FAILED(h) ((h) < 0)
#define SUCCEEDED(h) ((h) >= 0)
using HRESULT = int32_t;
constexpr HRESULT DXGI_ERROR_DEVICE_REMOVED = (HRESULT)0x887a0005;
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, @@FORMATS@@ };
enum { D3D12_FORMAT_SUPPORT1_NONE = 0, D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW = 1, D3D12_FORMAT_SUPPORT2_NONE = 0,
       D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE = 1, D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD = 2, D3D12_FEATURE_FORMAT_SUPPORT = 0 };
struct D3D12_FEATURE_DATA_FORMAT_SUPPORT { DXGI_FORMAT Format; int Support1, Support2; };
int one = 1, two = 1, promised = 0;   // (promised: said of R16G16B16A16_FLOAT besides)
HRESULT gone = 0;
struct Device {
    HRESULT CheckFeatureSupport(int, D3D12_FEATURE_DATA_FORMAT_SUPPORT* f, size_t) { f->Support1 = one, f->Support2 = two | (f->Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? promised : 0); return gone; }
    HRESULT GetDeviceRemovedReason() { return gone; }
} device;
struct { Device* dev = &device; struct { bool typed_loads = false; } caps; } dev;
bool device_ok(HRESULT, const char*) { return false; }
template <class... A> void logf(const char*, A...) {}
@@ENUM@@
@@LIST@@
namespace n0 { @@SUPPORT@@ }
namespace n1 { @@SUPPORT@@ }
namespace n2 { @@SUPPORT@@ }
namespace n3 { @@SUPPORT@@ }
namespace n4 { @@SUPPORT@@ }
int main() {
    const DXGI_FORMAT listed[] = {@@LISTED@@}, others[] = {@@OTHERS@@};
    for (DXGI_FORMAT f : listed) NEED(n0::uav_support(f) == (kUavView | kUavStore));                // (no cap: the driver's word)
    dev.caps.typed_loads = true;
    for (DXGI_FORMAT f : listed) NEED(n1::uav_support(f) == (kUavView | kUavStore | kUavLoad));
    for (DXGI_FORMAT f : others) NEED(n1::uav_support(f) == (kUavView | kUavStore | kUavLoad));     // (it denies the promised ones)
    promised = 2;
    for (DXGI_FORMAT f : others) NEED(n4::uav_support(f) == (kUavView | kUavStore));                // (it does not: its word)
    promised = 0;
    two = 3;
    for (DXGI_FORMAT f : others) NEED(n2::uav_support(f) == (kUavView | kUavStore | kUavLoad));
    one = two = 0;
    for (DXGI_FORMAT f : listed) NEED(n3::uav_support(f) == 0);                                     // (no typed UAV at all)
    NEED(n3::uav_support(DXGI_FORMAT_UNKNOWN) == 0);
    gone = DXGI_ERROR_DEVICE_REMOVED;
    NEED(n3::uav_support(DXGI_FORMAT_R16G16_FLOAT) == 0);
    gone = 0, one = 1, two = 3;
    NEED(n3::uav_support(DXGI_FORMAT_R16G16_FLOAT) == (kUavView | kUavStore | kUavLoad));           // (asked again)
    puts("ok");
}
'''


def names(formats):
    return ", ".join("DXGI_FORMAT_" + f for f in formats)


enum = next(line for line in SOURCE.splitlines() if line.startswith("enum : uint32_t { kUavView"))
for key, text in (("FORMATS", names(LISTED + OTHERS)), ("ENUM", enum), ("LIST", block(SOURCE, "bool loads_with_the_cap(DXGI_FORMAT f)")),
                  ("SUPPORT", block(SOURCE, "uint32_t uav_support(DXGI_FORMAT f)")), ("LISTED", names(LISTED)), ("OTHERS", names(OTHERS))):
    TEST = TEST.replace(f"@@{key}@@", text)
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / "t.cpp", Path(d) / "t.exe"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", str(src), "-o", str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    if r.returncode or "ok" not in r.stdout:
        raise SystemExit(r.stdout + r.stderr)
print("PASS: the formats Direct3D promises typed loads of are storage images, the others by the driver's word")

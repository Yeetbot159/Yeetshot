"""The Direct3D 12 back end's shots (gpu/d3d12/d3d_shot.h, d3d_present.cpp shots_take): a mod's gfx.screenshot, which answered null there, and the
control bridge's:
- the PNG, read back by Python's own inflate and checksums: every pixel, of each format a picture is presented in;
- it is made a row at a time, and one picture is read back at once: shots keep no more than one copy of it, in the console's 5 GB;
- who waits for what: as many as are kept, the first present after the one asked for, none forgotten while one is written;
- a mod's ask reaches them, and takes no lock of the replay's.
No GPU, driver or game file (xbox/app/test/test_renderer.cpp takes real ones):

python -I -B tests/test_d3d12_shot.py [--cxx g++]
"""
import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

CPP = r"""
#include "d3d_shot.h"
#include <cstdlib>
#include <new>
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
static size_t largest = 0;   // (of one allocation)
void* operator new(size_t n) { largest = std::max(largest, n); if (void* p = std::malloc(n)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
using namespace d3d;
static void picture(const char* path, uint32_t w, uint32_t h, DXGI_FORMAT f, uint32_t bytes) {
    std::vector<uint8_t> px((size_t)w * h * bytes);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* const p = px.data() + ((size_t)y * w + x) * bytes;
            const uint32_t r = x % 256, g = y % 256, b = (x * 7 + y) % 256;
            const auto half = [](uint32_t v) { return (uint16_t)(v == 0 ? 0 : v == 255 ? 0x4200 : v == 128 ? 0x3804 : 0xBC00); };   // (3, 0.502, -1)
            if (f == DXGI_FORMAT_R16G16B16A16_FLOAT) { const uint16_t v[4] = {half(r), half(g), half(b), 0}; std::memcpy(p, v, 8); }
            else if (f == DXGI_FORMAT_R10G10B10A2_UNORM) { const uint32_t v = (r << 2 | 3) | (g << 2) << 10 | (b << 2 | 1) << 20; std::memcpy(p, &v, 4); }
            else if (f == DXGI_FORMAT_B8G8R8A8_UNORM) p[0] = (uint8_t)b, p[1] = (uint8_t)g, p[2] = (uint8_t)r, p[3] = 9;
            else p[0] = (uint8_t)r, p[1] = (uint8_t)g, p[2] = (uint8_t)b, p[3] = 9;
        }
    FILE* const out = std::fopen(path, "wb");
    CHECK(out);
    largest = 0;
    CHECK(png_write(out, w, h, [&](uint32_t y, uint8_t* to) { row_rgb(px.data() + (size_t)y * w * bytes, w, f, to); }));
    const int fc = std::fclose(out);
#ifdef _WIN32
    CHECK(!fc && largest <= 65535 + 64);   // (a row, a block, and the MSVC STL allocator's small overhead)
#else
    CHECK(!fc && largest <= 65535);   // (a row, and a block)
#endif
}
int main(int, char** argv) {
    const std::string to = argv[1];
    picture((to + "/rgba.png").c_str(), 1280, 720, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    picture((to + "/bgra.png").c_str(), 300, 73, DXGI_FORMAT_B8G8R8A8_UNORM, 4);     // (65,773 bytes: just past one block)
    picture((to + "/ten.png").c_str(), 1, 1, DXGI_FORMAT_R10G10B10A2_UNORM, 4);
    picture((to + "/half.png").c_str(), 256, 256, DXGI_FORMAT_R16G16B16A16_FLOAT, 8);
    picture((to + "/even.png").c_str(), 1456, 15, DXGI_FORMAT_R8G8B8A8_UNORM, 4);    // (65,535 bytes: one block whole)
    FILE* const none = std::tmpfile();
    CHECK(none && !png_write(none, 0, 4, [](uint32_t, uint8_t*) {}) && !png_write(none, 65536, 16384, [](uint32_t, uint8_t*) {}));
    std::fclose(none);

    ShotQueue q;
    const auto ask = [&](const char* path, int64_t after) { return q.ask({path, after, nullptr, nullptr}); };
    CHECK(ask("a", 5) && ask("b", 5) && ask("c", 7));
    CHECK(q.take(5, true).empty());                             // (the present asked after is not it)
    std::vector<Shot> due = q.take(6, true);
    CHECK(due.size() == 2 && due[0].path == "a" && due[1].path == "b");
    CHECK(ask("d", 7) && q.take(8, true).empty());              // (the picture of 6 is being written: one copy at once)
    q.written();
    due = q.take(9, true);
    CHECK(due.size() == 2 && due[0].path == "c" && due[1].path == "d");
    CHECK(ask("e", 9) && q.take(10, false).size() == 1);        // (a present with no picture answers them, written or not)
    q.written();
    CHECK(q.take(11, true).empty() && ask("f", 11) && q.take(12, true).size() == 1);   // (an empty take leaves nothing to wait for)
    for (size_t i = 0; i < ShotQueue::kMost; i++) CHECK(ask("g", 12));
    CHECK(!ask("h", 12) && ShotQueue::kMost == 16);
    return 0;
}
"""
FORMATS = {"UNKNOWN": 0, "R16G16B16A16_FLOAT": 10, "R10G10B10A2_UNORM": 24, "R8G8B8A8_UNORM": 28, "B8G8R8A8_UNORM": 87, "B8G8R8A8_UNORM_SRGB": 91}


def png(path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"{path.name}: no PNG"
    at, chunks = 8, []
    while at < len(data):
        n, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + n]
        assert struct.unpack(">I", data[at + 8 + n:at + 12 + n])[0] == zlib.crc32(kind + body), f"{path.name}: {kind}'s checksum"
        chunks.append((kind, body))
        at += 12 + n
    assert [k for k, _ in chunks] == [b"IHDR", b"IDAT", b"IEND"], f"{path.name}: {[k for k, _ in chunks]}"
    w, h, *kind = struct.unpack(">IIBBBBB", chunks[0][1])
    assert kind == [8, 2, 0, 0, 0], f"{path.name}: not 8-bit RGB"
    inflate = zlib.decompressobj()
    raw = inflate.decompress(chunks[1][1])   # (its Adler-32 is checked too)
    assert inflate.eof and not inflate.unused_data and len(raw) == h * (w * 3 + 1), f"{path.name}: {len(raw)} bytes of pixels"
    return w, h, raw


def seen(path, size, value=lambda v: v):
    w, h, raw = png(path)
    assert (w, h) == size, f"{path.name}: {w}x{h}"
    for y in range(h):
        row = b"\0" + bytes(value(v) for x in range(w) for v in (x % 256, y % 256, (x * 7 + y) % 256))
        assert raw[y * len(row):(y + 1) * len(row)] == row, f"{path.name}: row {y} differs"


present = (ROOT / "gpu/d3d12/d3d_present.cpp").read_text(encoding="utf-8")
api = (ROOT / "gpu/d3d12/d3d_api.cpp").read_text(encoding="utf-8")
if "return shot(path, -1, done, ctx);" not in block(api, "int api_shot_full("):
    sys.exit("a mod's gfx.screenshot does not reach the shots")
if "replay_mu" in block(present, "int shot(const char* path,"):
    sys.exit("asking for a shot waits for the replay, which the game's thread would do with it")
take = block(present, "std::function<void()> shots_take(")
if not 0 < take.find("shots.take(number, true)") < take.find("shots.written()") < take.find("memory_room(") < take.find("CreateCommittedResource("):
    sys.exit("a shot's copy is not one at a time, or asks for no room under the console's limit")

with tempfile.TemporaryDirectory() as d:
    (Path(d) / "dxgiformat.h").write_text("#pragma once\nenum DXGI_FORMAT {" + ", ".join(f"DXGI_FORMAT_{k}={v}" for k, v in FORMATS.items()) + "};\n", encoding="utf-8")
    (Path(d) / "t.cpp").write_text(CPP, encoding="utf-8")
    exe = Path(d) / "t.exe"
    made = subprocess.run([a.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", d, "-I", str(ROOT / "gpu/d3d12"), str(Path(d) / "t.cpp"), "-o", str(exe)],
                          capture_output=True, text=True)
    if made.returncode:
        sys.exit(made.stdout + made.stderr)
    ran = subprocess.run([str(exe), d], capture_output=True, text=True)
    if ran.returncode:
        sys.exit(ran.stdout + ran.stderr)
    seen(Path(d) / "rgba.png", (1280, 720))
    seen(Path(d) / "bgra.png", (300, 73))
    seen(Path(d) / "ten.png", (1, 1))
    seen(Path(d) / "even.png", (1456, 15))
    seen(Path(d) / "half.png", (256, 256), lambda v: {128: 128, 255: 255}.get(v, 0))
print("Direct3D 12 shots: ok")

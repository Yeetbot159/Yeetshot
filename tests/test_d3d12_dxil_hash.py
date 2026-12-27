"""Direct3D 12: gpu/d3d12/d3d_dxil_hash.h writes a DXIL container's real hash, for a runtime that refuses the BYPASS value (a
Series S's may). Compiles the header and compares it with the hash worked out here, for every length of the last block, and with
two hashes written down (the same code's shaders matched those Microsoft's dxil.dll signed, every last block's length that a
container has). No GPU, driver or game file:

python -I -B tests/test_d3d12_dxil_hash.py [--cxx g++]
"""
import argparse
import math
from pathlib import Path
import struct
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--cxx", default="g++")
a = p.parse_args()

PROGRAM = r"""
#include "d3d_dxil_hash.h"
#include <cstdio>
#include <vector>
int main() {
    for (size_t n = 32; n < 32 + 200; n++) {
        std::vector<uint8_t> d(n);
        for (size_t i = 0; i < n; i++) d[i] = (uint8_t)(i * 7 + n);
        memcpy(d.data(), "DXBC", 4);
        if (!d3d::dxil_hash(d.data(), n)) return 1;
        for (int i = 0; i < 16; i++) printf("%02x", d[4 + i]);
        printf("\n");
        if (memcmp(d.data(), "DXBC", 4) || d[20] != (uint8_t)(20 * 7 + n)) return 2;   // (nothing else is written)
    }
    uint8_t other[64] = {'M', 'Z'}, small[20] = {'D', 'X', 'B', 'C'};
    return d3d::dxil_hash(other, sizeof other) || d3d::dxil_hash(small, sizeof small) ? 3 : 0;
}
"""

K = [int(abs(math.sin(i + 1)) * 2 ** 32) & 0xFFFFFFFF for i in range(64)]
GOLD_32, GOLD_140 = "e3df908c95b94e13930665e80b510b37", "15f6764b8f691f33df01284964454cdc"
R = [7, 12, 17, 22] * 4 + [5, 9, 14, 20] * 4 + [4, 11, 16, 23] * 4 + [6, 10, 15, 21] * 4


def md5_block(state, block):
    w = struct.unpack("<16I", block)
    x, y, z, t = state
    for i in range(64):
        f, g = [((y & z) | (~y & t), i), ((t & y) | (~t & z), (5 * i + 1) % 16), (y ^ z ^ t, (3 * i + 5) % 16),
                (z ^ (y | (~t & 0xFFFFFFFF)), 7 * i % 16)][i // 16]
        v = (x + f + K[i] + w[g]) & 0xFFFFFFFF
        x, t, z, y = t, z, y, (y + (v << R[i] | v >> (32 - R[i]))) & 0xFFFFFFFF
    return [(m + n) & 0xFFFFFFFF for m, n in zip(state, (x, y, z, t))]


def expected(container):
    data = container[20:]
    state = [0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476]
    whole = len(data) // 64 * 64
    for i in range(0, whole, 64):
        state = md5_block(state, data[i:i + 64])
    rest = data[whole:] + b"\x80"
    ends = struct.pack("<I", len(data) * 8), struct.pack("<I", len(data) * 2 | 1)
    if len(rest) > 56:
        state = md5_block(state, rest.ljust(64, b"\0"))
        rest = b""
    return struct.pack("<4I", *md5_block(state, ends[0] + rest.ljust(56, b"\0") + ends[1])).hex()


with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / "t.cpp").write_text(PROGRAM, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "d3d12"), str(d / "t.cpp"),
                    "-o", str(d / "t.exe")], check=True)
    r = subprocess.run([str(d / "t.exe")], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("d3d_dxil_hash.h: the test program ended with %d" % r.returncode)
got = r.stdout.split()
for n in range(32, 232):
    c = bytearray((i * 7 + n) & 255 for i in range(n))
    c[:4] = b"DXBC"
    if got[n - 32] != expected(bytes(c)):
        raise SystemExit("d3d_dxil_hash.h: a container of %d bytes: %s, not %s" % (n, got[n - 32], expected(bytes(c))))
if (got[0], got[108]) != (GOLD_32, GOLD_140):
    raise SystemExit("d3d_dxil_hash.h: the hashes written down changed: %s %s" % (got[0], got[108]))
print("a DXIL container's hash is the signer's, for every length of its last block")

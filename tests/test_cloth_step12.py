"""HOS_NATIVE_CLOTH's step 12: Object Space Deform's block loop (f_81db9a40, game/crates/cloth/kernels/cloth_skin.cpp) and
Mesh Bone Deform's bone loop (f_81ce6500, game/crates/cloth/kernels/cloth_bones.cpp): their kernels. Nothing here is taken from the game: the values are made up, the test needs no
image.

- The kernels on random calls (the four formats of Object Space Deform; lane 3 plain, the game's (the default NaN, normal
  and huge values) or garbage; odd values anywhere: NaNs quiet and signalling with payloads, infinities, subnormals, the
  edges of the classes; FZ on and off; the status flags already set with and without IOC/OFC/UFC): no flag outside the
  status bits, no store outside the slots (Mesh Bone Deform: lane 3 of each bone's first three columns zero). Object
  Space Deform against a plain model written here (IEEE float operations in the routine's operand order) where every
  value is plain. Built four ways (this CPU, x86-64-v2, x86-64 = the plain path only, -ffp-contract=on): one digest of
  the bytes stored and the flags as the interface defines them, so the vector paths and the plain path agree.

The hooks that run these kernels (game/crates/cloth/src) are tested by `cargo test -p cloth`.

python -I -B tests/test_cloth_step12.py [--cxx c++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import native, parse_compiler  # noqa: E402
from cloth_kit import KDIR, supports_x86_64_v2  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

KFIX = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cloth_skin.h"
#include "cloth_bones.h"
#include "cloth_common.hpp"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (trial %d)\n", __LINE__, #x, trial); exit(1); } } while (0)
static int trial;
static uint64_t rs = 0x2545f4914f6cdd1dull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t digest = 1469598103934665603ull;
static void dig(const void *p, size_t n) { for (size_t i = 0; i < n; i++) digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull; }
static const uint32_t ODD[] = {0x7fc00000u, 0xffc00000u, 0x7fc12345u, 0x7f800001u, 0xff812345u, 0x7f800000u, 0xff800000u,
                               0x00000001u, 0x807fffffu, 0x00800000u, 0x80000000u, 0x00000000u, 0x7f7fffffu, 0x5f800000u,
                               0x1f000000u, 0x0d000000u};
static uint32_t odd(void) { return ODD[rnd() % 16]; }
static uint32_t wval(int m) {   /* lane 3: 0 plain, 1 the game's kind, 2 garbage */
    if (m == 0) return fb(rnd() & 1 ? 1.0f : 0.0f);
    if (m == 1) { const uint32_t r = rnd() % 10; return r < 6 ? 0x7fc00000u : r < 8 ? fb(unit() * 50.0f - 25.0f) : 0x5e000000u + (rnd() & 0x1ffffff); }
    return rnd() % 3 ? odd() : rnd();
}
static uint32_t fpsr_in(void) { static const uint32_t F[] = {0x10u, 0x9fu, 0x0800009fu, 0x1du, 0x18u}; return F[rnd() % 5]; }
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put16(uint8_t *p, uint32_t v) { const uint16_t h = (uint16_t)v; memcpy(p, &h, 2); }
static uint32_t get16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* ---- Object Space Deform ---- */
enum { NBONE = 24, NOUT = 40 };
static uint8_t bones[64 * NBONE], pos[16 * 8], st[0x100], out[4096];
static long skin_plain, skin_blocks;
/* the routine's vertex in plain IEEE floats, operand order as written */
static void skin_model(int nb, const ClothSkinParams *k, int i, uint32_t r[4]) {
    float p[4], w[4] = {0, 0, 0, 0}, M[4][4];
    for (int q = 0; q < 4; q++) {
        const int32_t z = (int32_t)((uint32_t)k->pos_low[q] | get16(pos + 8 * i + 2 * q) << 16);
        p[q] = (float)z * bf((uint32_t)k->pos_low[3] | get16(pos + 8 * i + 6) << 16);
    }
    if (nb == 4) for (int q = 0; q < 4; q++) w[q] = (float)st[0xa0 + 4 * i + q] * bf(k->weight_scale[q]);
    if (nb == 3) {
        for (int q = 0; q < 3; q++) w[q] = (float)st[0x80 + 3 * i + q] * bf(k->weight_scale[q]);
        w[3] = bf(k->fourth_weight) * bf(k->weight_scale[3]);
    }
    if (nb == 2) for (int q = 0; q < 4; q++) w[q] = (float)st[0x60 + 2 * i + q] * bf(k->weight_scale[q]);
    for (int c = 0; c < 4; c++)
        for (int q = 0; q < 4; q++) {
            float acc = 0;
            for (int j = 0; j < nb; j++) {
                float col;
                memcpy(&col, bones + 64 * get16(st + 0x20 + 2 * (nb * i + j)) + 16 * c + 4 * q, 4);
                acc = nb == 1 ? col : j == 0 ? col * w[0] : acc + col * w[j];
            }
            M[c][q] = acc;
        }
    for (int q = 0; q < 4; q++) {
        const float s1 = nb >= 3 ? M[0][q] * p[0] + M[3][q] : M[3][q] + M[0][q] * p[0];
        const float s2 = M[1][q] * p[1] + s1;
        r[q] = fb(M[2][q] * p[2] + s2);
    }
}
static void skin_trial(int plain) {
    const int nb = 1 + (int)(rnd() % 4), wm = plain ? 0 : (int)(rnd() % 3);
    for (int b = 0; b < NBONE; b++) {
        for (int c = 0; c < 4; c++)
            for (int q = 0; q < 3; q++) put(bones + 64 * b + 16 * c + 4 * q, fb(c == 3 ? unit() * 4000.0f - 2000.0f : unit() * 2.0f - 1.0f));
        for (int c = 0; c < 4; c++) put(bones + 64 * b + 16 * c + 12, c == 3 && wm == 0 ? fb(1.0f) : wval(wm));
    }
    for (int i = 0; i < 16; i++) {
        for (int q = 0; q < 3; q++) put16(pos + 8 * i + 2 * q, rnd());
        put16(pos + 8 * i + 6, fb(unit() * 0.001f + 0.00001f) >> 16);
    }
    for (int i = 0; i < 0x100; i++) st[i] = (uint8_t)rnd();
    for (int i = 0; i < 16; i++) put16(st + 2 * i, rnd() % NOUT);
    for (int i = 0; i < 16 * nb; i++) put16(st + 0x20 + 2 * i, rnd() % NBONE);
    ClothSkinParams k;
    memset(&k, 0, sizeof k);
    for (int q = 0; q < 4; q++) k.pos_low[q] = 0, k.weight_scale[q] = 0x3b800000u;
    k.fourth_weight = 0x3f800000u, k.fz = (int)(rnd() & 1), k.fpsr_in = plain ? 0x10u : fpsr_in();
    if (!plain) {
        if (rnd() % 6 == 0) for (int q = 0; q < 4; q++) k.pos_low[q] = (uint16_t)rnd();
        if (rnd() % 8 == 0) k.weight_scale[rnd() % 4] = rnd() % 2 ? odd() : fb(unit() * 3.0f);
        if (rnd() % 8 == 0) k.fourth_weight = wval(2);
        for (int n = rnd() % 4; n > 0; n--) {
            if (rnd() % 2) put(bones + 4 * (rnd() % (16 * NBONE)), rnd() % 3 ? odd() : (rnd() & 0x80000000u) | (0x00700000u + (rnd() & 0x3fffffu)));
            else put16(pos + 8 * (rnd() % 16) + 6, odd() >> 16);
        }
    }
    ClothSkinBlock b;
    memset(&b, 0, sizeof b);
    b.influences = nb, b.positions = pos, b.record = st, b.bones = bones, b.bone_base = 0, b.out_base = 0;
    b.first = rnd() % 8, b.stride = rnd() % 5 ? 16 : rnd() % 40;
    ClothSkinLast last;
    memset(&last, 0, sizeof last), memset(out, 0x5a, sizeof out);
    b.out = out;
    const uint32_t f = cloth_skin_81db9a40(&k, &b, &last);
    CHECK(!(f & ~0x9fu));
    if (plain) {   /* (every value plain: the IEEE model's bytes, stored in order, and no flag but IXC) */
        uint8_t want[sizeof out];
        memset(want, 0x5a, sizeof want);
        for (int i = 0; i < 16; i++) {
            uint32_t r[4];
            skin_model(nb, &k, i, r);
            memcpy(want + (uint32_t)(b.first + get16(st + 2 * i)) * b.stride, r, 16);
        }
        CHECK(!memcmp(want, out, sizeof want) && (f | 0x10u) == 0x10u);
        skin_plain++;
    }
    const uint32_t seen = k.fpsr_in | f | 0x10u;   /* (the flags as the interface defines them: IXC and those set may be left out) */
    dig(out, sizeof out), dig(&seen, 4);
    skin_blocks++;
}

/* ---- Mesh Bone Deform ---- */
enum { BN = 20, BP = 40 };
static uint8_t bpos[16 * BP], btri[6 * BN + 8], bpairs[4 * BN], brec[64 * BN], bout[64 * BN + 64];
static void bones_trial(int plain) {
    const uint32_t n = 1 + rnd() % BN;
    const int wm = plain ? 0 : (int)(rnd() % 3);
    for (int i = 0; i < BP; i++) {
        for (int q = 0; q < 3; q++) put(bpos + 16 * i + 4 * q, fb(unit() * 20.0f - 10.0f));
        put(bpos + 16 * i + 12, wval(wm));
    }
    for (uint32_t i = 0; i < n; i++) {
        for (int j = 0; j < 3; j++) put16(btri + 6 * i + 2 * j, rnd() % BP);
        put16(bpairs + 4 * i, 64 * i), put16(bpairs + 4 * i + 2, 6 * (rnd() % n));
        for (int q = 0; q < 16; q++) put(brec + 64 * i + 4 * q, fb(unit() * 2.0f - 1.0f));
    }
    if (!plain && rnd() % 4 == 0) put16(btri + 6 * (rnd() % n) + 2, get16(btri + 6 * (rnd() % n)));   /* (two corners alike) */
    if (!plain)
        for (int k = rnd() % 4; k > 0; k--) {
            if (rnd() % 2) put(bpos + 4 * (rnd() % (4 * BP)), rnd() % 3 ? odd() : (rnd() & 0x80000000u) | (0x00700000u + (rnd() & 0x3fffffu)));
            else put(brec + 4 * (rnd() % (16 * n)), odd());
        }
    ClothBonesLast last;
    ClothBonesArgs a;
    memset(&a, 0, sizeof a);
    a.positions = bpos, a.pos_first = 0, a.triangles = btri, a.tri_first = 0, a.pairs = bpairs, a.records = brec;
    a.out_first = 0, a.count = n, a.last = &last;
    for (int q = 0; q < 4; q++) a.centre_weight[q] = fb(0.3f);
    a.t = fb(1.0f), a.fz = (int)(rnd() & 1), a.fpsr_in = plain ? 0x10u : fpsr_in();
    if (!plain && rnd() % 8 == 0) a.centre_weight[3] = wval(2);
    memset(bout, 0x5a, sizeof bout);
    a.out = bout;
    const uint32_t f = cloth_bones_81ce6500(&a);
    CHECK(!(f & ~0x9fu));
    for (uint32_t i = 0; i < n; i++)   /* (each bone's 64 bytes: lane 3 of its first three columns zero) */
        CHECK(get32(bout + 64 * i + 0xc) == 0 && get32(bout + 64 * i + 0x1c) == 0 && get32(bout + 64 * i + 0x2c) == 0);
    for (size_t i = 64 * n; i < sizeof bout; i++) CHECK(bout[i] == 0x5a);   /* (nothing past the last bone) */
    const uint32_t seen = a.fpsr_in | f | 0x10u;
    dig(bout, sizeof bout), dig(&seen, 4);
}

int main(int argc, char **argv) {
    const int trials = argc > 1 ? atoi(argv[1]) : 2000;
    for (trial = 0; trial < trials; trial++) skin_trial(trial % 4 == 0);
    for (trial = 0; trial < trials; trial++) bones_trial(trial % 4 == 0);
    printf("simd %d\nskin %ld %ld\ndigest %016llx\n", KC_SIMD, skin_plain, skin_blocks, (unsigned long long)digest);
    return 0;
}
'''


def kernels(cxx, tmp, trials):
    for k in ("cloth_skin", "cloth_bones"):   # (the guard against fusing, by text)
        t = (KDIR / (k + ".cpp")).read_text(encoding="utf-8") + (KDIR / "cloth_common.hpp").read_text(encoding="utf-8")
        assert "#pragma clang fp contract(off)" in t and "fp-contract=off" in t, k + ": the fp contract pragmas are gone"
    (tmp / "kfix.cpp").write_text(KFIX, encoding="utf-8")
    builds = [("this CPU", native(cxx)), ("x86-64-v2", ["-march=x86-64-v2"]), ("x86-64", ["-march=x86-64"]),
              ("contract on", [*native(cxx), "-ffp-contract=on"])]
    digests = {}
    for name, flags in builds:
        if name == "x86-64-v2" and not supports_x86_64_v2(cxx, tmp):
            print("SKIP: x86-64-v2 (CPU support not established)")
            continue
        if subprocess.run(cxx + flags + ["-x", "c++", "-c", "-o", os.devnull, "-"], input="int x;\n", capture_output=True,
                          text=True).returncode:
            print("SKIP: %s (the compiler does not take %s)" % (name, " ".join(flags)))
            continue
        exe = tmp / ("k_%d%s" % (len(digests), ".exe" if os.name == "nt" else ""))
        srcs = [str(KDIR / "cloth_skin.cpp"), str(KDIR / "cloth_bones.cpp"), str(tmp / "kfix.cpp")]
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(KDIR), "-I", str(tmp)] + flags + srcs + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(trials)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
        out = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
        digests[name] = out["digest"]
        s = out["skin"].split()
        print("PASS: %s (%s): Object Space Deform's and Mesh Bone Deform's kernels on %d trials each (no flag outside the "
              "status bits, no store outside their slots); Object Space Deform the same as the plain model on %s of its %s "
              "blocks" % (name, "vector paths" if out["simd"] == "1" else "the plain path only", trials, s[0], s[1]))
    if len(set(digests.values())) != 1:
        raise SystemExit("FAIL: the builds disagree: %s" % digests)
    print("PASS: every build gives the same bytes (%s)" % ", ".join(digests))



def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    p.add_argument("--trials", type=int, default=2000)
    a = p.parse_args()
    cxx = parse_compiler(a.cxx)
    if not cxx or not shutil.which(cxx[0]):
        print("SKIP: no C++ compiler")
        return
    with tempfile.TemporaryDirectory(prefix="cloth-step12-") as tmp:
        kernels(cxx, Path(tmp), a.trials)


if __name__ == "__main__":
    main()

"""HOS_NATIVE_CLOTH: the sphere collidable's batch kernel f_81c1a240, mode 0 (game/crates/cloth/kernels/cloth_sphere.cpp),
and its sites in the tables (cloth.sphere at the branch into the batch loop, check mode's cloth.sphereRecordsEnd at its
way out).

- The kernel (cloth_sphere_records) on random calls (a cloth around a moving sphere; lane 3 plain, the game's (the default
  NaN, normal and huge values), garbage or, under FZ with frictions up to 3, small normals (2^-126 .. 2^-120); odd values
  anywhere; FZ on and off): built three ways (this CPU, x86-64-v2, x86-64 = plain SSE2; -ffp-contract=off, as the build
  compiles it), the same bytes stored, the same records done and the same reasons in every build. (The kernel has one
  path, with no lane-by-lane one to compare against: a record with a value it cannot take is left to the game's code.) Against a plain model written here (IEEE float operations in SPEC.md's order, the first
  two particles in contact of a group sharing one previous-position store) on the plain trials. By hand: the pair's
  store (the second particle's previous position left as it was), a NaN with a payload in a particle in contact and
  repeated particle numbers each stopping their record before anything of it is stored, another float mode (FPCR) or a
  float status without every cumulative flag stopping the whole call with nothing stored.
The hooks that run these kernels (game/crates/cloth/src) are tested by `cargo test -p cloth`.

python -I -B tests/test_cloth_sphere.py [--cxx c++]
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
from sitecheck import site  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

KFIX = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cloth_sphere.h"
#include "cloth_common.hpp"
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (trial %d)\n", __LINE__, #x, trial); exit(1); } } while (0)
static int trial;
static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
static float unit(void) { return (float)(rnd() & 0xffffff) / 16777216.0f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t digest = 1469598103934665603ull;
static void dig(const void *p, size_t n) { for (size_t i = 0; i < n; i++) digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull; }
static const uint32_t ODD[] = {0x7fc00000u, 0xffc00000u, 0x7fc12345u, 0x7f800001u, 0x7f800000u, 0xff800000u, 0x00000001u,
                               0x807fffffu, 0x00800000u, 0x80000000u, 0x00000000u, 0x7f7fffffu, 0x5f800000u, 0x1f000000u};
static uint32_t wval(int m) {   /* lane 3: 0 plain, 1 the game's, 2 garbage, 3 small normals (or the game's NaN, a zero) */
    if (m == 0) return fb(1.0f);
    if (m == 3) return rnd() % 5 ? (rnd() & 0x80000000u) | (0x00800000u + rnd() % 0x03000000u) : rnd() % 2 ? 0x7fc00000u : 0u;
    if (m == 1) { const uint32_t r = rnd() % 10; return r < 6 ? 0x7fc00000u : r < 8 ? fb(unit() * 50.0f - 25.0f) : 0x5e000000u + (rnd() & 0x1ffffff); }
    return rnd() % 3 ? ODD[rnd() % 14] : rnd();
}
enum { NP = 96, NREC = 5 };
static uint8_t pos[16 * NP], prev[16 * NP], recs[32 * NREC], rad[64 * NREC], fric[64 * NREC];
static ClothSphereArgs K;
static int wm, plain;

/* ---- the plain model (IEEE float, SPEC.md's order; FZ off, no NaN) ------------------------------------------------------ */
static float frsqrte(float x) { return bf(kc::frsqrte_bits(fb(x))); }
static float step(float a, float b) { const double p = (double)a * (double)b; return (float)(3.0 - p) * 0.5f; }
static float invroot(float L) {
    if (L <= bf(0x007fffffu)) return 0.0f;
    const float e0 = frsqrte(L), y1 = e0 * step(L, e0 * e0);
    return y1 * step(L, y1 * y1);
}
static void model(uint8_t *ps, uint8_t *qs) {
    const float cx = bf(K.sphere[0]), cy = bf(K.sphere[1]), cz = bf(K.sphere[2]), rho = bf(K.sphere[3]), dt = bf(K.dt);
    for (int r = 0; r < NREC; r++) {
        uint16_t ix[16];
        memcpy(ix, recs + 32 * r, 32);
        float Pn[16][4], Qn[16][4], G[16][4];
        int hit[16] = {0};
        for (int k = 0; k < 16; k++) {
            float P[4], Q[4], R, F;
            memcpy(P, ps + 16 * ix[k], 16), memcpy(Q, qs + 16 * ix[k], 16);
            memcpy(&R, rad + 64 * r + 4 * k, 4), memcpy(&F, fric + 64 * r + 4 * k, 4);
            const float dx = P[0] - cx, dy = P[1] - cy, dz = P[2] - cz;
            const float sxy = dx * dx + dy * dy, sq = dz * dz + sxy, L = bf(K.eps[k % 4]) + sq;
            const float rr = invroot(L), len = L * rr, pen = (len - rho) - R;
            if (!(pen < 0.0f)) continue;
            hit[k] = 1;
            const float dw = P[3] - rho;
            const float n[4] = {dx * rr, dy * rr, dz * rr, dw * rr};
            const float S[3] = {cx + n[0] * rho, cy + n[1] * rho, cz + n[2] * rho};
            const float e[3] = {P[0] - S[0], P[1] - S[1], P[2] - S[2]};
            const float depth = R - (n[2] * e[2] + (n[0] * e[0] + n[1] * e[1]));
            for (int i = 0; i < 4; i++) Pn[k][i] = P[i] + n[i] * depth;
            const float ax = S[0] - bf(K.body[0]), ay = S[1] - bf(K.body[1]), az = S[2] - bf(K.body[2]);
            const float wx = bf(K.spin[0]), wy = bf(K.spin[1]), wz = bf(K.spin[2]);
            const float V[4] = {bf(K.velocity[0]) + (wy * az - ay * wz), bf(K.velocity[1]) + (wz * ax - az * wx),
                                bf(K.velocity[2]) + (wx * ay - ax * wy), bf(K.velocity[3]) + 0.0f};
            float rel[4];
            for (int i = 0; i < 4; i++) rel[i] = (Pn[k][i] - Q[i]) - V[i] * dt;
            const float dn = (n[0] * rel[0] + n[1] * rel[1]) + n[2] * rel[2];
            for (int i = 0; i < 4; i++) G[k][i] = (rel[i] - n[i] * dn) * F, Qn[k][i] = Q[i] + G[k][i];
        }
        int stq[16] = {0};
        float Qs[16][4];
        for (int g = 0; g < 4; g++) {
            int seen = 0, a = -1;
            for (int l = 0; l < 4; l++) {
                const int k = 4 * g + l;
                if (!hit[k]) continue;
                if (seen == 0) { a = k, stq[k] = 1; memcpy(Qs[k], Qn[k], 16); }
                else if (seen == 1) { for (int i = 0; i < 4; i++) Qs[a][i] = G[k][i] + Qn[a][i]; }
                else { stq[k] = 1; memcpy(Qs[k], Qn[k], 16); }
                seen++;
            }
        }
        for (int k = 0; k < 16; k++) if (hit[k]) memcpy(ps + 16 * ix[k], Pn[k], 16);
        for (int k = 0; k < 16; k++) if (stq[k]) memcpy(qs + 16 * ix[k], Qs[k], 16);
    }
}

/* ---- a random call ----------------------------------------------------------------------------------------------------- */
static float C[3], RHO;
static void make(int odd) {
    wm = plain ? 0 : (int)(rnd() % 4);
    for (int i = 0; i < 3; i++) C[i] = unit() * 4.0f - 2.0f;
    RHO = 0.1f + unit() * 0.4f;
    memset(&K, 0, sizeof K);
    K.sphere[0] = fb(C[0]), K.sphere[1] = fb(C[1]), K.sphere[2] = fb(C[2]), K.sphere[3] = fb(RHO);
    for (int l = 0; l < 4; l++) K.eps[l] = 0x34000000u;   /* (2^-23, the game's) */
    K.dt = fb(1.0f / 60.0f);
    for (int i = 0; i < 3; i++) K.body[i] = fb(C[i] + unit() * 0.2f - 0.1f), K.spin[i] = fb(unit() * 4.0f - 2.0f);
    for (int i = 0; i < 3; i++) K.velocity[i] = fb(unit() - 0.5f);
    K.velocity[3] = plain ? 0 : wval(wm);
    K.fpcr = plain ? 0 : wm == 3 ? 1u << 24 : (rnd() & 1) << 24, K.fpsr = 0x9fu;
    for (int p = 0; p < NP; p++) {
        const float dist = (RHO + 0.03f) * (0.5f + unit());
        float dir[3] = {unit() - 0.5f, unit() - 0.5f, unit() - 0.5f}, nn = 0;
        for (int i = 0; i < 3; i++) nn += dir[i] * dir[i];
        nn = sqrtf(nn) + 1e-6f;
        uint32_t P[4], Q[4];
        for (int i = 0; i < 3; i++) {
            const float x = C[i] + dir[i] / nn * dist;
            P[i] = fb(x), Q[i] = fb(x - (unit() - 0.5f) * 0.02f);
        }
        P[3] = wval(wm), Q[3] = wval(wm);
        memcpy(pos + 16 * p, P, 16), memcpy(prev + 16 * p, Q, 16);
    }
    for (int i = 0; i < NREC; i++) {
        uint16_t ix[16];
        for (int j = 0; j < 16; j++) {
            ix[j] = (uint16_t)((i * 16 + j) % NP);
            const float R = 0.03f, f = wm == 3 ? unit() * 3.0f : unit();
            memcpy(rad + 64 * i + 4 * j, &R, 4), memcpy(fric + 64 * i + 4 * j, &f, 4);
        }
        for (int j = 15; j > 0; j--) { const int s = (int)(rnd() % (unsigned)(j + 1)); const uint16_t x = ix[j]; ix[j] = ix[s], ix[s] = x; }
        memcpy(recs + 32 * i, ix, 32);
    }
    if (odd)
        for (int k = 0, n = 1 + (int)(rnd() % 4); k < n; k++) {
            const uint32_t v = ODD[rnd() % 14];
            uint8_t *where = rnd() % 2 ? pos : prev;
            memcpy(where + 4 * (rnd() % (4 * NP)), &v, 4);
        }
}

static ClothSphereResult call(int n) {
    K.indices = recs, K.radii = rad, K.frictions = fric, K.positions = pos, K.previous = prev, K.records = (uint32_t)n;
    ClothSphereResult r = {0xffffffffu, 0xffffffffu};
    cloth_sphere_records(&K, &r);
    CHECK(r.done <= (uint32_t)n && (r.done == (uint32_t)n) == (r.why == CLOTH_SPHERE_ALL) && r.why <= CLOTH_SPHERE_REPEATED);
    return r;
}

int main(int argc, char **argv) {
    const int trials = argc > 1 ? atoi(argv[1]) : 1000;
    long rec_done = 0, plain_checked = 0, stopped = 0;
    for (trial = 0; trial < trials; trial++) {
        plain = trial % 3 == 0;
        make(!plain && trial % 4 == 1);
        static uint8_t mp[16 * NP], mq[16 * NP];
        memcpy(mp, pos, sizeof mp), memcpy(mq, prev, sizeof mq);
        const ClothSphereResult r = call(NREC);
        const uint32_t o[2] = {r.done, r.why};
        dig(o, sizeof o), dig(pos, sizeof pos), dig(prev, sizeof prev);
        stopped += r.done < NREC;
        if (plain) {   /* the plain model from the same inputs */
            CHECK(r.done == NREC);
            model(mp, mq);
            CHECK(!memcmp(mp, pos, sizeof mp) && !memcmp(mq, prev, sizeof mq));
            rec_done += r.done, plain_checked++;
        }
    }
    /* by hand */
    trial = -1;
    plain = 1, make(0);
    {
        /* a record whose group 0 has particles 0 and 1 in contact, the rest far */
        uint16_t ix[16];
        for (int j = 0; j < 16; j++) ix[j] = (uint16_t)j;
        memcpy(recs, ix, 32);
        for (int j = 0; j < 16; j++) {
            const float P[4] = {C[0] + (j < 2 ? 0.0f : 5.0f), C[1] + 0.01f * (float)(j + 1), C[2], 1.0f};
            memcpy(pos + 16 * j, P, 16);
        }
        static uint8_t q0[16 * NP];
        memcpy(q0, prev, sizeof q0);
        CHECK(call(1).done == 1);
        CHECK(!memcmp(prev + 16, q0 + 16, 16) && memcmp(prev, q0, 16));   /* particle 1's previous position untouched, 0's written */
    }
    {
        plain = 1, make(0), plain = 0;   /* (lane 3 plain: the stops below are the payload's and the repeat's) */
        K.fpcr = 1u << 24;
        static uint8_t p0[16 * NP], q0[16 * NP];
        memcpy(p0, pos, sizeof p0), memcpy(q0, prev, sizeof q0);
        /* a NaN with a payload in lane 3 of a particle in contact in record 2: records 0 and 1 done, nothing of 2 or after */
        uint16_t ix0;
        memcpy(&ix0, recs + 32 * 2, 2);
        const float P[4] = {C[0], C[1] + 0.01f, C[2], 0.0f};
        memcpy(pos + 16 * ix0, P, 16);
        const uint32_t pay = 0x7fc12345u;
        memcpy(pos + 16 * ix0 + 12, &pay, 4);
        static uint8_t keep[16 * NP], kq[16 * NP];
        memcpy(keep, pos, sizeof keep), memcpy(kq, prev, sizeof kq);
        ClothSphereResult r = call(NREC);
        CHECK(r.done == 2 && r.why == CLOTH_SPHERE_VALUES);
        for (int k = 2; k < NREC; k++) {
            uint16_t ix2[16];
            memcpy(ix2, recs + 32 * k, 32);
            int earlier = 0;   /* (a particle of records 0 or 1 too was stored by them) */
            for (int j = 0; j < 16; j++) {
                for (int q = 0; q < 32; q++) { uint16_t e; memcpy(&e, recs + 2 * q, 2); earlier |= e == ix2[j]; }
                if (!earlier) CHECK(!memcmp(pos + 16 * ix2[j], keep + 16 * ix2[j], 16) && !memcmp(prev + 16 * ix2[j], kq + 16 * ix2[j], 16));
                earlier = 0;
            }
        }
        /* repeated particle numbers in record 1 */
        memcpy(pos, p0, sizeof p0), memcpy(prev, q0, sizeof q0);
        memcpy(recs + 32 * 1 + 2, recs + 32 * 1, 2);
        r = call(NREC);
        CHECK(r.done == 1 && r.why == CLOTH_SPHERE_REPEATED);
        /* another float mode, or a float status without every cumulative flag: the whole call left, nothing stored */
        memcpy(pos, p0, sizeof p0), memcpy(prev, q0, sizeof q0);
        const uint32_t fpcr[3] = {(1u << 24) | (1u << 25), 1u << 22, 1u << 24}, fpsr[3] = {0x9fu, 0x9fu, 0x8fu};
        for (int m = 0; m < 3; m++) {
            K.fpcr = fpcr[m], K.fpsr = fpsr[m];
            r = call(NREC);
            CHECK(r.done == 0 && r.why == CLOTH_SPHERE_FLOAT_MODE && !memcmp(pos, p0, sizeof p0) && !memcmp(prev, q0, sizeof q0));
        }
    }
    printf("simd %d\nplain %ld %ld\nstopped %ld\ndigest %016llx\n", KC_SIMD, plain_checked, rec_done, stopped,
           (unsigned long long)digest);
    return 0;
}
'''


def kernels(cxx, tmp, trials):
    (tmp / "kfix.cpp").write_text(KFIX, encoding="utf-8")
    builds = [("this CPU", native(cxx)), ("x86-64-v2", ["-march=x86-64-v2"]), ("x86-64", ["-march=x86-64"])]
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
        srcs = [str(KDIR / "cloth_sphere.cpp"), str(tmp / "kfix.cpp")]
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-ffp-contract=off", "-Wall", "-Wextra",
                        "-Werror", "-I", str(KDIR), "-I", str(tmp)] + flags + srcs + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(trials)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
        out = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
        digests[name] = out["digest"]
        p = out["plain"].split()
        print("PASS: %s (%s): the sphere kernel on %d trials (%s stopped part way or whole); the plain model the same on %s "
              "plain trials (%s records); the cases by hand" %
              (name, "vector paths" if out["simd"] == "1" else "plain SSE2", trials, out["stopped"], p[0], p[1]))
    if len(set(digests.values())) != 1:
        raise SystemExit("FAIL: the builds disagree: %s" % digests)
    print("PASS: every build gives the same bytes, records done and reasons (%s)" % ", ".join(digests))



def sites():
    """cloth.sphere at the branch into the batch loop, a jump to its way out, where cloth.sphereRecordsEnd is"""
    x = site("cloth.sphere", "f_81c1a240", "jump", offset=0xe8)
    e = site("cloth.sphereRecordsEnd", "f_81c1a240", "before", offset=0x560c)
    assert x.to == e.offset, (x.to, e.offset)
    print("PASS: cloth.sphere is a jump at f_81c1a240+0xe8 to the batch loop's way out, where cloth.sphereRecordsEnd is")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    p.add_argument("--trials", type=int, default=2000)
    a = p.parse_args()
    sites()
    cxx = parse_compiler(a.cxx)
    if not cxx or not shutil.which(cxx[0]):
        print("SKIP: no C++ compiler")
        return
    with tempfile.TemporaryDirectory(prefix="cloth-sphere-") as tmp:
        kernels(cxx, Path(tmp), a.trials)


if __name__ == "__main__":
    main()

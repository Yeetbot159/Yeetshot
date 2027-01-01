"""HOS_NATIVE_CLOTH's two particle loops: updateAabbs' (f_81b38800, game/crates/cloth/kernels/cloth_aabb.cpp) and the
capsule collidable's cull (f_81b5a3c0, game/crates/cloth/kernels/cloth_cull.cpp): their kernels.

- The kernels on random particles (the game's lane 3: the default NaN, normal and huge values; garbage lane 3: NaNs quiet
  and signalling, infinities, subnormals; positions out of the class; inverse masses of every kind; the boxes' start odd;
  FZ on and off; the guest FPSR with and without IOC/OFC/UFC): updateAabbs' the same result whether given the guest's
  FPSR or every flag set (what the hook passes); the cull nothing written past its list. Against a plain model of the
  game's routine written here (IEEE float operations, the Arm's minimum and maximum with their signed zeros, its
  compare as >=) on plain particles. And by hand: the minimum of +0 and -0, a NaN box kept, -0 and FZ-subnormal inverse
  masses skip (IDC), the compare of a NaN false with IOC, a signalling inverse mass raises IOC, FZ flushes a subnormal
  position before the box test, the cull's last verdicts and last-decision word. Built four ways (this CPU, x86-64-v2,
  x86-64 = no SSE4.1, -ffp-contract=on): one digest of every value the specs define.

The hooks that run these kernels (game/crates/cloth/src) are tested by `cargo test -p cloth`.

python -I -B tests/test_cloth_loops.py [--cxx c++]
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
#include "cloth_aabb.h"
#include "cloth_cull.h"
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
enum { NMAX = 700 };
static uint8_t cur[16 * NMAX], prev[16 * NMAX], mask[4 * NMAX], imass[16 * NMAX], box[32], out1[2 * NMAX];
static const uint32_t ODD[] = {0x7fc00000u, 0xffc00000u, 0x7fc12345u, 0x7f800001u, 0xff812345u, 0x7f800000u, 0xff800000u,
                               0x00000001u, 0x807fffffu, 0x00800000u, 0x80000000u, 0x00000000u, 0x7f7fffffu, 0x5f800000u,
                               0x1f000000u, 0x0d000000u};
static uint32_t odd(void) { return ODD[rnd() % 16]; }
/* lane 3: 0 plain, 1 the game's (the default NaN, normal, huge), 2 garbage */
static uint32_t wval(int m) {
    if (m == 0) return fb(1.0f);
    if (m == 1) { const uint32_t r = rnd() % 10; return r < 6 ? 0x7fc00000u : r < 8 ? fb(unit() * 50.0f - 25.0f) : 0x5e000000u + (rnd() & 0x1ffffff); }
    return rnd() % 3 ? odd() : rnd();
}
static uint32_t fpsr_in(void) { static const uint32_t F[] = {0x10u, 0x9fu, 0x0800009fu, 0x1du, 0x18u}; return F[rnd() % 5]; }

static void particles(int n, int wm, int plain) {
    const float cx = unit() * 6000.0f - 3000.0f, sp = 0.01f + unit() * 3.0f;
    for (int i = 0; i < n; i++) {
        float c[4], p[4];
        for (int q = 0; q < 3; q++) c[q] = cx + sp * (unit() * 20.0f - 10.0f), p[q] = c[q] - (rnd() % 4 ? (unit() - 0.5f) * 0.1f : 0.0f);
        memcpy(cur + 16 * i, c, 12), memcpy(prev + 16 * i, p, 12);
        const uint32_t w1 = wval(wm), w2 = wval(wm);
        memcpy(cur + 16 * i + 12, &w1, 4), memcpy(prev + 16 * i + 12, &w2, 4);
        const uint32_t m = rnd() % 3 ? 0u : (rnd() | (rnd() & 1u) << 31);
        memcpy(mask + 4 * i, &m, 4);
        const uint32_t r = rnd() % 10, im = r < 4 ? 0u : r < 5 ? 0x80000000u : fb(0.5f + unit());
        memcpy(imass + 16 * i + 4, &im, 4);
        if (!plain && rnd() % 40 == 0) {   /* an odd value anywhere */
            const uint32_t e = odd();
            memcpy((rnd() % 3 == 0 ? imass + 16 * i + 4 : (rnd() & 1 ? cur : prev) + 16 * i + 4 * (rnd() % 4)), &e, 4);
        }
    }
}

/* the plain model: one IEEE operation a step, the minimum and maximum with the signed zeros' rule (no NaN here); bx as the
   registers the hook hands back: 0 the positions' maximum, 1 their minimum, 2 / 3 the marked box, 4 / 5 the moving box */
static float mmin(float a, float b) { return a < b ? a : b < a ? b : bf(fb(a) | fb(b)); }
static float mmax(float a, float b) { return a > b ? a : b > a ? b : bf(fb(a) & fb(b)); }
static void model_aabb(int n, const uint32_t init[4], float bx[6][4]) {
    for (int q = 0; q < 4; q++) bx[1][q] = bx[2][q] = bx[4][q] = bf(init[q]), bx[0][q] = bx[3][q] = bx[5][q] = -bf(init[q]);
    for (int i = 0; i < n; i++) {
        float c[4], p[4], im;
        uint32_t m;
        memcpy(c, cur + 16 * i, 16), memcpy(p, prev + 16 * i, 16), memcpy(&m, mask + 4 * i, 4), memcpy(&im, imass + 16 * i + 4, 4);
        if (m || im != 0.0f)
            for (int q = 0; q < 4; q++) {
                const float d = c[q] - p[q], h = d * 0.5f, t = d * 1.5f, qv = p[q] + h, rv = p[q] + t;
                bx[4][q] = mmin(mmin(bx[4][q], qv), rv), bx[5][q] = mmax(mmax(bx[5][q], qv), rv);
                if (m >> 31) bx[2][q] = mmin(mmin(bx[2][q], qv), rv), bx[3][q] = mmax(mmax(bx[3][q], qv), rv);
            }
        for (int q = 0; q < 4; q++) bx[1][q] = mmin(bx[1][q], c[q]), bx[0][q] = mmax(bx[0][q], c[q]);
    }
}
static int model_cull(int n, int form_a, int test, uint32_t bit, uint8_t *out) {
    float lo[4], hi[4];
    memcpy(lo, box, 16), memcpy(hi, box + 16, 16);
    int k = 0;
    for (int i = 0; i < n; i++) {
        float p[4], im;
        uint32_t m;
        memcpy(p, cur + 16 * i, 16), memcpy(&im, imass + 16 * i + 4, 4), memcpy(&m, mask + 4 * i, 4);
        if (test && !(p[0] >= lo[0] && hi[0] >= p[0] && p[1] >= lo[1] && hi[1] >= p[1] && p[2] >= lo[2] && hi[2] >= p[2])) continue;
        if (form_a ? im == 0.0f : !(m & bit)) continue;
        const uint16_t v = (uint16_t)i;
        memcpy(out + 2 * k++, &v, 2);
    }
    return k;
}

static void aabb_in(ClothAabbArgs *a, int n, const uint32_t init[4], int fz, uint32_t fin) {
    memset(a, 0, sizeof *a);
    a->pos = cur, a->prev = prev, a->mask = mask, a->inv_mass = imass + 4, a->n = (uint32_t)n, a->fz = fz, a->fpsr_in = fin;
    memcpy(a->start, init, 16);
}
/* the fields the spec defines (ahead and ahead_step only when a particle moved) */
static int aabb_same(const ClothAabbResult *x, const ClothAabbResult *y) {
    return !memcmp(x, y, offsetof(ClothAabbResult, last_mid) + sizeof x->last_mid) && x->moved == y->moved &&
           (!x->moved || (!memcmp(x->ahead, y->ahead, 16) && !memcmp(x->ahead_step, y->ahead_step, 16)));
}
static void aabb_dig(const ClothAabbResult *r, uint32_t flags) {
    dig(r, offsetof(ClothAabbResult, last_mid) + sizeof r->last_mid), dig(&r->moved, 4), dig(&flags, 4);
    if (r->moved) dig(r->ahead, 16), dig(r->ahead_step, 16);
}
static void cull_in(ClothCullArgs *k, uint8_t *out, int n, int form_a, int test, uint32_t bit, int fz) {
    memset(k, 0, sizeof *k);
    k->positions = cur, k->masses = form_a ? imass + 4 : NULL, k->masks = form_a ? NULL : mask, k->box = test ? box : NULL;
    k->list = out, k->n = (uint32_t)n, k->group = bit, k->mass_form = form_a, k->box_test = test, k->fz = fz;
}
/* the fields the spec defines, as their conditions say */
static void cull_dig(const ClothCullArgs *k, const ClothCullResult *r) {
    dig(k->list, 2 * (size_t)r->count), dig(&r->count, 4), dig(&r->status, 4), dig(&r->mass_examined, 4), dig(&r->word_set, 4);
    if (k->box_test) dig(r->inside_yz, 16), dig(r->inside_z, 16);
    if (k->box_test && !r->mass_examined) dig(r->inside_all, 16);
    if (r->mass_examined) dig(&r->last_mass, 4);
    if (r->word_set) dig(&r->word, 4);
}

int main(int argc, char **argv) {
    const int trials = argc > 1 ? atoi(argv[1]) : 2000;
    long plain_aabb = 0, plain_cull = 0, moved = 0;
    for (trial = 0; trial < trials; trial++) {
        const int n = 1 + (int)(rnd() % (rnd() % 4 ? 64 : NMAX)), wm = (int)(rnd() % 3), plain = rnd() % 4 == 0, fz = (int)(rnd() & 1);
        particles(n, plain ? 0 : wm, plain);
        uint32_t init[4] = {0x7f7f0000u, 0x7f7f0000u, 0x7f7f0000u, 0x7f7f0000u};   /* (a start value: the hook reads it) */
        if (!plain && rnd() % 10 == 0) init[rnd() % 4] = odd();
        const uint32_t fin = fpsr_in();
        /* the guest's FPSR, and every flag set (what the hook passes): the same result; the flags it reports with the
           guest's are those raised, but for IXC, which it may leave out */
        ClothAabbArgs a;
        ClothAabbResult r, g;
        memset(&r, 0xa5, sizeof r), memset(&g, 0x5a, sizeof g);
        aabb_in(&a, n, init, fz, fin);
        const uint32_t fl = cloth_aabb_81b38800(&a, &r);
        a.fpsr_in = 0x9fu;
        (void)cloth_aabb_81b38800(&a, &g);
        CHECK(aabb_same(&r, &g) && (r.moved == 0 || r.moved == 1));
        aabb_dig(&r, (fin | fl) & ~0x10u);
        moved += r.moved;
        if (plain) {   /* (plain particles: the plain model's boxes, no flag but IXC) */
            float bx[6][4];
            model_aabb(n, init, bx);
            CHECK(!memcmp(bx[0], r.pos_max, 16) && !memcmp(bx[1], r.pos_min, 16) && !memcmp(bx[2], r.marked_min, 16));
            CHECK(!memcmp(bx[3], r.marked_max, 16) && !memcmp(bx[4], r.moving_min, 16) && !memcmp(bx[5], r.moving_max, 16));
            CHECK(((fin | fl) & ~0x10u) == (fin & ~0x10u));
            plain_aabb++;
        }
        /* the cull over the same particles and a box among them */
        float lo[4], hi[4];
        for (int q = 0; q < 4; q++) {
            float c0, c1;
            memcpy(&c0, cur + 16 * (rnd() % n) + 4 * q, 4), memcpy(&c1, cur + 16 * (rnd() % n) + 4 * q, 4);
            lo[q] = c0 < c1 ? c0 : c1, hi[q] = c0 < c1 ? c1 : c0;
        }
        memcpy(box, lo, 16), memcpy(box + 16, hi, 16);
        if (!plain && rnd() % 8 == 0) { const uint32_t e = odd(); memcpy(box + 4 * (rnd() % 8), &e, 4); }
        const int form_a = (int)(rnd() & 1), test = rnd() % 5 != 0;
        const uint32_t bit = rnd() % 4 ? 1u << (rnd() % 32) : rnd();
        memset(out1, 0xa5, sizeof out1);
        ClothCullArgs k;
        ClothCullResult kr;
        memset(&kr, 0xa5, sizeof kr);
        cull_in(&k, out1, n, form_a, test, bit, fz);
        cloth_cull_81b5a3c0(&k, &kr);
        CHECK(kr.count <= (uint32_t)n && !(kr.status & ~0x81u));
        for (size_t i = 2 * (size_t)kr.count; i < sizeof out1; i++) CHECK(out1[i] == 0xa5);   /* (nothing past the list) */
        cull_dig(&k, &kr);
        if (plain) {
            uint8_t m[2 * NMAX];
            memset(m, 0xa5, sizeof m);
            CHECK(model_cull(n, form_a, test, bit, m) == (int)kr.count && !memcmp(m, out1, sizeof m));
            plain_cull++;
        }
    }
    /* by hand */
    {
        trial = -1;
        const uint32_t init[4] = {0x7f7f0000u, 0x7f7f0000u, 0x7f7f0000u, 0x7f7f0000u};   /* (a start value: the hook reads it) */
        const float c0[4] = {0.0f, -0.0f, 1.0f, 2.0f}, c1[4] = {-0.0f, 0.0f, 1.0f, 2.0f};
        memcpy(cur, c0, 16), memcpy(cur + 16, c1, 16), memcpy(prev, c0, 16), memcpy(prev + 16, c1, 16);
        uint32_t w = 0x7fc00000u, z = 0, sub = 0x00000005u;
        memcpy(cur + 12, &w, 4), memcpy(prev + 12, &w, 4);   /* particle 0's w: the default NaN */
        memcpy(mask, &z, 4), memcpy(mask + 4, &z, 4), memcpy(imass + 4, &sub, 4);   /* 0: subnormal mass, 1: +1 */
        const float one = 1.0f;
        memcpy(imass + 20, &one, 4);
        for (int fz = 0; fz < 2; fz++) {
            ClothAabbArgs a;
            ClothAabbResult r;
            aabb_in(&a, 2, init, fz, 0x10u);   /* (IDC not in the guest FPSR yet: reported) */
            const uint32_t fl = cloth_aabb_81b38800(&a, &r);
            CHECK(r.pos_min[0] == 0x80000000u && r.pos_min[1] == 0x80000000u);   /* the minimum of +0 and -0: -0, both ways */
            CHECK(r.pos_max[0] == 0u && r.pos_max[1] == 0u);                     /* their maximum: +0 */
            CHECK(r.pos_min[3] == 0x7fc00000u && r.pos_max[3] == 0x7fc00000u);   /* the NaN taken, then kept */
            /* particle 0: FZ reads its subnormal mass as 0 (skipped: the moving box has particle 1 alone), IDC */
            /* (its midpoint = prev + (cur - prev) * 0.5: -0 + +0 = +0) */
            CHECK(fz ? (r.moving_min[0] == 0u && r.moving_min[3] == fb(2.0f) && (fl & 0x80u)) :
                       (r.moving_min[0] == 0u && r.moving_min[3] == 0x7fc00000u && !(fl & 0x80u)));
            CHECK(r.last_mid[0] == 0u && r.last_mid[3] == fb(2.0f) && r.last_pos[0] == 0x80000000u && r.last_mask == 0u && r.moved == 1);
        }
        uint32_t snan = 0x7f800001u;   /* a signalling NaN mass: IOC, not skipped */
        memcpy(imass + 4, &snan, 4);
        ClothAabbArgs a;
        ClothAabbResult r;
        aabb_in(&a, 2, init, 1, 0x10u);
        const uint32_t fl = cloth_aabb_81b38800(&a, &r);
        CHECK((fl & 1u) && r.moving_min[3] == 0x7fc00000u);
        /* the cull: a NaN lane 3 raises IOC on every test; FZ flushes a subnormal x before the test (in, IDC) */
        const float lo[4] = {0.0f, -1.0f, -1.0f, 0.0f}, hi[4] = {1.0f, 1.0f, 1.0f, 0.0f};
        memcpy(box, lo, 16), memcpy(box + 16, hi, 16);
        const uint32_t p0[4] = {0x80000001u, 0u, 0u, 0x7fc00000u};
        memcpy(cur, p0, 16), memcpy(imass + 4, &one, 4);
        for (int fz = 0; fz < 2; fz++) {
            ClothCullArgs k;
            ClothCullResult kr;
            memset(out1, 0, sizeof out1);
            cull_in(&k, out1, 1, 1, 1, 0, fz);
            cloth_cull_81b5a3c0(&k, &kr);
            CHECK(kr.count == (uint32_t)fz && (kr.status & 1u) && !!(kr.status & 0x80u) == fz && kr.word_set);
            /* taken: its mass examined last, the word the count; outside: the box's verdicts, the word 0 */
            CHECK(fz ? (kr.mass_examined && kr.last_mass == fb(1.0f) && kr.word == 1u) :
                       (!kr.mass_examined && kr.inside_all[0] == 0u && kr.word == 0u && kr.inside_z[0] == 0xffffffffu));
        }
    }
#if defined(__SSE4_1__)
    printf("simd 1\n");
#else
    printf("simd 0\n");
#endif
    printf("plain %ld %ld moved %ld\n", plain_aabb, plain_cull, moved);
    printf("digest %016llx\n", (unsigned long long)digest);
    return 0;
}
'''


def kernels(cxx, tmp, trials):
    for k in ("cloth_aabb",):   # (the guard against fusing, by text; the cull only compares: nothing to fuse)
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
        srcs = [str(KDIR / "cloth_aabb.cpp"), str(KDIR / "cloth_cull.cpp"), str(tmp / "kfix.cpp")]
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(KDIR), "-I", str(tmp)] + flags + srcs + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(trials)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
        out = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
        digests[name] = out["digest"]
        pa, pc, _, moved = out["plain"].split()
        print("PASS: %s (%s): updateAabbs' kernel the same with the guest's FPSR and with every flag set on %d trials (%s with a "
              "particle tracked), the cull's nothing past its list; the plain model the same on %s and %s; the cases by hand"
              % (name, "SSE4.1" if out["simd"] == "1" else "no SSE4.1", trials, moved, pa, pc))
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
    with tempfile.TemporaryDirectory(prefix="cloth-loops-") as tmp:
        kernels(cxx, Path(tmp), a.trials)


if __name__ == "__main__":
    main()

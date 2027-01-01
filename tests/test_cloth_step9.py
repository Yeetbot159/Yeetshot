"""HOS_NATIVE_CLOTH's step 9: the capsule collidable's batch kernel f_81b8c000, mode 0
(game/crates/cloth/kernels/cloth_capsule.cpp), and the guard of its tail's site in the tables (cloth.capsuleTail at the
branch into the loop of the particles left over).

- The kernel (cloth_capsule_batches, cloth_capsule_singles), its vector paths and its lane-by-lane path
  (CAP_FORCE_SLOW), on random batches and particles left over (the game's cloth around a capsule; lane 3 plain, the
  game's (the default NaN, normal and huge values), garbage or, under FZ with frictions up to 3, small normals (the fast
  paths must leave a particle whose lane-3 values become tiny to the lane-by-lane path); and, under FZ, particles on the
  surface of an axis-aligned capsule with a coordinate of exactly zero and their push on that axis tiny (the batch path
  must leave such a lane in contact to the lane-by-lane path); odd values anywhere; FZ on and
  off): the same bytes stored, the same batches and particles done, the same contacts. Against a plain model written
  here (IEEE float operations in the routine's operand order, the first two contacting lanes of a group sharing one
  previous-position store) on the plain trials. By hand: the pair's store (Q of the second lane left as it was, Q' of
  the first taking both), the left-over particles' clamp keeping -0, the default NaN in lane 3 stored as the default
  NaN, a NaN with a payload in lane 3 of a particle in contact stored with its payload (as the Arm does), repeated
  indices stopping a batch before anything of it is stored. Built five ways (this CPU, x86-64-v2, x86-64 = plain SSE2,
  the lane-by-lane path, -ffp-contract=on): one digest.
The hooks that run these kernels (game/crates/cloth/src) are tested by `cargo test -p cloth`.

python -I -B tests/test_cloth_step9.py [--cxx c++]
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
#include "cloth_capsule.h"
#include "cloth_common.hpp"
#ifndef CAP_FORCE_SLOW   /* (the lane-by-lane build passes it to both files) */
#define CAP_FORCE_SLOW 0
#endif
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
static const uint32_t ODD[] = {0x7fc00000u, 0xffc00000u, 0x7fc12345u, 0x7f800001u, 0x7f800000u, 0xff800000u, 0x00000001u,
                               0x807fffffu, 0x00800000u, 0x80000000u, 0x00000000u, 0x7f7fffffu, 0x5f800000u, 0x1f000000u};
/* lane 3: 0 plain, 1 the game's, 2 garbage, 3 small normals (2^-126 .. 2^-120, either sign: under FZ a product or a
   difference of them is tiny, which the Arm flushes) or now and then the game's */
static uint32_t wval(int m) {
    if (m == 0) return fb(1.0f);
    if (m == 3) return rnd() % 5 ? (rnd() & 0x80000000u) | (0x00800000u + rnd() % 0x03000000u) : rnd() % 2 ? 0x7fc00000u : 0u;
    if (m == 1) { const uint32_t r = rnd() % 10; return r < 6 ? 0x7fc00000u : r < 8 ? fb(unit() * 50.0f - 25.0f) : 0x5e000000u + (rnd() & 0x1ffffff); }
    return rnd() % 3 ? ODD[rnd() % 14] : rnd();
}
enum { NP = 96, NREC = 4 };
static uint8_t pos[16 * NP], prev[16 * NP], pd[16 * NP], recs[32 * NREC], rad[64 * NREC], fric[64 * NREC], tidx[32];
static ClothCapsule K;
static float A[3], B[3];
static int wm, plain, zcls;

/* ---- the plain model (IEEE float, the routine's operand order) --------------------------------------------------------- */
static float frsqrte(float x) { return bf(kc::frsqrte_bits(fb(x))); }
static float rsqrts(float a, float b) { const double p = (double)a * (double)b; return (float)(3.0 - p) * 0.5f; }
static float root(float L) {
    const float r0 = frsqrte(L), r1 = r0 * rsqrts(L, r0 * r0);
    return r1 * rsqrts(L, r1 * r1);
}
static void vget(const uint8_t *p, float v[4]) { memcpy(v, p, 16); }
static void vput(uint8_t *p, const float v[4]) { memcpy(p, v, 16); }
static const float *kf(const uint32_t *u) { return (const float *)(const void *)u; }
/* P' and T f of one contacting particle (C, d: closest point and P - C; r the root) */
static void respond(const float P[4], const float Q[4], const float C[4], const float d[4], float r, float R, float f,
                    float Pn[4], float TF[4], int tail) {
    const float *c = kf(K.centre), *v = kf(K.lin_vel), *w = kf(K.ang_vel), rad = bf(K.radius), dt = bf(K.dt);
    float n[4], S[3], m[3];
    for (int i = 0; i < 4; i++) n[i] = d[i] * r;
    for (int i = 0; i < 3; i++) S[i] = C[i] + n[i] * rad, m[i] = n[i] * (P[i] - S[i]);
    const float dS = tail ? m[2] + (m[0] + m[1]) : (m[0] + m[1]) + m[2];
    const float s = R - dS;
    for (int i = 0; i < 4; i++) Pn[i] = P[i] + n[i] * s;
    const float rx = S[0] - c[0], ry = S[1] - c[1], rz = S[2] - c[2];
    const float V[4] = {v[0] + (w[1] * rz - ry * w[2]), v[1] + (w[2] * rx - rz * w[0]), v[2] + (w[0] * ry - rx * w[1]), v[3] + 0.0f};
    float rel[4];
    for (int i = 0; i < 4; i++) rel[i] = (Pn[i] - Q[i]) - V[i] * dt;
    const float dn = (n[0] * rel[0] + n[1] * rel[1]) + n[2] * rel[2];
    for (int i = 0; i < 4; i++) TF[i] = (rel[i] - n[i] * dn) * f;
}
static void model_batches(uint8_t *ps, uint8_t *qs) {
    const float *a = kf(K.a), *b = kf(K.b), k = bf(K.inv_len2), crad = bf(K.radius);
    const float c7f = bf(K.fz ? 0u : 0x007fffffu);
    for (int i = 0; i < NREC; i++) {
        uint16_t ix[16];
        memcpy(ix, recs + 32 * i, 32);
        float Pn[16][4], Qn[16][4];
        int stp[16] = {0}, stq[16] = {0};
        for (int g = 0; g < 4; g++) {
            int first = -1, seen = 0;
            for (int l = 0; l < 4; l++) {
                const int j = 4 * g + l;
                float P[4], Q[4], C[4], d[4];
                vget(ps + 16 * ix[j], P), vget(qs + 16 * ix[j], Q);
                const float R = kf((const uint32_t *)(const void *)(rad + 64 * i))[j];
                const float f = kf((const uint32_t *)(const void *)(fric + 64 * i))[j];
                const float ab[4] = {b[0] - a[0], b[1] - a[1], b[2] - a[2], b[3] - a[3]};
                const float dot = ab[2] * (P[2] - a[2]) + (ab[0] * (P[0] - a[0]) + ab[1] * (P[1] - a[1]));
                float t = dot * k;
                t = t > 0.0f ? t : 0.0f;
                const float one = kf(K.one)[l];
                t = t < one ? t : one;
                for (int q = 0; q < 4; q++) C[q] = a[q] + ab[q] * t, d[q] = P[q] - C[q];
                const float L = kf(K.eps)[l] + (d[2] * d[2] + (d[0] * d[0] + d[1] * d[1]));
                const float r = c7f >= L ? 0.0f : root(L);
                if (!(((L * r) - crad) - R < 0.0f)) continue;
                float TF[4];
                respond(P, Q, C, d, r, R, f, Pn[j], TF, 0);
                stp[j] = 1;
                if (seen == 0) { first = j, stq[j] = 1; for (int q = 0; q < 4; q++) Qn[j][q] = Q[q] + TF[q]; }
                else if (seen == 1) { for (int q = 0; q < 4; q++) Qn[first][q] = TF[q] + Qn[first][q]; }
                else { stq[j] = 1; for (int q = 0; q < 4; q++) Qn[j][q] = Q[q] + TF[q]; }
                seen++;
            }
        }
        for (int j = 0; j < 16; j++) if (stp[j]) vput(ps + 16 * ix[j], Pn[j]);
        for (int j = 0; j < 16; j++) if (stq[j]) vput(qs + 16 * ix[j], Qn[j]);
    }
}
static void model_singles(uint8_t *ps, uint8_t *qs, int n) {
    const float *a = kf(K.a), *b = kf(K.b), k = bf(K.inv_len2), crad = bf(K.radius);
    const float c7f = bf(K.fz ? 0u : 0x007fffffu);
    for (int i = 0; i < n; i++) {
        uint16_t ix;
        memcpy(&ix, tidx + 2 * i, 2);
        float P[4], Q[4], C[4], d[4];
        vget(ps + 16 * ix, P), vget(qs + 16 * ix, Q);
        float R, f;
        memcpy(&R, pd + 16 * ix + 8, 4), memcpy(&f, pd + 16 * ix + 12, 4);
        const float ab[4] = {b[0] - a[0], b[1] - a[1], b[2] - a[2], b[3] - a[3]};
        const float t0 = ((ab[0] * (P[0] - a[0]) + ab[1] * (P[1] - a[1])) + ab[2] * (P[2] - a[2])) * k;
        const float t = t0 < 0.0f ? 0.0f : t0 > 1.0f ? 1.0f : t0;
        for (int q = 0; q < 4; q++) C[q] = a[q] + ab[q] * t, d[q] = P[q] - C[q];
        const float L = (d[0] * d[0] + d[1] * d[1]) + d[2] * d[2];
        const float r = L <= c7f ? 0.0f : root(L);
        if (!(((L * r) - crad) - R < 0.0f)) continue;
        float Pn[4], TF[4], Qn[4];
        respond(P, Q, C, d, r, R, f, Pn, TF, 1);
        for (int q = 0; q < 4; q++) Qn[q] = Q[q] + TF[q];
        vput(ps + 16 * ix, Pn), vput(qs + 16 * ix, Qn);
    }
}

/* ---- a random call ----------------------------------------------------------------------------------------------------- */
static void vset(uint32_t *u, float x, float y, float z, uint32_t w) { u[0] = fb(x), u[1] = fb(y), u[2] = fb(z), u[3] = w; }
static void make(int odd) {
    wm = plain ? 0 : (int)(rnd() % 4);
    for (int i = 0; i < 3; i++) A[i] = unit() * 4.0f - 2.0f, B[i] = A[i] + unit() * 2.0f - 1.0f;
    const float radius = 0.05f + unit() * 0.3f;
    vset(K.a, A[0], A[1], A[2], plain ? 0 : wval(wm)), vset(K.b, B[0], B[1], B[2], plain ? 0 : wval(wm));
    float len2 = 0;
    for (int i = 0; i < 3; i++) len2 += (B[i] - A[i]) * (B[i] - A[i]);
    K.radius = fb(radius), K.inv_len2 = fb(1.0f / len2), K.dt = fb(1.0f / 60.0f);
    for (int l = 0; l < 4; l++) K.eps[l] = fb(1e-12f), K.one[l] = fb(1.0f);
    vset(K.centre, unit(), unit(), unit(), 0), vset(K.lin_vel, unit() - 0.5f, unit() - 0.5f, unit() - 0.5f, plain ? 0 : wval(wm));
    vset(K.ang_vel, unit() * 4.0f - 2.0f, unit() * 4.0f - 2.0f, unit() * 4.0f - 2.0f, 0);
    K.fz = plain ? 0 : wm == 3 ? 1 : (int)(rnd() & 1);
    for (int p = 0; p < NP; p++) {
        const float t = unit() * 1.4f - 0.2f, dist = (radius + 0.03f) * (0.5f + unit());
        float dir[3] = {unit() - 0.5f, unit() - 0.5f, unit() - 0.5f}, nn = 0;
        for (int i = 0; i < 3; i++) nn += dir[i] * dir[i];
        nn = sqrtf(nn) + 1e-6f;
        uint32_t P[4], Q[4];
        for (int i = 0; i < 3; i++) {
            const float x = A[i] + (B[i] - A[i]) * (t < 0 ? 0 : t > 1 ? 1 : t) + dir[i] / nn * dist;
            P[i] = fb(x), Q[i] = fb(x - (unit() - 0.5f) * 0.02f);
        }
        P[3] = wval(wm), Q[3] = wval(wm);
        memcpy(pos + 16 * p, P, 16), memcpy(prev + 16 * p, Q, 16);
        const float pdv[4] = {0.0f, 1.0f, 0.03f, wm == 3 ? unit() * 3.0f : unit()};   /* (frictions above 1 too) */
        memcpy(pd + 16 * p, pdv, 16);
    }
    for (int i = 0; i < NREC; i++) {
        uint16_t ix[16];
        for (int j = 0; j < 16; j++) {
            ix[j] = (uint16_t)(i * 16 + j);
            const float R = 0.03f, f = wm == 3 ? unit() * 3.0f : unit();
            memcpy(rad + 64 * i + 4 * j, &R, 4), memcpy(fric + 64 * i + 4 * j, &f, 4);
        }
        for (int j = 15; j > 0; j--) { const int s = (int)(rnd() % (unsigned)(j + 1)); const uint16_t x = ix[j]; ix[j] = ix[s], ix[s] = x; }
        memcpy(recs + 32 * i, ix, 32);
    }
    for (int i = 0; i < 16; i++) { const uint16_t x = (uint16_t)(64 + (rnd() % 32)); memcpy(tidx + 2 * i, &x, 2); }
    if (zcls) {
        /* x, y, z values tiny under FZ: the capsule along axis a, its ends' coordinate on axis i a small value T (2^-63 ..
           2^-30); half the particles exactly on its surface (offset from the axis along b alone, by D = 2^k, the radius |D|)
           with coordinate i exactly zero, the particles' radius R = 2^-63 .. 2^-20: the push on axis i, n_i R, is tiny */
        const int ax = (int)(rnd() % 3), bx = (ax + 1 + (int)(rnd() % 2)) % 3, ix = 3 - ax - bx;
        const float T = (rnd() % 2 ? -1.0f : 1.0f) * ldexpf(1.0f, -30 - (int)(rnd() % 34));
        const float D = (rnd() % 2 ? -1.0f : 1.0f) * ldexpf(1.0f, 1 + (int)(rnd() % 20)), R = ldexpf(1.0f, -20 - (int)(rnd() % 44));
        A[ax] = (float)((int)(rnd() % 16) - 8) * 0.25f, B[ax] = A[ax] + (rnd() % 2 ? -1.0f : 1.0f) * ldexpf(1.0f, (int)(rnd() % 4) - 1);
        A[bx] = B[bx] = (float)((int)(rnd() % 16) - 8) * 0.25f, A[ix] = B[ix] = T;
        vset(K.a, A[0], A[1], A[2], 0), vset(K.b, B[0], B[1], B[2], 0);
        K.radius = fb(fabsf(D)), K.inv_len2 = fb(1.0f / ((B[ax] - A[ax]) * (B[ax] - A[ax]))), K.fz = 1, K.lin_vel[3] = 0;
        for (int p = 0; p < NP; p++) {
            uint32_t P[4], Q[4];
            memcpy(P, pos + 16 * p, 16), memcpy(Q, prev + 16 * p, 16);
            if (rnd() % 2) {
                float y[3];
                y[ax] = A[ax] + (B[ax] - A[ax]) * 0.5f, y[bx] = A[bx] + D, y[ix] = 0.0f;
                for (int i = 0; i < 3; i++) P[i] = fb(y[i]), Q[i] = fb(y[i] + (rnd() % 3 ? (unit() - 0.5f) * 0.02f : 0.0f));
                if (rnd() % 4 == 0) Q[ix] = 0;
            } else if (rnd() % 2) {
                P[ix] = 0;
            }
            P[3] = Q[3] = fb(1.0f);
            memcpy(pos + 16 * p, P, 16), memcpy(prev + 16 * p, Q, 16);
            memcpy(pd + 16 * p + 8, &R, 4);
        }
        for (int i = 0; i < 16 * NREC; i++) memcpy(rad + 4 * i, &R, 4);
    }
    if (odd)
        for (int k = 0, n = 1 + (int)(rnd() % 4); k < n; k++) {
            const uint32_t v = ODD[rnd() % 14];
            uint8_t *where = rnd() % 2 ? pos : prev;
            memcpy(where + 4 * (rnd() % (4 * NP)), &v, 4);
        }
}

static ClothCapBatches batches(int n, uint16_t *contacts) {
    ClothCapBatches b;
    memset(&b, 0xa5, sizeof b);
    b.k = &K, b.indices = recs, b.radii = rad, b.frictions = fric, b.pos = pos, b.prev = prev, b.n = (uint32_t)n;
    b.contacts = contacts;
    cloth_capsule_batches(&b);
    CHECK(b.done <= (uint32_t)n && (b.done == (uint32_t)n) == (b.why == CLOTH_CAP_ALL));
    return b;
}
static ClothCapSingles singles(int n) {
    ClothCapSingles s;
    memset(&s, 0xa5, sizeof s);
    s.k = &K, s.indices = tidx, s.pos = pos, s.prev = prev, s.data = pd, s.n = (uint32_t)n;
    cloth_capsule_singles(&s);
    CHECK(s.done <= (uint32_t)n && (s.done == (uint32_t)n) == (s.why == CLOTH_CAP_ALL) && s.contacts <= s.done);
    return s;
}

int main(int argc, char **argv) {
    const int trials = argc > 1 ? atoi(argv[1]) : 1000;
    long rec_done = 0, tail_done = 0, contacts = 0, plain_checked = 0;
    for (trial = 0; trial < trials; trial++) {
        plain = trial % 3 == 0, zcls = !plain && trial % 5 == 2;
        make(!plain && trial % 4 == 1);
        static uint8_t mp[16 * NP], mq[16 * NP];
        memcpy(mp, pos, sizeof mp), memcpy(mq, prev, sizeof mq);
        uint16_t cm[NREC];
        const ClothCapBatches b = batches(NREC, cm);
        const uint32_t ob[2] = {b.done, b.why};
        dig(ob, sizeof ob), dig(cm, 2 * (size_t)b.done);
        const int n = 1 + (int)(rnd() % 15);
        const ClothCapSingles s = singles(n);
        const uint32_t os[3] = {s.done, s.why, s.contacts};
        dig(os, sizeof os);
        dig(pos, sizeof pos), dig(prev, sizeof prev);
        if (plain) {   /* the plain model from the same inputs */
            CHECK(b.done == NREC && s.done == (uint32_t)n);
            model_batches(mp, mq), model_singles(mp, mq, n);
            CHECK(!memcmp(mp, pos, sizeof mp) && !memcmp(mq, prev, sizeof mq));
            for (int i = 0; i < NREC; i++) contacts += __builtin_popcount(cm[i]);
            rec_done += b.done, tail_done += s.done, contacts += s.contacts, plain_checked++;
        }
    }
    /* by hand: the pair's one store; the left-over particles' -0; NaNs in lane 3; repeated indices stop a batch before any store */
    trial = -1, zcls = 0;
    plain = 1, make(0);
    {
        /* a batch whose group 0 has lanes 0 and 1 in contact, the rest far: particles on the axis's middle */
        uint16_t ix[16];
        for (int j = 0; j < 16; j++) ix[j] = (uint16_t)j;
        memcpy(recs, ix, 32);
        for (int j = 0; j < 16; j++) {
            uint32_t P[4];
            const float far = j < 2 ? 0.0f : 5.0f;
            vset(P, (A[0] + B[0]) * 0.5f + far, (A[1] + B[1]) * 0.5f + 0.01f * (float)(j + 1), (A[2] + B[2]) * 0.5f, fb(1.0f));
            memcpy(pos + 16 * j, P, 16);
        }
        static uint8_t q0[16 * NP];
        memcpy(q0, prev, sizeof q0);
        uint16_t cm[1];
        const ClothCapBatches b = batches(1, cm);
        CHECK(b.done == 1 && cm[0] == 3);
        CHECK(!memcmp(prev + 16, q0 + 16, 16) && memcmp(prev, q0, 16));   /* lane 1's Q untouched, lane 0's written */
    }
    {
        /* a particle left over at A (AB . e = -0): the clamp keeps t = -0; the model gives the same bytes */
        plain = 1, make(0);
        vset(K.a, 1.0f, 0.0f, 0.0f, 0), vset(K.b, 2.0f, 0.0f, 0.0f, 0), K.inv_len2 = fb(1.0f), K.radius = fb(10.0f);
        const uint16_t ix = 3;
        memcpy(tidx, &ix, 2);
        uint32_t P[4];
        vset(P, 1.0f, -0.5f, 0.25f, fb(1.0f));
        memcpy(pos + 48, P, 16);
        static uint8_t mp[16 * NP], mq[16 * NP];
        memcpy(mp, pos, sizeof mp), memcpy(mq, prev, sizeof mq);
        const ClothCapSingles s = singles(1);
        CHECK(s.done == 1 && s.contacts == 1);   /* (inside the radius) */
        model_singles(mp, mq, 1);
        CHECK(!memcmp(mp, pos, sizeof mp) && !memcmp(mq, prev, sizeof mq));
    }
    {
        /* lane 3 the default NaN under FZ: stored as the default NaN. A NaN with a payload in lane 3 of a particle in
           contact: stored as the Arm leaves it, the payload kept (a batch or particle the kernel could not give the Arm's
           bits for would be left to the game's code, SPEC.md 6: this kernel does these exactly) */
        plain = 0, make(0);
        wm = 1, K.fz = 1, K.a[3] = K.b[3] = K.lin_vel[3] = 0x7fc00000u;
        for (int p = 0; p < NP; p++) { const uint32_t w = 0x7fc00000u; memcpy(pos + 16 * p + 12, &w, 4), memcpy(prev + 16 * p + 12, &w, 4); }
        static uint8_t p0[16 * NP], q0[16 * NP];
        memcpy(p0, pos, sizeof p0), memcpy(q0, prev, sizeof q0);
        CHECK(batches(NREC, NULL).done == NREC);
        for (int p = 0; p < 64; p++) { uint32_t w; memcpy(&w, pos + 16 * p + 12, 4); CHECK(w == 0x7fc00000u); }
        memcpy(pos, p0, sizeof p0), memcpy(prev, q0, sizeof q0);
        uint16_t ix0;
        memcpy(&ix0, recs + 32 * 2, 2);
        const uint32_t pay = 0x7fc12345u;
        uint32_t P0[4];
        vset(P0, (A[0] + B[0]) * 0.5f, (A[1] + B[1]) * 0.5f + 0.01f, (A[2] + B[2]) * 0.5f, pay);   /* (in contact) */
        memcpy(pos + 16 * ix0, P0, 16);
        uint16_t cm[NREC];
        ClothCapBatches b = batches(NREC, cm);
        uint32_t w;
        memcpy(&w, pos + 16 * ix0 + 12, 4);
        CHECK(b.done == NREC && (cm[2] & 1) && w == pay);
        /* repeated indices: the batch left, nothing of it or after it stored */
        memcpy(pos, p0, sizeof p0), memcpy(prev, q0, sizeof q0);
        memcpy(recs + 32 * 1 + 2, recs + 32 * 1, 2);
        b = batches(NREC, NULL);
        CHECK(b.done == 1 && b.why == CLOTH_CAP_INDEX);
        for (int r = 1; r < NREC; r++) {
            uint16_t ix2[16];
            memcpy(ix2, recs + 32 * r, 32);
            for (int j = 0; j < 16; j++)
                CHECK(!memcmp(pos + 16 * ix2[j], p0 + 16 * ix2[j], 16) && !memcmp(prev + 16 * ix2[j], q0 + 16 * ix2[j], 16));
        }
        /* the same NaN in a particle left over (repeated indices are taken there: each sees the one before) */
        memcpy(pos, p0, sizeof p0), memcpy(prev, q0, sizeof q0);
        uint16_t t3;
        memcpy(&t3, tidx + 2 * 3, 2);
        memcpy(pos + 16 * t3, P0, 16);
        const ClothCapSingles s = singles(8);
        memcpy(&w, pos + 16 * t3 + 12, 4);
        CHECK(s.done == 8 && s.contacts >= 1 && w == pay);
    }
    printf("simd %d\nslow %d\nplain %ld %ld %ld %ld\ndigest %016llx\n", KC_SIMD, CAP_FORCE_SLOW, plain_checked, rec_done,
           tail_done, contacts, (unsigned long long)digest);
    return 0;
}
'''


def kernels(cxx, tmp, trials):
    t = (KDIR / "cloth_capsule.cpp").read_text(encoding="utf-8")
    assert "#pragma clang fp contract(off)" in t and "fp-contract=off" in t, "cloth_capsule.cpp: the fp contract pragmas are gone"
    (tmp / "kfix.cpp").write_text(KFIX, encoding="utf-8")
    builds = [("this CPU", native(cxx)), ("x86-64-v2", ["-march=x86-64-v2"]), ("x86-64", ["-march=x86-64"]),
              ("lane by lane", [*native(cxx), "-DCAP_FORCE_SLOW=1"]), ("contract on", [*native(cxx), "-ffp-contract=on"])]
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
        srcs = [str(KDIR / "cloth_capsule.cpp"), str(tmp / "kfix.cpp")]
        subprocess.run(cxx + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", str(KDIR), "-I", str(tmp)] + flags + srcs + ["-o", str(exe)], check=True)
        r = subprocess.run([str(exe), str(trials)], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL (%s):\n%s%s" % (name, r.stdout, r.stderr))
        out = dict(line.split(" ", 1) for line in r.stdout.splitlines() if " " in line)
        digests[name] = out["digest"]
        p = out["plain"].split()
        print("PASS: %s (%s): the capsule kernel's batches and particles left over on %d trials; the plain model the same on %s "
              "plain trials (%s batches, %s particles left over, %s contacts); the cases by hand" %
              (name, "lane by lane" if out["slow"] == "1" else "vector paths" if out["simd"] == "1" else "plain SSE2",
               trials, p[0], p[1], p[2], p[3]))
    if len(set(digests.values())) != 1:
        raise SystemExit("FAIL: the builds disagree: %s" % digests)
    print("PASS: every build gives the same bytes (%s)" % ", ".join(digests))



def tail_guard():
    """the tail's site is after the branch that skips a call with no particles left over (its guard in the tables)"""
    x = site("cloth.capsuleTail", "f_81b8c000", "jump")
    words = dict(x.guards).get(0x58bc)
    assert x.offset == 0x58d0 and words and words[:2] == ((0x72000d29, 0xffffffff), (0x54000000, 0xff00001f)), x.guards
    print("PASS: a call with no particles left over does not reach cloth.capsuleTail: its guard is the ands / b.eq that skips "
          "the tail loop")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    p.add_argument("--trials", type=int, default=2000)
    a = p.parse_args()
    tail_guard()
    cxx = parse_compiler(a.cxx)
    if not cxx or not shutil.which(cxx[0]):
        print("SKIP: no C++ compiler")
        return
    with tempfile.TemporaryDirectory(prefix="cloth-step9-") as tmp:
        kernels(cxx, Path(tmp), a.trials)


if __name__ == "__main__":
    main()

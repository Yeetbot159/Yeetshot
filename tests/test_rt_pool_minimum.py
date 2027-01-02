"""Compile the production render-target pool sizing function without game data.

The 305 MiB default crashed in Castle Town's guard house; 512 MiB resolved the
reported conversation/camera reproduction. Keep existing 4K/ultrawide growth
and explicit HOS_RT_POOL_MB overrides, including overrides below the floor; an output
with more pixels than 3840x2160 keeps its pool to 900 MiB. A picture wider than 16:9
and Highest at 16:9 (4096) add room for the sun's larger shadow map (issue 2274,
host/shadow_res.h) while the pool stays within 900 MiB; HOS_SHADOW_RES=0 leaves it out, HOS_SHADOW_RES=<texels> forces it.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", help="C compiler (otherwise clang, gcc or cc from PATH)")
    parser.add_argument("--source", type=Path, default=ROOT / "host/nn_applet.c")
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location("null_pool", ROOT / "tests/test_nvn_null_pool.py")
    helpers = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helpers)
    body = helpers.block(args.source.read_text(), "uint64_t hos_rt_pool_size(uint64_t game)")
    fixture = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "host/shadow_res.h"
#define MIB (UINT64_C(1) << 20)
volatile uint64_t hos_wide_out;
static const char *shadow;
static unsigned output_width, output_height;
static const char *override;
static uint32_t hos_output_size(int height) { return height ? output_height : output_width; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
static const char *fixture_env(const char *name) {
    if (!strcmp(name, "HOS_SHADOW_RES")) return shadow;
    if (strcmp(name, "HOS_RT_POOL_MB")) exit(2);
    return override;
}
volatile uint32_t hos_shadow_res_granted;
/* (the Shadows mod's answers, game/crates/longshot-game's game_shadow_res_*, whose own test checks these sizes) */
int game_shadow_res_switch(const char *t) { return !t || !*t ? 0 : !strcmp(t, "0") ? -1 : atoi(t); }
uint32_t game_shadow_res_wide(uint32_t w, uint32_t h) {
    static const uint32_t k[][3] = {{3440, 1440, 4512}, {5120, 1440, 5120}, {7680, 2160, 5120}, {5120, 2160, 4496},
                                    {7680, 1440, 5120}, {3840, 1080, 5120}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (k[i][0] == w && k[i][1] == h) return k[i][2];
    return 4096;   /* (16:9 and narrower) */
}
#define getenv fixture_env
''' + body + r'''
#define WIDE(w, h) ((uint64_t)(h) << 32 | (w))
static const struct {
    unsigned width, height;
    uint64_t wide, game_mib;
    const char *env;
    uint64_t expected_mib;
    const char *shadow;
    uint32_t granted;
} cases[] = {
    /* (width, height, wide picture, the game's pool, HOS_RT_POOL_MB, the pool, HOS_SHADOW_RES, the sun's size it has room for:
       Highest's 4096 at 16:9, 84 MB more, more on a wider picture, while the pool stays within 900 MB) */
    {2560, 1440, 0, 305, NULL, 512 + 84, NULL, 4096},
    {3840, 2160, 0, 305, NULL, 687 + 84, NULL, 4096},
    {2560, 1440, WIDE(3440, 1440), 305, NULL, 512 + 125, NULL, 4512},   /* (21:9) */
    {2560, 1440, WIDE(5120, 1440), 305, NULL, 610 + 192, NULL, 5120},   /* (32:9) */
    {2560, 1440, WIDE(5120, 1440), 305, NULL, 610, "0", 0},             /* (HOS_SHADOW_RES=0: none) */
    {2560, 1440, WIDE(5120, 1440), 305, NULL, 610 + 84, "4096", 4096},  /* (forced) */
    {2560, 1440, WIDE(5120, 1440), 305, "700", 700, NULL, 0},           /* (explicit pool: no automatic enlargement) */
    {2560, 1440, 0, 305, "512", 512, "4096", 4096},                   /* (explicit shadow size remains forced) */
    {3840, 2160, WIDE(7680, 2160), 305, NULL, 1373, NULL, 0},           /* (past 900 MB already: none) */
    {3840, 2160, WIDE(5120, 2160), 305, NULL, 915, NULL, 0},   /* (a 21:9 screen's native picture at the 4K output: host/hos_wide_size.h) */
    {3840, 2160, WIDE(7680, 1440), 305, NULL, 915, NULL, 0},   /* (48:9 at the 4K output: kept to 7680 x 1440, as many pixels) */
    {2560, 1440, WIDE(1920, 1080), 305, NULL, 512 + 84, NULL, 4096},
    {2560, 1440, 0, 305, "256", 256, NULL, 0},
    {3840, 2160, WIDE(7680, 2160), 305, "768", 768, NULL, 0},
    {2560, 1440, 0, 305, "0x200", 512, NULL, 0},
    {2560, 1440, 0, 305, "0", 0, NULL, 0},
    {2560, 1440, 0, 768, NULL, 768 + 84, NULL, 4096},
    {3840, 2160, 0, 768, NULL, 1728, NULL, 0},
    {5120, 2880, 0, 305, NULL, 900, NULL, 0},
    {7680, 4320, 0, 305, NULL, 900, NULL, 0},
    {5120, 2880, 0, 305, "1220", 1220, NULL, 0},
    {7680, 2160, 0, 305, NULL, 900, NULL, 0},   /* (32:9 native: above 4K's pixels, the same 900 MiB cap) */
};
int main(void) {
    int failed = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        output_width = cases[i].width; output_height = cases[i].height;
        hos_wide_out = cases[i].wide; override = cases[i].env; shadow = cases[i].shadow;
        uint64_t got = hos_rt_pool_size(cases[i].game_mib * MIB);
        if (got != cases[i].expected_mib * MIB || hos_shadow_res_granted != cases[i].granted) {
            fprintf(stderr, "case %u: got %llu bytes (room for %u), expected %llu MiB (%u)\n", i, (unsigned long long)got,
                    hos_shadow_res_granted, (unsigned long long)cases[i].expected_mib, cases[i].granted);
            failed = 1;
        }
    }
    return failed;
}
'''
    compiler = shutil.which(args.cc) if args.cc else next(
        (path for name in ("clang", "gcc", "cc") if (path := shutil.which(name))), None)
    if not compiler:
        raise SystemExit("No C compiler found (pass --cc)")
    with tempfile.TemporaryDirectory(prefix="rt-pool-minimum-") as directory:
        path = Path(directory)
        source, binary = path / "fixture.c", path / "fixture.exe"
        source.write_text(fixture)
        subprocess.run([compiler, "-std=c11", "-O2", "-I", str(ROOT), str(source), "-o", str(binary), *([] if os.name == "nt" else ["-lm"])], check=True)
        subprocess.run([str(binary)], check=True, timeout=5)
    print("PASS: 512 MiB floor, 4K/ultrawide growth and explicit overrides, 900 MiB above 4K's pixels, the sun's shadow room (22 cases)")


if __name__ == "__main__":
    main()

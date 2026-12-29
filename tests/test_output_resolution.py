"""Exercise the host's output sizes without a game dump: output_res as a size, the numbers saved before, a size of the
player's own, the handheld profile, a run's override, the render-target pool each makes, and the default when none is
chosen. The sizes the menu offers are the game's (game/crates/api/src/services/output.rs, its own tests)."""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    host = (ROOT / "host/nn_applet.c").read_text(encoding="utf-8")
    fixture = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

using DWORD = unsigned long;
constexpr int MAX_PATH = 260;
DWORD hos_game_path_a(char *path, int size) { return snprintf(path, size, "./longshot.exe"); }
const char *hos_options_file() { return "./longshot_options.ini"; }   // (host/options_path.c: the user folder's)
// (the game's lines, host/options_path.h hos_options_line: the run's value, TEST_RUN_OUTPUT_RES here as LONGSHOT_SET's in the
// game, over the file's)
static int hos_options_line(const char *key, char *out, size_t cap) {
    const size_t len = strlen(key);
    if (!strcmp(key, "output_res") && getenv("TEST_RUN_OUTPUT_RES")) return snprintf(out, cap, "%s", getenv("TEST_RUN_OUTPUT_RES")), 1;
    FILE *f = fopen(hos_options_file(), "r");
    if (!f) return 0;
    char line[80];
    int found = 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, len) && line[len] == '=') {
            snprintf(out, cap, "%s", line + len + 1);
            out[strcspn(out, "\r\n")] = 0;
            found = 1;
        }
    fclose(f);
    return found;
}
// (the start's snapshot, host/game_settings.h HOS_SETTING_START: here the options file's line, as the game read it)
static int start_int(const char *key, int otherwise) {
    char t[80];
    return hos_options_line(key, t, sizeof t) ? atoi(t) : otherwise;
}
#define HOS_SETTING_START(field, otherwise) start_int(#field, otherwise)
void hos_log(const char *, ...) {}
// (the main screen at boot, for an options file with no output_res=: none known here, so the game's 2560x1440)
constexpr int SM_CXSCREEN = 0, SM_CYSCREEN = 1;
int GetSystemMetrics(int) { return 0; }
volatile uint64_t hos_wide_out = 0;   // (host/hos_main.c: the widescreen picture, 0 = none; nn_applet.c reads it)
#include "host/hos_wide_size.h"
#include "host/shadow_res.h"
#include <stdlib.h>
#include <string.h>
extern "C" {
/* (the Shadows mod's answers, game/crates/longshot-game's game_shadow_res_*, whose own test checks these sizes) */
int game_shadow_res_switch(const char *t) { return !t || !*t ? 0 : !strcmp(t, "0") ? -1 : atoi(t); }
uint32_t game_shadow_res_wide(uint32_t w, uint32_t h) {
    static const uint32_t k[][3] = {{3440, 1440, 4512}, {5120, 1440, 5120}, {7680, 2160, 5120}, {5120, 2160, 4496},
                                    {7680, 1440, 5120}, {3840, 1080, 5120}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (k[i][0] == w && k[i][1] == h) return k[i][2];
    return 4096;   /* (16:9 and narrower) */
}
}
''' + host[host.index("/* (longshot) The Output resolution's line as the run has it"):host.index("HLE(_ZN2nn2oe16GetOperationModeEv)")] + r'''
int main(int argc, char **argv) {
    assert(argc == 7);
    const int mode = atoi(argv[1]), pool = atoi(argv[5]);   // (mode: 0 the game's own size, else a size of its own)
    const unsigned w = atoi(argv[2]), h = atoi(argv[3]);
    assert(output_mode() == (mode != 0));
    assert(hos_output_size(0) == w && hos_output_size(1) == h);
    // (512 MB at least, 900 MB at most above 4K: nn_applet.c; and room for Highest's 4096 sun shadows, 84 MB, within 900 MB:
    // issue 2274, host/shadow_res.h)
    const bool sixteen = !getenv("HOS_SHADOW_RES") && !getenv("HOS_RT_POOL_MB") && pool + 84 <= 900;
    assert(hos_rt_pool_size(305ull << 20) == ((uint64_t)(sixteen ? pool + 84 : pool) << 20));
    if (w == 5120 && h == 1440 && !getenv("HOS_SHADOW_RES") && !getenv("HOS_RT_POOL_MB")) {   // (issue 2274: room for the sun's larger map, host/shadow_res.h; pictures of no more pixels than the output's, the same pool under them)
        assert(hos_shadow_res_granted == (sixteen ? 4096u : 0u));   // (a 16:9 picture: 4096)
        hos_wide_out = (uint64_t)1440 << 32 | 5120;   // (a 32:9 picture: 5120, 192 MB more, where the pool stays within 900 MB)
        const bool room = pool + 192 <= 900;
        assert(hos_rt_pool_size(305ull << 20) == ((uint64_t)(room ? pool + 192 : pool) << 20) && hos_shadow_res_granted == (room ? 5120u : 0u));
        hos_wide_out = (uint64_t)1440 << 32 | 3440;   // (21:9: 4512, 125 MB more)
        assert(hos_rt_pool_size(305ull << 20) == ((uint64_t)(pool + 125 <= 900 ? pool + 125 : pool) << 20));
        hos_wide_out = 0;
        assert(hos_rt_pool_size(305ull << 20) == ((uint64_t)(sixteen ? pool + 84 : pool) << 20));
    }
    // (what the game saves for a choice: the size, which the host reads back as the same one)
    uint32_t sw = 0, sh = 0;
    assert(hos_output_parse(argv[6], &sw, &sh) == (mode != 0));
    if (mode) assert(sw == w && sh == h);
}
'''
    # (saved, handheld, the run's output_res (LONGSHOT_SET), a size of its own (0: the game's), the size, its label, the pool for
    # 305 MB, what the game saves)
    cases = (
        ("0", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (the numbers saved before)
        ("1", 0, None, 2, 2560, 1440, "2560x1440", 512, "2560x1440"),
        ("2", 0, None, 3, 3840, 2160, "3840x2160", 687, "3840x2160"),
        ("3", 0, None, 1, 1920, 1080, "1920x1080", 512, "1920x1080"),
        ("4", 0, None, 4, 5120, 1440, "5120x1440", 610, "5120x1440"),
        ("5", 0, None, 5, 5120, 2880, "5120x2880", 900, "5120x2880"),   # (#1670's 5K)
        ("6", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),
        ("1", 0, "3", 1, 1920, 1080, "1920x1080", 512, "1920x1080"),
        ("3", 1, "3", 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (handheld: the game's own)
        ("4", 1, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),
        ("2048x1152", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (sizes)
        ("1920x1080", 0, None, 1, 1920, 1080, "1920x1080", 512, "1920x1080"),
        ("3840x2160", 0, None, 3, 3840, 2160, "3840x2160", 687, "3840x2160"),
        ("5120X1440", 0, None, 4, 5120, 1440, "5120x1440", 610, "5120x1440"),
        ("5120x2880", 0, None, 5, 5120, 2880, "5120x2880", 900, "5120x2880"),
        ("3440x1440", 0, None, 6, 3440, 1440, "3440x1440", 512, "3440x1440"),   # (the player's own)
        ("1366x768", 0, None, 6, 1360, 768, "1360x768", 512, "1360x768"),   # (a multiple of 8, rounded down)
        ("5120x2160", 0, None, 6, 5120, 2160, "5120x2160", 900, "5120x2160"),   # (between the two 5120s)
        ("0", 0, "5120x2880", 5, 5120, 2880, "5120x2880", 900, "5120x2880"),
        ("2560x1080", 0, None, 6, 2560, 1080, "2560x1080", 512, "2560x1080"),   # (2560 wide, not 1440 high)
        ("2560x1600", 0, None, 6, 2560, 1600, "2560x1600", 512, "2560x1600"),
        ("320x200", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (out of range: the game's own)
        ("9999x9999", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),
        ("7680x4320", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (more than 7680x2160's pixels)
        ("6144x2560", 0, None, 6, 6144, 2560, "6144x2560", 900, "6144x2560"),   # (under 7680x2160's pixels)
        ("7680x2160", 0, None, 6, 7680, 2160, "7680x2160", 900, "7680x2160"),   # (32:9 native: kept, pool at 900 MB)
        ("640x4320", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (narrower than 5:4)
        ("5760x1080", 0, None, 6, 5760, 1080, "5760x1080", 515, "5760x1080"),
        ("7680x1440", 0, None, 6, 7680, 1440, "7680x1440", 900, "7680x1440"),   # (5120x2160's pixels: full size)
        ("7688x1440", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (wider than 48:9)
        ("3840 x 2160", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (not a size)
        ("abc", 0, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),
        ("5120x2880", 1, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),
        (None, 0, None, 2, 2560, 1440, "2560x1440", 512, "2560x1440"),   # (none chosen, a new install: the game's 2560x1440)
        (None, 1, None, 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (handheld: its own, as before)
        (None, 0, "2048x1152", 0, 2560, 1440, "2048x1152 (reduced)", 512, "2048x1152"),   # (the reduced size, asked for)
    )
    # (none chosen, a new install: the game's 2560x1440, or the screen's own size where that has fewer pixels, host and menu alike)
    # (none chosen, a new install: the game's 2560x1440, or the screen's own size where that has fewer pixels; the
    # capabilities' boot_output_w/h say the same (api services/output.rs default_size) and the game keeps it as
    # output_res= when none chose one: settings_now.rs output_fact)
    text = host[host.index("static int output_mode(void)"):]
    if "hos_output_default(" not in text[:text.index("\n}\n")]:
        raise SystemExit("host/nn_applet.c output_mode: an Output resolution none chose does not follow hos_output_default")
    # (the console's launcher gives its size with HOS_OUTPUT_RES, which the Handheld profile leaves unread: it starts the game docked)
    app = (ROOT / "xbox/app/launcher.cpp").read_text(encoding="utf-8")
    if 'set_env(L"HOS_OUTPUT_RES"' not in app or 'set_env(L"HOS_HANDHELD", L"0")' not in app:
        raise SystemExit("xbox/app/launcher.cpp: a saved Handheld profile draws at 1536x864, not at the launcher's size")
    rules = (ROOT / "game/crates/longshot-game/src/settings_now.rs").read_text(encoding="utf-8")
    fact = rules[rules.index("fn output_fact("):]
    fact = fact[:fact.index("\n    }\n")]
    if "caps.boot_output_w" not in fact or 'self.put("output_res"' not in fact or "!chosen" not in fact:
        raise SystemExit("settings_now.rs output_fact: an Output resolution none chose is not the capabilities' boot size")
    rule = r'''
#include <cassert>
#include <cstdio>
#include "host/hos_wide_size.h"
#include "host/shadow_res.h"
int main() {
    uint32_t w = 1, h = 1;
    const auto is = [&](uint32_t sw, uint32_t sh, uint32_t ew, uint32_t eh) {
        hos_output_default(sw, sh, &w, &h);
        return w == ew && h == eh;
    };
    assert(is(1280, 800, 1280, 800));     // (a Steam Deck)
    assert(is(1920, 1080, 1920, 1080));   // (1080p: fewer pixels than 2560x1440)
    assert(is(1366, 768, 1360, 768));     // (a multiple of 8)
    assert(is(1920, 1200, 1920, 1200));   // (16:10 at 1200)
    assert(is(2560, 1080, 2560, 1080));   // (21:9 at 1080: fewer pixels still)
    assert(is(2048, 1152, 2048, 1152));   // (which both sides read as the game's own reduced size: output_mode, output_choice_of)
    assert(is(2560, 1440, 2560, 1440));   // (the game's picture)
    assert(is(3840, 2160, 2560, 1440));   // (larger: the game's picture, not the screen's)
    assert(is(3440, 1440, 2560, 1440));   // (21:9 at 1440: more pixels; the Aspect ratio widens the game's)
    assert(is(0, 0, 2560, 1440));         // (not known)
    assert(is(800, 1280, 2560, 1440));    // (portrait: no size the game takes)
    std::printf("the Output resolution none chose: the game's 2560x1440, the screen's below it\n");
}
'''
    with tempfile.TemporaryDirectory(prefix="output-default-") as tmp:
        source, exe = Path(tmp) / "rule.cpp", Path(tmp) / "rule.exe"
        source.write_text(rule, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-include", ENV_ON_H, "-I", str(ROOT), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    with tempfile.TemporaryDirectory(prefix="output-resolution-") as tmp:
        work = Path(tmp)
        source, exe = work / "fixture.cpp", work / "fixture.exe"
        source.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-include", ENV_ON_H, "-I", str(ROOT), str(source), "-o", str(exe)], check=True)
        for saved, handheld, override, mode, w, h, label, pool, writes in cases:
            (work / "longshot_options.ini").write_text(   # (saved None: no output_res= line, a new install)
                ("" if saved is None else f"output_res={saved}\n") + f"handheld_profile={handheld}\n", encoding="ascii")
            env = os.environ.copy()
            for key in ("TEST_RUN_OUTPUT_RES", "HOS_HANDHELD", "HOS_RT_POOL_MB", "HOS_SHADOW_RES"):
                env.pop(key, None)
            if override is not None:
                env["TEST_RUN_OUTPUT_RES"] = override
            subprocess.run([str(exe), str(mode), str(w), str(h), label, str(pool), writes], cwd=work, env=env, check=True)
    print("PASS: output sizes and the numbers saved before, sizes of the player's own, what the game saves, 1080p "
          "override, handheld and render-target budgets")


if __name__ == "__main__":
    main()

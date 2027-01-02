"""A Debug row read before the menu loads (gpu/vk/vk_draw.cpp switch_env_on): the start's value, a switch over it.

The real switch_env_on and desc_reuse_level from gpu/vk/vk_draw.cpp are compiled over a stub of the start's snapshot
(settings_start); each case gives the snapshot's descriptor_reuse and sampler_cache and checks the level the renderer takes
for descriptor reuse (2 the row's On, 1 its Off, 0 never) and the sampler cache:

- the start's values as they are (an older file's old default moved by the game first: longshot-game options_store.rs
  migrate, whose test an_older_files_values_move_as_the_renderer_moved_them holds descriptor_reuse's version 4);
- RX_VK_DESC_REUSE over them, with the row's values (0/off its Off, 1 its On) and never;
- the rows applying in play (debug_rows_apply): the menu's values over the start's, unless RX_VK_DESC_REUSE holds the level.

python -I -B tests/test_menu_env_on.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


FIXTURE = r"""
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "longshot_env.h"
using DWORD = unsigned long;
// (the start's snapshot, settings/settings_apply.h settings_start: the case's values)
struct LsSettings { int descriptor_reuse, sampler_cache; };
static const LsSettings& settings_start() {
    static const LsSettings s{atoi(getenv("TEST_DESC_REUSE")), atoi(getenv("TEST_SAMPLER_CACHE"))};
    return s;
}
static void logf(const char*, ...) {}
BODY
LEVEL
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    const int reuse = desc_reuse_level();
    const bool sampler = sampler_cache_on();
    if (reuse != atoi(argv[1]) || sampler != (atoi(argv[2]) != 0)) {
        fprintf(stderr, "FAIL: descriptor reuse level %d (want %s), sampler_cache %d (want %s)\n", reuse, argv[1], sampler, argv[2]);
        return 1;
    }
    // (the menu loaded, then each row changed in play: RX_VK_DESC_REUSE holds the level, the rows' values apply otherwise)
    const bool held = getenv("RX_VK_DESC_REUSE") != nullptr;
    for (const int on : {0, 1, 0}) {
        debug_rows_apply(on, !on);
        const int want = held ? reuse : on ? 2 : 1;
        if (desc_reuse_level() != want || sampler_cache_on() != !on) {
            fprintf(stderr, "FAIL: in play, rows %d/%d: level %d (want %d), sampler_cache %d\n", on, !on, desc_reuse_level(), want,
                    sampler_cache_on());
            return 1;
        }
    }
    return 0;
}
"""

# (the start's descriptor_reuse and sampler_cache, RX_VK_DESC_REUSE or None, descriptor reuse level, sampler cache)
CASES = (
    (1, 0, None, 2, 0),
    (0, 1, None, 1, 1),
    (1, 1, None, 2, 1),
    (0, 0, "1", 2, 0),
    (1, 0, "0", 1, 0),
    (1, 0, "off", 1, 0),
    (0, 0, "never", 0, 0),
    (1, 0, "never", 0, 0),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    body = block(draw, "bool switch_env_on(const char* env_name, int start_value) {")
    # (the rows' atomics and debug_rows_apply, outside the file's anonymous namespace, then the level and the sampler cache's switch)
    start = draw.index("std::atomic<int> desc_reuse_row{-1}")
    level = draw[start:draw.index(block(draw, "int desc_reuse_level() {"))] + block(draw, "int desc_reuse_level() {")
    level = level.replace("} // namespace\n", "").replace("namespace {\n", "") + "\n" + block(draw, "bool sampler_cache_on() {")
    with tempfile.TemporaryDirectory(prefix="menu-env-on-") as tmp:
        work = Path(tmp)
        source, exe = work / "fixture.cpp", work / "fixture.exe"
        source.write_text(FIXTURE.replace("BODY", body).replace("LEVEL", level), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        "-I", str(ROOT / "gpu/vk/compat"), str(source), "-o", str(exe)], check=True)
        for start_reuse, start_sampler, env_value, reuse, sampler in CASES:
            env = os.environ.copy()
            env["TEST_DESC_REUSE"], env["TEST_SAMPLER_CACHE"] = str(start_reuse), str(start_sampler)
            env.pop("RX_VK_DESC_REUSE", None)
            env.pop("RX_VK_SAMPLER_CACHE", None)
            if env_value is not None:
                env["RX_VK_DESC_REUSE"] = env_value
            subprocess.run([str(exe), str(reuse), str(sampler)], cwd=work, env=env, check=True)
    print("PASS: the start's Descriptor reuse and Sampler cache; RX_VK_DESC_REUSE with the row's values, and never; both rows "
          "in play")


if __name__ == "__main__":
    main()

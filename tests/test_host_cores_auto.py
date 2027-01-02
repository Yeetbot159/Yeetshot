"""The cores the game sees (host/hos_thread.c hos_cores), with the host_cores setting at Auto (0, HOS_CORES unset): 8 where
the PC reports at least 8 logical processors, else a Switch 2 application's 6 (main's #2876); a game set up for more
cores (hos_game_cores) over either; host_cores 1 to 8 over everything.

hos_cores is compiled as it is, with the setting, the game's count and the PC's logical processors (sysconf; on Windows
GetActiveProcessorCount, its branch there) stubbed; each case in a process of its own (hos_cores reads once).

python -I -B tests/test_host_cores_auto.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


PRELUDE = r"""
#include <stdio.h>
#include <stdlib.h>
static int setting, game_cores;
static long nproc;
#define HOS_SETTING_START(field, otherwise) setting
static int hos_game_cores(void) { return game_cores; }
#ifdef _WIN32   /* (hos_cores' Windows branch: the logical processors of every group) */
#define ALL_PROCESSOR_GROUPS 0xffff
static unsigned long fake_active_processors(unsigned short group) {
    return group == ALL_PROCESSOR_GROUPS ? (unsigned long)nproc : 0;
}
#define GetActiveProcessorCount fake_active_processors
#else
#include <unistd.h>
static long fake_sysconf(int name) { return name == _SC_NPROCESSORS_ONLN ? nproc : -1; }
#define sysconf fake_sysconf
#endif
"""

MAIN = r"""
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    setting = atoi(argv[1]), game_cores = atoi(argv[2]), nproc = atol(argv[3]);
    printf("%d\n", hos_cores());
    return 0;
}
"""

CASES = [  # (host_cores, the game's count, logical processors) -> the cores the game sees
    ((0, 0, 16), 8, "Auto on 16 logical processors: 8"),
    ((0, 0, 8), 8, "Auto on 8: 8"),
    ((0, 0, 7), 6, "Auto on 7: a Switch 2 application's 6"),
    ((0, 0, 4), 6, "Auto on 4: 6"),
    ((0, 7, 16), 7, "Auto with a game set up for 7: the game's"),
    ((3, 0, 16), 3, "host_cores 3: 3"),
    ((3, 7, 4), 3, "host_cores over the game's count"),
    ((9, 0, 4), 6, "out of range: Auto"),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="cc")
    args = ap.parse_args()
    source = (ROOT / "host/hos_thread.c").read_text(encoding="utf-8")
    body = block(source, "int hos_cores(void)")
    assert "HOS_SETTING_START(host_cores, 0)" in body, "hos_cores reads the host_cores setting"
    with tempfile.TemporaryDirectory(prefix="host-cores-") as temp:
        c = Path(temp) / "t.c"
        exe = Path(temp) / "t"
        c.write_text(PRELUDE + body + MAIN, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-Wall", "-Werror", "-o", str(exe), str(c)], check=True)
        fails = 0
        for (setting, game, nproc), want, what in CASES:
            got = int(subprocess.run([str(exe), str(setting), str(game), str(nproc)], check=True, capture_output=True,
                                     text=True).stdout)
            if got != want:
                print(f"FAIL: {what}: {got}, want {want}")
                fails += 1
    print(f"host_cores_auto: {len(CASES) - fails}/{len(CASES)} passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

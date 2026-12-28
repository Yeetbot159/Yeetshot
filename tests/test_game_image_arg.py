"""Which argument of the game's command line is its image (host/hos_main.c, the argument loop).

The mods' start arguments, --mod-dev and --mod-tests <folder>, are not it: `mod run` passes --mod-dev with no image, and
the game ("cannot open --mod-dev") did not start. This cuts the loop out of hos_main.c and runs it over command lines.
python -I -B tests/test_game_image_arg.py [--cxx c++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "prepare_args.h"
static const char *hos_romfs_dir, *hos_user_dir;
static int hos_trace;
int rx_prepare_shaders(void) { return 0; }
int main(int argc, char **argv) {
    const char *image = NULL;
%s
    printf("%%s\n", image ? image : "(none)");
    return 0;
}
"""

# (arguments, the image taken)
CASES = [
    (["image.bin"], "image.bin"),
    (["--mod-dev"], "(none)"),
    (["--mod-dev", "image.bin"], "image.bin"),
    (["image.bin", "--mod-dev"], "image.bin"),
    (["--mod-tests", "a-folder"], "(none)"),
    (["--mod-tests", "a-folder", "image.bin"], "image.bin"),
    (["--romfs", "a-folder", "--set", "a/b:c=1", "--mod-dev"], "(none)"),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    cxx = parser.parse_args().cxx
    if not shutil.which(cxx):
        raise SystemExit("no C++ compiler: " + cxx)
    source = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    loop = between(source, "    for (int i = 1; i < argc; i++) {\n        if (!strcmp(argv[i], \"--romfs\") && i + 1",
                   "    static char beside_image")
    with tempfile.TemporaryDirectory() as folder:
        code, program = Path(folder) / "image_arg.cpp", Path(folder) / "image_arg"
        code.write_text(HARNESS % loop, encoding="utf-8")
        subprocess.run([cxx, "-std=c++17", "-I", str(ROOT / "host"), str(code), "-o", str(program)], check=True)
        wrong = []
        for args, want in CASES:
            got = subprocess.run([str(program), *args], check=True, capture_output=True, text=True).stdout.strip()
            if got != want:
                wrong.append("%s: image %s, not %s" % (" ".join(args), got, want))
    if wrong:
        raise SystemExit("\n".join(wrong))
    print("OK: %d command lines" % len(CASES))


if __name__ == "__main__":
    main()

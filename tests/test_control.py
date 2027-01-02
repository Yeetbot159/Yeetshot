"""The control bridge (host/control.c) against a fake game, over its real transport: tests/control_test.c is built with
host/control.c (HOS_CONTROL_NO_GAME: no game behind it) and drives it as a client, each connection handed to the bridge
as the builder hands them (a thread of the test listens, as build_core::control does; the game never listens). Valid
commands, malformed JSON, unknown commands, oversized lines, clients that disconnect mid-command or never read, too many
clients, clients handed before the bridge starts (Linux), quit, relaunch (refused by a game that cannot, and the
connection ended before the game's relaunch runs), and guest memory at each HOS_CONTROL_MEM level. Linux hands Unix
sockets, Windows named pipe instances; the endpoint's own security is build_core::control's tests'. Off Windows, with
LONGSHOT_MINGW=<llvm-mingw> set, host/control.c and tests/control_test.c are also compiled for x86_64-w64-mingw32 as
here (-Werror, objects only: the Windows transport and the test's Windows builder stand-in); without it that step says
SKIP.

python -I -B tests/test_control.py [--cc gcc] [--source-root OTHER_CHECKOUT]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT, help="compile the bridge and its header from this checkout")
    a = p.parse_args()
    windows = os.name == "nt"
    if not windows:
        mingw = os.environ.get("LONGSHOT_MINGW")
        cc = Path(mingw) / "bin" / "x86_64-w64-mingw32-clang" if mingw else None
        if not cc or not cc.exists():
            print("SKIP: the Windows compile of the bridge and its test (no LONGSHOT_MINGW=<llvm-mingw>)")
        else:
            with tempfile.TemporaryDirectory(prefix="ctl-win-") as out:
                for src in (ROOT / "tests" / "control_test.c", a.source_root / "host" / "control.c"):
                    subprocess.run([str(cc), "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                                    "-Wno-missing-field-initializers", "-D_CRT_SECURE_NO_WARNINGS", "-DHOS_CONTROL_NO_GAME",
                                    "-I", str(a.source_root / "host"), "-c", str(src),
                                    "-o", os.path.join(out, src.stem + ".o")], check=True)
            print("PASS: host/control.c and tests/control_test.c compile for Windows (x86_64-w64-mingw32, -Werror)")
    # (Linux: a short folder, a Unix socket's path is at most 107 bytes: the temporary folder ($TMPDIR) when it is short
    # enough, else /tmp. Windows: the pipes are named after the process)
    short = windows or len(tempfile.gettempdir()) <= 48 or not os.path.isdir("/tmp")
    with tempfile.TemporaryDirectory(prefix="ctl-", dir=None if short else "/tmp") as tmp:
        exe = os.path.join(tmp, "control_test.exe" if windows else "control_test")
        libs = ["-ladvapi32"] if windows else ["-lpthread", "-lm"]
        warnings = ["-Wno-format-truncation"] if "clang" not in Path(a.cc).name else []
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-D_GNU_SOURCE", "-D_CRT_SECURE_NO_WARNINGS", "-DHOS_CONTROL_NO_GAME", "-I", str(a.source_root / "host"),
                        str(ROOT / "tests" / "control_test.c"), str(a.source_root / "host" / "control.c"), "-o", exe]
                       + warnings + libs, check=True)
        # (the general cases, quit, relaunch, the level unit, and the memory cases at each HOS_CONTROL_MEM level)
        runs = [([], None), (["quit"], None), (["relaunch"], None), (["level"], None),
                (["mem"], None), (["mem"], "ro"), (["mem"], "rw"), (["mem"], "bogus")]
        if not windows:
            runs.append((["handed"], None))   # (clients the builder hands over, the first before the bridge starts)
        for case, mem in runs:
            folder = tempfile.mkdtemp(dir=tmp)
            env = dict(os.environ)
            env.pop("HOS_CONTROL_MEM", None)
            if mem is not None:
                env["HOS_CONTROL_MEM"] = mem
            r = subprocess.run([exe, folder] + case, capture_output=True, text=True, timeout=180, env=env)
            print(r.stdout, end="")
            print(r.stderr, end="", file=sys.stderr)
            if r.returncode:
                label = " ".join(case) or "(the cases)"
                print("FAIL: control_test %s%s exited %d" % (label, " HOS_CONTROL_MEM=%s" % mem if mem else "", r.returncode),
                      file=sys.stderr)
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

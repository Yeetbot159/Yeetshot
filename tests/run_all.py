"""Every game-free check in one run: each tests/test_*.py in its own process, the C++ unit tests under
gpu/vk/tests and a byte-compile of every tracked Python file. All of them run even when one fails; the failures are
printed whole at the end, with a table of every check (slowest first). $GITHUB_STEP_SUMMARY, when it is set, gets the\nfailures first, each with its first error line, then that table.
Exits 1 when anything failed. On Linux a check that ends or times out takes every process it started with it.

    python -I -B tests/run_all.py [--jobs N] [--timeout SECONDS] [--strict] [--no-skip] [--shard K/N]
                                  [--list] [--junit FILE] [--exact] [name ...]
    python -I -B tests/run_all.py --container [any of these]   (Linux: in a container with CI's tools, scripts/linux/checks.sh)
    python -I -B tests/run_all.py --changed [BASE]   (only the checks that read files changed since BASE: main on the
                                                     remote that points at Longshot, else origin/main)

A name picks the checks whose path contains it (--exact: only a check whose path is exactly the name; with names given
and none matching, nothing runs and it exits 2). --strict: a check that needs a tool this PC lacks (a compiler, the
SPIR-V or Vulkan headers, spirv-val) fails instead of being skipped (CI installs them all). --no-skip runs the checks a
test skips on this OS too. --list prints the checks a run would start, one a line, and runs none. --junit FILE also
writes the results as JUnit XML. Standard library only: no package is installed for the runner itself.

The shader recompiler's SPIR-V fixtures (tests/global_load_16, native_suatom, f2i_immediate, narrow_types) are four checks:
each built with cmake (CC, CXX), its program run to emit the modules, and every module checked by spirv-val (Linux).

A test says what it needs in its own file, with up to four top-level assignments of plain literals (after its
docstring and imports). The runner reads them with ast and never imports the test; a test that declares none runs with
no arguments and its own defaults.

    RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]   # its command-line arguments
    RUN_ALL_ARGS = {"linux": ["--cc", "gcc"], "windows": ["--cargo", "{cargo}"]}  # or per OS
    RUN_ALL_MODULES = ["zstandard"]                                       # Python packages it imports
    RUN_ALL_SKIP = {"windows": "needs spirv-val: checked on Linux"}       # OS ("linux", "windows") -> why it is skipped
    RUN_ALL_ALONE = True                                                  # it measures time or CPU: run alone, after
                                                                          # the others, one at a time

{name} in an argument is a tool or folder find_tools looks for (cc, cxx, clang, vulkan_headers, spirv_headers, spirv_val,
glslang, dav1d, cargo, windres, llvm_mc, llvm_nm, cmake; clang is a C compiler that is clang on every OS, $CLANG else PATH's, for the checks
that link an object clang made); a check whose tool, compiler (the word after --cc or --cxx) or module is missing here is skipped, or fails
with --strict. A check skipped on both OSes (a GPU, the game) names both. A declaration that is not a plain literal of
that shape, names an unknown placeholder or OS, or any other RUN_ALL_ name, stops the run with the file and line; so
does one set or changed anywhere but its own top-level line (inside an if or a try, .append(...), +=, a subscript).
Only the tests a run picks (by name) are read: a bad declaration elsewhere does not stop it. A test that does not parse
fails, on every OS, without running.

The slowest checks start first, so a long one does not begin last and run on alone: tests/run_all_times.json has each
OS's checks of 2 s or more, as CI last measured them (a check not in it counts as 1 s). --shard K/N runs the K-th of N
parts, which split the checks by those times so the parts take about as long (CI runs Windows in parts); every check is
in exactly one part, whatever the times say, so stale times only make the parts uneven. After a full run on one OS,
--write-times puts that run's times in the file, for that OS.

Each check starts through tests/check_cache_boot.py, which sends its compiler calls (and the C++ checks' own) through
tests/check_cache.py: a compile keyed by its preprocessed source, flags and compiler, kept in a folder shared by every
worktree, so a compile done before is copied instead of run. The summary ends with its hits and misses.
LONGSHOT_CHECK_CACHE=<dir> moves it; LONGSHOT_CHECK_CACHE=0 starts each check as `python -I -B <check>` again.

The byte-compile of every tracked .py is listed as BYTE_COMPILE_ATOM, a name with no spaces, so it can be passed on a
command line (--exact).
"""
import argparse
import ast
import concurrent.futures
import importlib.util
import itertools
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from compiler_command import parse_compiler  # noqa: E402
WINDOWS = os.name == "nt"
OS = "windows" if WINDOWS else "linux"

# What a check needs is declared in the test file itself, as top-level literals the runner reads with ast (the test is
# never imported): see the docstring above and read_declarations below.
DECLARATIONS = ("RUN_ALL_ARGS", "RUN_ALL_MODULES", "RUN_ALL_SKIP", "RUN_ALL_ALONE")
# (a list's or a dict's methods that change it in place: a declaration changed that way is not what the runner reads)
MUTATORS = {"append", "extend", "insert", "remove", "pop", "clear", "update", "setdefault", "popitem", "sort",
            "reverse", "__setitem__", "__delitem__", "__iadd__", "__ior__"}
OSES = ("linux", "windows")

# (each OS's measured seconds per check, for the order and the --shard split: see the docstring)
TIMES = os.path.join(ROOT, "tests", "run_all_times.json")
BYTE_COMPILE_ATOM = "tests/byte_compile_tracked.py"
DEFAULT_SECS = 1.0   # (a check not in TIMES: most take about that or less)
TIMES_MIN = 2.0      # (--write-times keeps only the checks that took this long or longer)
# (the checks' compiles through tests/check_cache.py; None when it is turned off, or not beside this file)
BOOT = os.path.join(ROOT, "tests", "check_cache_boot.py")
try:
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import check_cache
except ImportError:
    check_cache = None
finally:
    sys.path.pop(0)

# Retired: the central tables these declarations replaced. They stay, empty, so that an entry a branch from before the
# move adds here stops the run and says where it belongs, instead of being dropped without a word. Do not add to them.
ARGS = {}
MODULES = {}
SKIP = {}

def which(*names):
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def header_dir(env, name, probe, deps_name=None):
    """A headers folder: the environment variable, else tools.lock's headers (LONGSHOT_HEADERS, else the checkout's
    tools/headers: mise run tools), else the pinned copy `mise run test-deps` fetches into the checkout's _deps/"""
    if os.environ.get(env):
        return os.environ[env]
    for headers in (os.environ.get("LONGSHOT_HEADERS"), os.path.join(ROOT, "tools", "headers")):
        d = os.path.join(headers or "", name)
        if headers and os.path.isdir(d) and os.listdir(d):
            inc = os.path.join(d, sorted(os.listdir(d))[-1], "include")
            if os.path.exists(os.path.join(inc, probe)):
                return inc
    if deps_name:
        inc = os.path.join(ROOT, "_deps", deps_name, "include")
        if os.path.exists(os.path.join(inc, probe)):
            return inc
    return None


def dav1d_prefix():
    """A dav1d to build against (its include/dav1d/dav1d.h, and lib/libdav1d.a or the system's -ldav1d): LONGSHOT_DAV1D, else
    tools.lock's ffmpeg's (LONGSHOT_FFMPEG, else the checkout's tools/ffmpeg: mise run tools), the system's"""
    roots = [os.environ.get("LONGSHOT_DAV1D"), os.environ.get("LONGSHOT_FFMPEG"), os.path.join(ROOT, "tools", "ffmpeg"),
             "/usr"]
    for r in roots:
        if r and os.path.exists(os.path.join(r, "include", "dav1d", "dav1d.h")) and native_static(os.path.join(r, "lib", "libdav1d.a")):
            return r
    return None


def native_static(path):
    """Whether a static library, if there is one, is this OS's to link: on Linux and macOS not a Windows one (the CPM cache of
    a checkout that installed the windows-x64 bundle holds llvm-mingw's COFF objects, which a native link cannot take)"""
    if WINDOWS or not os.path.isfile(path):
        return True
    with open(path, "rb") as f:
        head = f.read(1 << 20)
    return (b"\x7fELF" in head) if sys.platform.startswith("linux") else (b"\xcf\xfa\xed\xfe" in head)


def bundled_mingw():
    """(windows) The checkout's tools/llvm-mingw (mise run tools) as LONGSHOT_MINGW for every check, as the builder gives it
    to the build (CONTRIBUTING.md: the variable, or that folder). Without it a check that builds with
    toolchain.native_target() asks that folder's clang, found on PATH, for the MSVC target: "'algorithm' file not found".
    LONGSHOT_MINGW set already wins; LONGSHOT_MSVC=1 (the Visual Studio route) and a folder without its clang leave it unset"""
    if not WINDOWS or os.environ.get("LONGSHOT_MINGW") or os.environ.get("LONGSHOT_MSVC") == "1":
        return
    here = os.path.join(ROOT, "tools", "llvm-mingw")   # (mise run tools)
    if os.path.isfile(os.path.join(here, "bin", "clang.exe")):
        os.environ["LONGSHOT_MINGW"] = here


def find_tools():
    return {
        "dav1d": None if WINDOWS else dav1d_prefix(),
        "spirv_headers": header_dir("LONGSHOT_SPIRV_HEADERS", "spirv-headers", os.path.join("spirv", "unified1", "spirv.h"), "spirv-headers"),
        "vulkan_headers": header_dir("LONGSHOT_VULKAN_HEADERS", "vulkanheaders", os.path.join("vulkan", "vulkan.h"), "vulkan-headers"),
        "spirv_val": which("spirv-val"),
        # (tools.lock's, mise run tools, else the PATH's)
        "glslang": which(os.path.join(ROOT, "toolchain", "glslang", "bin", "glslangValidator"), "glslangValidator", "glslang"),
        "cc": os.environ.get("CC") or which("gcc", "clang"),
        "cxx": which(os.environ.get("CXX", ""), "clang++", "g++", "c++"),
        "clang": which(os.environ.get("CLANG", ""), "clang", "clang-23"),
        "cargo": which("cargo"),
        "windres": which("windres"),
        "llvm_mc": os.environ.get("LLVM_MC") or which("llvm-mc"),
        "llvm_nm": os.environ.get("LLVM_NM") or which("llvm-nm"),
        "cmake": which("cmake"),
    }


class Check:
    def __init__(self, name, run, why_skip=None):
        self.name, self.run, self.why_skip = name, run, why_skip
        self.status, self.secs, self.output = "skip", 0.0, ""
        self.alone = False


class DeclarationError(Exception):
    pass


def read_declarations(path, rel, tools):
    """A test's RUN_ALL_ARGS, RUN_ALL_MODULES and RUN_ALL_SKIP (see the docstring), from its top-level assignments,
    checked against the placeholders in tools and the OSes in OSES. {"args": [...], "modules": [...], "skip": {os:
    why}}, empty where the test declares nothing. A file that does not parse declares nothing and says why in
    "unparsed" (its check fails with that, on every OS, without running); a bad declaration raises DeclarationError naming
    the file and line."""
    found = {"args": [], "modules": [], "skip": {}, "alone": False, "unparsed": None}
    with open(path, "rb") as f:
        source = f.read()
    try:
        tree = ast.parse(source, rel)
    except (SyntaxError, ValueError) as e:
        found["unparsed"] = "%s: does not parse (%s), so its RUN_ALL_ declarations cannot be read" % (rel, e)
        return found
    seen = set()

    def bad(node, what):
        return DeclarationError("%s:%d: %s" % (rel, node.lineno, what))

    def declared(node):
        return isinstance(node, ast.Name) and node.id.startswith("RUN_ALL_")
    # (at module level but not a top-level NAME = literal: inside an if or a try, a RUN_ALL_ARGS.append(...), a del. The
    # runner reads only the top level, so these would be ignored without a word. The top level's own forms are checked
    # below; a function's or a class's own names are not declarations and are left alone)
    top_targets = {id(n) for top in tree.body if isinstance(top, (ast.Assign, ast.AnnAssign, ast.AugAssign))
                   for t in (top.targets if isinstance(top, ast.Assign) else [top.target]) for n in ast.walk(t)}

    def module_level(node):
        yield node
        for child in ast.iter_child_nodes(node):
            if not isinstance(child, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef, ast.Lambda)):
                yield from module_level(child)
    for node in module_level(tree):
        if id(node) in top_targets:
            continue
        if declared(node) and not isinstance(node.ctx, ast.Load):
            raise bad(node, "%s must be assigned at the top level of the file, as NAME = literal" % node.id)
        elif isinstance(node, (ast.Subscript, ast.Attribute)) and declared(node.value) \
                and not isinstance(node.ctx, ast.Load):
            raise bad(node, "%s must be assigned once, alone, as NAME = literal" % node.value.id)
        elif isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and declared(node.func.value) \
                and node.func.attr in MUTATORS:
            raise bad(node, "%s is changed after it is set (.%s): write the whole literal in one assignment"
                      % (node.func.value.id, node.func.attr))
    for node in tree.body:
        if isinstance(node, ast.Assign):
            targets, value = node.targets, node.value
        elif isinstance(node, (ast.AnnAssign, ast.AugAssign)):
            targets, value = [node.target], node.value
        else:
            continue
        names = [n.id for t in targets for n in ast.walk(t) if isinstance(n, ast.Name) and n.id.startswith("RUN_ALL_")]
        if not names:
            continue
        name = names[0]
        if name not in DECLARATIONS:
            raise bad(node, "%s is not a run_all.py declaration (%s)" % (name, ", ".join(DECLARATIONS)))
        if not isinstance(node, (ast.Assign, ast.AnnAssign)) or value is None or len(targets) != 1 \
                or not isinstance(targets[0], ast.Name):
            raise bad(node, "%s must be assigned once, alone, as NAME = literal" % name)
        if name in seen:
            raise bad(node, "%s is assigned twice" % name)
        seen.add(name)
        try:
            v = ast.literal_eval(value)
        except (ValueError, TypeError, SyntaxError, MemoryError, RecursionError):
            raise bad(node, "%s must be a plain literal (no names, calls or expressions)" % name) from None
        if name == "RUN_ALL_SKIP":
            if not isinstance(v, dict) or not all(isinstance(k, str) and isinstance(w, str) and w.strip()
                                                  for k, w in v.items()):
                raise bad(node, 'RUN_ALL_SKIP must be a dict of OS -> reason, e.g. {"windows": "why"}')
            unknown = sorted(k for k in v if k not in OSES)
            if unknown:
                raise bad(node, "RUN_ALL_SKIP names an unknown OS %s (known: %s)" % (", ".join(map(repr, unknown)),
                                                                                    ", ".join(OSES)))
            found["skip"] = dict(v)
            continue
        if name == "RUN_ALL_ALONE":
            if v is not True:
                raise bad(node, "RUN_ALL_ALONE must be True (or not set)")
            found["alone"] = True
            continue
        if name == "RUN_ALL_ARGS" and isinstance(v, dict):
            if not all(isinstance(k, str) and isinstance(a, list) and all(isinstance(x, str) for x in a)
                       for k, a in v.items()):
                raise bad(node, "RUN_ALL_ARGS must be a dict of OS -> list of strings")
            unknown = sorted(k for k in v if k not in OSES)
            if unknown:
                raise bad(node, "RUN_ALL_ARGS names an unknown OS %s (known: %s)" % (", ".join(map(repr, unknown)),
                                                                                    ", ".join(OSES)))
            arg_lists = list(v.values())
            selected = v.get(OS, [])
        else:
            arg_lists = [v]
            selected = v
        if not all(isinstance(a, list) and all(isinstance(x, str) for x in a) for a in arg_lists):
            raise bad(node, "%s must be a list of strings" % name)
        if name == "RUN_ALL_ARGS":
            unknown = sorted({x.strip("{}") for a in arg_lists for x in a if x.startswith("{")} - set(tools))
            if unknown:
                raise bad(node, "RUN_ALL_ARGS names an unknown placeholder %s (known: %s)"
                          % (", ".join("{%s}" % u for u in unknown), ", ".join(sorted(tools))))
            found["args"] = list(selected)
        else:
            found["modules"] = list(v)
    return found


def stale_tables():
    """Entries a branch from before the move still adds to the retired ARGS, MODULES or SKIP: what to declare instead"""
    out = []
    for table, decl in ((ARGS, "RUN_ALL_ARGS"), (MODULES, "RUN_ALL_MODULES"), (SKIP, "RUN_ALL_SKIP")):
        for rel, v in table.items():
            if decl == "RUN_ALL_SKIP" and isinstance(v, tuple) and len(v) == 2:
                v = {o: v[1] for o in sorted(v[0])}
            out.append("%s: declare it in the test: %s = %r" % (rel, decl, v))
    return out


def python_check(rel, decl, tools, timeout):
    args, missing = [], []
    for a in decl["args"]:
        if a.startswith("{"):
            v = tools.get(a.strip("{}"))
            if not v:
                missing.append(a.strip("{}"))
            args.append(v or "")
        else:
            args.append(a)
    # (a compiler named by the arguments, or the test's own default one, must be on PATH)
    for i, a in enumerate(args[:-1]):
        if a in ("--cc", "--cxx"):
            try:
                command = parse_compiler(args[i + 1]) if a == "--cc" else [args[i + 1]]
            except ValueError:
                missing.append("invalid compiler setting: " + args[i + 1])
                continue
            if not command or not which(command[0]):
                missing.append(args[i + 1])
    missing += [m for m in decl["modules"] if importlib.util.find_spec(m) is None]

    def run():
        boot = [BOOT] if cache_root() else []
        return run_check([sys.executable, "-I", "-B"] + boot + [os.path.join(ROOT, rel)] + args, timeout)
    return run, missing


# (Linux) A check's processes end with it: when it times out, and what it left running when it ends.
# subprocess.run's timeout kills the check alone, and a child it was waiting for ran on with no end
# (tests/test_recorder_sync.py's broken recorder hangs on purpose until the check's own 30 s timeout). Each check's
# processes carry a token in their environment, which they keep when their parent ends or they leave the process
# group, so they are found in /proc; the descendants of the check and of each of those are found by their parents too
# (one started with another environment). The checks stay in the runner's process group, so Ctrl-C and a kill of the
# group reach them as before. Elsewhere (Windows, macOS) a check runs as subprocess.run runs it.
CHECKS_ENV = "LONGSHOT_RUN_ALL_CHECKS"   # (space-separated: a runner run by a check adds its own token)
CHECK_IDS = itertools.count()
# (one scan at a time: the runner's threads share one interpreter, and scans at once slow each other down many times over)
SCAN_LOCK = threading.Lock()
PROC = sys.platform.startswith("linux") and os.path.isdir("/proc")


def run_check(cmd, timeout):
    if not PROC:
        return subprocess.run(cmd, cwd=ROOT, timeout=timeout, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              stdin=subprocess.DEVNULL)
    token = "%d.%d" % (os.getpid(), next(CHECK_IDS))
    env = dict(os.environ)
    env[CHECKS_ENV] = (env.get(CHECKS_ENV, "") + " " + token).strip()
    with subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          stdin=subprocess.DEVNULL) as p:
        try:
            out, _ = p.communicate(timeout=timeout)
        except BaseException:   # (the timeout, with the output so far: not waited for again, as a child may hold it)
            end_check(p.pid, token)
            p.wait()
            raise
        end_check(None, token)
        return subprocess.CompletedProcess(cmd, p.returncode, out)


def check_processes(root, token):
    """the live processes (not zombies) of the check: root, any process of ours with the token, and their descendants"""
    with SCAN_LOCK:
        return scan_processes(root, token)


def scan_processes(root, token):
    me, uid, parent, found = os.getpid(), os.getuid(), {}, set()
    key, mine = CHECKS_ENV.encode() + b"=", token.encode()
    for d in os.listdir("/proc"):
        if not d.isdigit() or int(d) == me:
            continue
        pid = int(d)
        try:
            if os.stat("/proc/%d" % pid).st_uid != uid:   # (only our own: the rest cannot be the check's, nor be killed)
                continue
            with open("/proc/%d/stat" % pid, "rb") as f:
                stat = f.read().rsplit(b")", 1)[1].split()
            if stat[0] == b"Z":
                continue
            parent[pid] = int(stat[1])
            with open("/proc/%d/environ" % pid, "rb") as f:
                env = f.read().split(b"\0")
            if any(e.startswith(key) and mine in e[len(key):].split() for e in env):
                found.add(pid)
        except (OSError, IndexError, ValueError):   # (ended while read, or not ours to read)
            continue
    if root in parent:
        found.add(root)
    grew = True
    while grew:   # (a descendant started with another environment, by its parent)
        more = {pid for pid, pp in parent.items() if pp in found and pid not in found}
        found |= more
        grew = bool(more)
    return found


def end_check(root, token):
    """SIGKILL to each of the check's processes, again until none is left: one started while they were being ended is
    found the next time, and a last look after the first empty one finds one whose environment read back empty in the
    middle of an execve. Given up once five rounds in a row (about 0.2 s) end none (a process that cannot be killed, as one in
    uninterruptible sleep). A PID is read and killed a moment apart: one reused in between could be hit, as with any
    kill by PID"""
    last, empty, stuck = None, 0, 0
    for _ in range(100):
        procs = check_processes(root, token)
        if not procs:
            empty += 1
            if empty == 2:
                return
            time.sleep(0.01)
            continue
        empty = 0
        stuck = stuck + 1 if last is not None and len(procs) >= len(last) else 0
        if stuck == 5:
            return
        last = procs
        for pid in procs:
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        time.sleep(0.005)


def cache_root():
    """The compile cache's folder (tests/check_cache.py), or None: turned off (LONGSHOT_CHECK_CACHE=0), or not here"""
    if check_cache is None or not os.path.isfile(BOOT):
        return None
    return check_cache.root()


def cached(argv):
    """A compiler's command line through the compile cache, when it is on"""
    base = cache_root()
    if not base:
        return argv
    return [sys.executable, "-I", "-B", check_cache.__file__, "--cache", base,
            "--stats", os.environ.get("LONGSHOT_CHECK_CACHE_STATS", ""), "--"] + argv


def cpp_checks(tools, timeout):
    """gpu/vk/tests: the presentation rectangle (all of it), the lowering harness built and run over no programs
    (the programs it reads are dumped from the game, so here it only shows the lowering still compiles), the
    lowering's register-marker regression, LDSM's address copy and the capabilities' names' UTF-8 cut"""
    cxx = tools["cxx"]
    out = []

    def build_and_run(src, flags, args):
        def run():
            with tempfile.TemporaryDirectory() as tmp:
                exe = os.path.join(tmp, "t.exe")
                r = run_check(cached([cxx, "-std=c++20", *flags, os.path.join(ROOT, src), "-o", exe]), timeout)
                if r.returncode:
                    return r
                return run_check([exe] + [a.replace("{tmp}", tmp) for a in args], timeout)
        return run
    rect = "gpu/vk/tests/present_rect_test.cpp"
    out.append((rect, build_and_run(rect, ["-Wall", "-Wextra", "-Werror"], [])))
    lower = "gpu/vk/tests/lower_test.cpp"
    eden, compat = os.path.join(ROOT, "gpu", "vk", "eden"), os.path.join(ROOT, "gpu", "vk", "compat")
    out.append((lower, build_and_run(lower, ["-O1", "-Wno-everything", "-I" + eden, "-I" + compat], ["{tmp}"])))
    regmap = "gpu/vk/tests/regmap_marker_test.cpp"   # (the lowering's renamed-register markers: no number mapped twice)
    out.append((regmap, build_and_run(regmap, ["-O1", "-Wno-everything", "-I" + eden, "-I" + compat], [])))
    ldsm = "gpu/vk/tests/ldsm_address_test.cpp"   # (LDSM's row addresses kept apart from its shuffles' registers)
    out.append((ldsm, build_and_run(ldsm, ["-O1", "-Wno-everything", "-I" + eden, "-I" + compat], [])))
    names = "gpu/vk/tests/caps_name_test.cpp"   # (the capabilities' names cut on a UTF-8 character's boundary)
    out.append((names, build_and_run(names, ["-Wall", "-Wextra", "-Werror"], [])))
    return out, ([] if cxx else ["a C++ compiler"])


# (the shader recompiler's SPIR-V fixtures: each built with cmake against the SPIR-V headers, its modules emitted and
# every one checked by spirv-val. --uniform-buffer-standard-layout: the back end's device has
# uniformBufferStandardLayout, so constant buffers are u32 arrays of stride 4; native_suatom's modules have none)
SPIRV_FIXTURES = (
    ("tests/global_load_16", [["global_load_16_ir"], ["global_load_16_ir", "--cas-loops", {"RX_VK_FOLLOW_STORES": "1"}]], True),
    ("tests/native_suatom", [["native_suatom"]], False),
    ("tests/f2i_immediate", [["f2i_immediate"]], True),
    ("tests/narrow_types", [["narrow_types_ir"]], True),
)


def spirv_fixture_checks(tools, timeout):
    """SPIRV_FIXTURES, a check each: (name, run) pairs, and what they need that is missing here"""
    out = []

    def fixture(rel, runs, std_layout):
        def run():
            with tempfile.TemporaryDirectory(prefix="spirv-fixture-") as tmp:
                env = dict(os.environ, CC=tools["cc"] or "", CXX=tools["cxx"] or "")
                build, logs = os.path.join(tmp, "build"), []
                headers = os.path.dirname(tools["spirv_headers"].rstrip("/\\"))   # (the folder above include/)
                for cmd in ([tools["cmake"], "-S", os.path.join(ROOT, rel), "-B", build, "-DREPO_ROOT=" + ROOT,
                             "-DSPIRV_HEADERS_ROOT=" + headers],
                            [tools["cmake"], "--build", build, "--parallel", str(os.cpu_count() or 2)]):
                    r = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
                    logs.append(r.stdout)
                    if r.returncode:
                        return Result(r.returncode, b"".join(logs))
                modules = os.path.join(build, "modules")
                for argv in runs:
                    extra = dict(env, **argv[-1]) if isinstance(argv[-1], dict) else env
                    argv = [a for a in argv if not isinstance(a, dict)]
                    r = subprocess.run([os.path.join(build, argv[0]), *argv[1:], modules], env=extra,
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
                    logs.append(r.stdout)
                    if r.returncode:
                        return Result(r.returncode, b"".join(logs))
                spv = sorted(f for f in os.listdir(modules) if f.endswith(".spv")) if os.path.isdir(modules) else []
                if not spv:
                    return Result(1, b"".join(logs) + b"no .spv module emitted\n")
                for f in spv:
                    cmd = [tools["spirv_val"], "--target-env", "vulkan1.3"]
                    cmd += ["--uniform-buffer-standard-layout"] if std_layout else []
                    r = subprocess.run(cmd + [os.path.join(modules, f)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                       timeout=timeout)
                    if r.returncode:
                        return Result(r.returncode, b"".join(logs) + ("spirv-val %s:\n" % f).encode() + r.stdout)
                return Result(0, b"".join(logs) + ("%d modules valid\n" % len(spv)).encode())
        return run
    for rel, runs, std_layout in SPIRV_FIXTURES:
        out.append((rel, fixture(rel, runs, std_layout)))
    missing = [what for what, key in (("cmake", "cmake"), ("a C++ compiler", "cxx"), ("a C compiler", "cc"),
                                      ("spirv-val", "spirv_val"), ("the SPIR-V headers", "spirv_headers")) if not tools[key]]
    return out, missing


def load_times(path=TIMES):
    """{check: seconds} for this OS from tests/run_all_times.json; {} when it is missing or unreadable (the order is
    then by name, and the parts of --shard are still whole)"""
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return {}
    mine = data.get(OS) if isinstance(data, dict) else None
    return {k: float(v) for k, v in (mine or {}).items() if isinstance(v, (int, float)) and not isinstance(v, bool)}


def by_time(names, times):
    """The names slowest first (ties by name): the order checks start in"""
    return sorted(names, key=lambda n: (-times.get(n, DEFAULT_SECS), n))


def shard_of(names, times, count):
    """{name: part index} for count parts: each name, slowest first, to the part with the fewest seconds so far (the
    lowest index on a tie). Depends only on the names and the times, so every part's run makes the same split"""
    load, part = [0.0] * count, {}
    for n in by_time(names, times):
        i = min(range(count), key=lambda j: (load[j], j))
        part[n] = i
        load[i] += times.get(n, DEFAULT_SECS)
    return part


def write_times(ran, path=TIMES):
    """This OS's entry in tests/run_all_times.json, replaced by the checks of this run that took TIMES_MIN or longer"""
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        data = {}
    data[OS] = {c.name: round(c.secs, 1) for c in sorted(ran, key=lambda c: c.name) if c.secs >= TIMES_MIN}
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(json.dumps({k: data[k] for k in sorted(data)}, indent=1) + "\n")


def shard_arg(text):
    try:
        k, n = (int(x) for x in text.split("/"))
    except ValueError:
        raise argparse.ArgumentTypeError("--shard is K/N, e.g. 1/2") from None
    if not 1 <= k <= n:
        raise argparse.ArgumentTypeError("--shard K/N needs 1 <= K <= N")
    return k, n


class Result:
    def __init__(self, returncode, stdout):
        self.returncode, self.stdout = returncode, stdout


# (--changed, the dev-loop proposal's D1) the checks that read what changed: most tests name the files they cut code from or run,
# by path or by name, so a test whose text names a changed file is picked. A change to this runner, or to a shared .py of tests/
# that is not a test, picks every check. Before a pull request the whole run is still the one that counts (docs/dev/developing.md#from-claim-to-merge)
LONGSHOT_REMOTE = "git.magicbean.dev/magicbeandev/longshot"   # (forge.py's HOST and REPO, as add_remote matches them)


def default_base():
    """--changed's base when none is named: main on the remote that points at Longshot (forge.py, from MagicBeanDev/Tooling,
    adds one as forge unless one already does: Tooling's docs/forge.md: git rebase forge/main), else origin/main"""
    r = subprocess.run(["git", "-C", ROOT, "remote", "-v"], capture_output=True, text=True)
    for line in (r.stdout if r.returncode == 0 else "").splitlines():
        parts = line.split()
        if len(parts) >= 2 and LONGSHOT_REMOTE in parts[1].lower().replace(".git", ""):
            return parts[0] + "/main"
    return "origin/main"


def changed_files(base):
    """The files changed since base's merge base with HEAD, committed or not, and the untracked ones (git, repository paths)"""
    def git(*args):
        r = subprocess.run(["git", "-C", ROOT] + list(args), capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("--changed: git %s: %s" % (" ".join(args), r.stderr.strip()))
        return [line.strip() for line in r.stdout.splitlines() if line.strip()]
    mb = git("merge-base", "HEAD", base)[0]
    return sorted(set(git("diff", "--name-only", mb)) | set(git("ls-files", "--others", "--exclude-standard")))


def reads_changed(tests, changed):
    """(the tests to run, whether every check is to run) for these changed files"""
    import re
    if any(c == "tests/run_all.py" or (c.startswith("tests/") and c.endswith(".py") and not os.path.basename(c).startswith("test_"))
           for c in changed):
        return list(tests), True
    names = []
    for c in changed:
        base = os.path.basename(c)
        alts = [re.escape(c)]
        if len(base) > 4 and "." in base:
            alts.append(r"(?<![\w.-])" + re.escape(base) + r"(?![\w-])")
        if base.endswith(".py"):   # (a module the test imports by its name: `import chunks`, `from chunks import ...`)
            alts.append(r"\b(?:import|from)\s+" + re.escape(base[:-3]) + r"\b")
        names.append(re.compile("|".join(alts)))
    picked = []
    for rel in tests:
        if rel in changed:
            picked.append(rel)
            continue
        with open(os.path.join(ROOT, rel), encoding="utf-8", errors="replace") as f:
            text = f.read()
        if any(n.search(text) for n in names):
            picked.append(rel)
    return picked, False


def compile_all():
    """Every tracked .py file byte-compiled (in memory: nothing written), so a syntax error anywhere fails"""
    r = subprocess.run(["git", "ls-files", "-z", "--", "*.py"], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        return Result(r.returncode, r.stdout)
    files = [f for f in r.stdout.decode("utf-8").split("\0") if f]
    bad = []
    for f in files:
        try:
            with open(os.path.join(ROOT, f), "rb") as src:
                compile(src.read(), f, "exec", dont_inherit=True)
        except (SyntaxError, ValueError) as e:
            bad.append("%s: %s" % (f, e))
    text = "%d files byte-compiled\n" % len(files) + "".join(b + "\n" for b in bad)
    return Result(1 if bad else 0, text.encode())


ERROR_WORDS = re.compile(r"error|fail|mismatch|traceback|assert|timeout|not found|refused", re.I)


def first_error(output):
    """A failed check's first line that says what went wrong (an error, a failure, an assertion), else its last line"""
    lines = [l.strip() for l in output.splitlines() if l.strip()]
    for l in lines:
        if ERROR_WORDS.search(l) and not l.startswith(("PASS", "ok ", "Ran ")):
            return l
    return lines[-1] if lines else "(no output)"


def write_junit(path, checks, wall):
    """The run's checks as JUnit XML (one testcase each, named and filed by its path; a failure carries its output, a
    skip its reason), for a CI that shows test results from it"""
    import xml.etree.ElementTree as ET
    ran = [c for c in checks if not c.why_skip]
    failed = sum(c.status != "pass" for c in ran)
    suite = ET.Element("testsuite", name="run_all (%s)" % OS, tests=str(len(checks)), failures=str(failed),
                       skipped=str(len(checks) - len(ran)), time="%.3f" % wall)
    for c in checks:
        case = ET.SubElement(suite, "testcase", name=c.name, classname=c.name, time="%.3f" % (0 if c.why_skip else c.secs))
        if not c.name.startswith("("):
            case.set("file", c.name)
        if c.why_skip:
            ET.SubElement(case, "skipped", message=c.why_skip)
        elif c.status != "pass":
            fail = ET.SubElement(case, "failure", message=c.status)
            fail.text = "".join(ch for ch in c.output if ch in "\t\n\r" or ord(ch) >= 0x20)
    folder = os.path.dirname(os.path.abspath(path))
    os.makedirs(folder, exist_ok=True)
    root = ET.Element("testsuites")
    root.append(suite)
    ET.ElementTree(root).write(path, encoding="utf-8", xml_declaration=True)


def unicode_output():
    """A failed check's output is printed whole, and compilers and tests write quotes, arrows and U+FFFD (from the
    "replace" decode). Into a pipe (CI's log, an agent's tool, `| more`) Windows' Python writes the ANSI code page,
    cp1252, which has none of them: the run stopped with a UnicodeEncodeError at the first such failure, before the
    table, the summary and --write-times. A pipe gets UTF-8, as -X utf8 would give it; a console keeps its own encoding.
    Either way a character it cannot show is replaced instead of ending the run (as Tooling's scripts/team_chat.py does)."""
    for stream in (sys.stdout, sys.stderr):
        if not hasattr(stream, "reconfigure"):   # (a StringIO)
            continue
        if stream.isatty():
            stream.reconfigure(errors="replace")
        else:
            stream.reconfigure(encoding="utf-8", errors="replace")


def in_container(args):
    """--container: the same run in a container with CI's tools, its exit status"""
    if not sys.platform.startswith("linux"):
        print("tests/run_all.py: --container is for Linux", file=sys.stderr)
        return 2
    return subprocess.run([os.path.join(ROOT, "scripts", "linux", "checks.sh")] + [a for a in args if a != "--container"]).returncode


def main():
    unicode_output()
    if "--container" in sys.argv[1:]:
        return in_container(sys.argv[1:])
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("names", nargs="*")
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    p.add_argument("--timeout", type=int, default=600, help="seconds per check (default 600)")
    p.add_argument("--strict", action="store_true", help="a missing tool fails the check instead of skipping it")
    p.add_argument("--no-skip", action="store_true", help="also run the checks on the skip list")
    p.add_argument("--shard", type=shard_arg, metavar="K/N", help="run only the K-th of N parts (split by the times)")
    p.add_argument("--write-times", action="store_true",
                   help="write this run's times to tests/run_all_times.json for this OS (a full run only)")
    p.add_argument("--list", action="store_true",
                   help="print the name of each check a run would start, one a line, and run none")
    p.add_argument("--junit", metavar="FILE", help="also write the results as JUnit XML to FILE")
    p.add_argument("--container", action="store_true",
                   help="(Linux) in a container with CI's tools: Podman or Docker, its image built first (scripts/linux/checks.sh)")
    p.add_argument("--exact", action="store_true",
                   help="a name must be a check's whole path, and with names given and none matching, run nothing")
    p.add_argument("--changed", nargs="?", const="", metavar="BASE",
                   help="only the checks that read a file changed since BASE's merge base (default main on the remote that "
                        "points at Longshot, forge/main as forge.py adds it, else origin/main), or an untracked one")
    a = p.parse_args()
    if a.write_times and (a.names or a.shard):
        p.error("--write-times needs a full run: no names, no --shard")
    if a.changed is not None and (a.names or a.write_times):
        p.error("--changed picks the checks itself: no names, no --write-times")
    times = load_times()
    bundled_mingw()
    tools = find_tools()
    # (give the checks the compilers this PC has, so a test without its own default uses clang++/clang)
    for name, key in (("CC", "cc"), ("CXX", "cxx"), ("CLANG", "clang")):
        if tools[key] and not os.environ.get(name):
            os.environ[name] = tools[key]
    # (the checks' own cargo/mise calls read this checkout's mise.toml without needing a separate `mise trust`)
    if os.path.isfile(os.path.join(ROOT, "mise.toml")):
        trusted = os.environ.get("MISE_TRUSTED_CONFIG_PATHS", "")
        paths = [p for p in trusted.split(os.pathsep) if p]
        if ROOT not in paths:
            os.environ["MISE_TRUSTED_CONFIG_PATHS"] = os.pathsep.join([ROOT, *paths])
    # (the checks read Longshot's compiled shaders, which nothing checks in: made here first, a no-op when
    # gen/shaders/STAMP says they are current; builder/crates/gen-shaders)
    shaders = os.path.join(ROOT, "builder", "crates", "gen-shaders", "Cargo.toml")
    if tools["glslang"] and tools["cargo"] and os.path.isfile(shaders):   # (a tree of a test's own, made up, has none)
        try:   # (a test that runs main() with its stderr a string buffer: no file to hand the child)
            to = sys.stderr if sys.stderr.fileno() >= 0 else None
        except (AttributeError, OSError, ValueError):
            to = None
        subprocess.run([tools["cargo"], "run", "-q", "--locked", "-p", "gen-shaders", "--", "all", "--glslang",
                        tools["glslang"]], cwd=ROOT, check=True, stdout=to)   # (run_all's own output stays its own: --list, junit)
    elif not os.path.isfile(os.path.join(ROOT, "gen", "shaders", "STAMP")):
        print("run_all: no glslang or no cargo, and no gen/shaders: the shader headers are missing (mise run shaders)", file=sys.stderr)

    checks = []
    tests = sorted("tests/" + f for f in os.listdir(os.path.join(ROOT, "tests"))
                   if f.startswith("test_") and f.endswith(".py"))
    stale = stale_tables()
    if stale:
        print("tests/run_all.py: ARGS, MODULES and SKIP are retired: each test declares what it needs in its own file"
              " (see the docstring at the top of tests/run_all.py)", file=sys.stderr)
        for line in stale:
            print("  " + line, file=sys.stderr)
        return 2
    def picked(name):
        return name in a.names if a.exact else any(n in name for n in a.names)

    # (only the tests asked for: a bad declaration elsewhere does not stop a run of one named test)
    if a.names:
        tests = [rel for rel in tests if picked(rel)]
    changed, everything = None, True
    if a.changed is not None:
        a.changed = a.changed or default_base()
        changed = changed_files(a.changed)
        tests, everything = reads_changed(tests, changed)
        print("--changed: %d files changed since %s, %s" % (
            len(changed), a.changed, "every check (the runner or a shared test file changed)" if everything else
            "%d checks read them; the whole run is still the one a pull request needs" % len(tests)), flush=True)
    decls, errors = {}, []
    for rel in tests:
        try:
            decls[rel] = read_declarations(os.path.join(ROOT, rel), rel, tools)
        except DeclarationError as e:
            errors.append(str(e))
    if errors:
        print("tests/run_all.py: bad declarations, nothing run:", file=sys.stderr)
        for e in errors:
            print("  " + e, file=sys.stderr)
        return 2
    for rel in tests:
        reason = decls[rel]["skip"].get(OS)
        run, missing = python_check(rel, decls[rel], tools, a.timeout)
        c = Check(rel, run)
        c.alone = decls[rel]["alone"]
        if decls[rel]["unparsed"]:   # (no skip to read: the same failure on every OS, not run)
            c.run = lambda why=decls[rel]["unparsed"]: Result(1, (why + "\n").encode())
        elif reason and not a.no_skip and not picked(rel):
            c.why_skip = reason
        elif missing and not a.strict:
            c.why_skip = "not found here: " + ", ".join(missing)
        elif missing:
            c.run = lambda m=missing: Result(1, ("not found: %s (--strict)\n" % ", ".join(m)).encode())
        checks.append(c)
    cpp, missing = cpp_checks(tools, a.timeout)
    if not everything and not any(c.startswith("gpu/") for c in changed):
        cpp = []   # (--changed: the C++ unit tests build gpu/vk's headers alone)
    for name, run in cpp:
        c = Check(name, run)
        if missing:
            c.why_skip = "not found here: " + ", ".join(missing)
            if a.strict:
                c.why_skip = None
                c.run = lambda m=missing: Result(1, ("not found: %s (--strict)\n" % ", ".join(m)).encode())
        checks.append(c)
    fixtures, missing = spirv_fixture_checks(tools, a.timeout)
    if not everything and not any(c.startswith(("gpu/", "tests/global_load_16/", "tests/native_suatom/",
                                                "tests/f2i_immediate/", "tests/narrow_types")) for c in changed):
        fixtures = []   # (--changed: they build the shader recompiler and their own folder)
    for name, run in fixtures:
        c = Check(name, run)
        if WINDOWS and not a.no_skip and not picked(name):
            c.why_skip = "built with cmake and checked by spirv-val: checked on Linux"
        elif missing:
            c.why_skip = "not found here: " + ", ".join(missing)
            if a.strict:
                c.why_skip = None
                c.run = lambda m=missing: Result(1, ("not found: %s (--strict)\n" % ", ".join(m)).encode())
        checks.append(c)
    checks.append(Check(BYTE_COMPILE_ATOM, compile_all))
    if a.names:
        checks = [c for c in checks if picked(c.name)]
        if a.exact and not checks:
            print("run_all: --exact: no check matches %s, nothing run" % ", ".join(a.names), file=sys.stderr)
            return 2
    part = ""
    if a.shard:
        k, n = a.shard
        mine = shard_of([c.name for c in checks], times, n)
        checks = [c for c in checks if mine[c.name] == k - 1]
        part = ", part %d/%d" % (k, n) if n > 1 else ""
    if a.list:
        for c in checks:
            if not c.why_skip:
                print(c.name)
        return 0
    rank = {name: i for i, name in enumerate(by_time([c.name for c in checks], times))}
    stats = None
    if cache_root():
        check_cache.prune()
        fd, stats = tempfile.mkstemp(prefix="check-cache-", suffix=".txt")
        os.close(fd)
        os.environ["LONGSHOT_CHECK_CACHE_STATS"] = stats   # (the checks' compiles each add a line: hit, miss or pass)

    def one(c):
        t = time.time()
        try:
            r = c.run()
            c.status = "pass" if r.returncode == 0 else "FAIL"
            c.output = r.stdout.decode("utf-8", "replace")
        except subprocess.TimeoutExpired as e:
            c.status = "TIMEOUT"
            c.output = (e.stdout or b"").decode("utf-8", "replace") + "\n(stopped after %d s)\n" % e.timeout
        except Exception as e:   # (a check that could not even start is a failure, not a crash of the runner)
            c.status = "FAIL"
            c.output = "%s: %s\n" % (type(e).__name__, e)
        c.secs = time.time() - t
        return c

    # (slowest first: see the docstring)
    to_run = sorted((c for c in checks if not c.why_skip), key=lambda c: rank[c.name])
    t0 = time.time()
    print("%d checks, %d skipped, %d at once (%s%s)" % (len(to_run), len(checks) - len(to_run), a.jobs, OS, part),
          flush=True)
    # (RUN_ALL_ALONE: a check that measures time or CPU, run one at a time after the others, on an idle machine)
    with concurrent.futures.ThreadPoolExecutor(max(1, a.jobs)) as ex:
        for c in concurrent.futures.as_completed([ex.submit(one, c) for c in to_run if not c.alone]):
            c = c.result()
            print("%-7s %6.1fs  %s" % (c.status, c.secs, c.name), flush=True)
    alone = [c for c in to_run if c.alone]
    if alone:
        print("%d checks alone, one at a time: %s" % (len(alone), ", ".join(c.name for c in alone)), flush=True)
    for c in alone:
        one(c)
        print("%-7s %6.1fs  %s  (alone)" % (c.status, c.secs, c.name), flush=True)
    wall = time.time() - t0

    failed = [c for c in to_run if c.status != "pass"]
    gh = os.environ.get("GITHUB_ACTIONS") == "true"
    for c in failed:
        print(("::group::" if gh else "\n==== ") + "%s %s" % (c.status, c.name), flush=True)
        print(c.output.rstrip())
        if gh:
            print("::endgroup::")
            print("::error title=%s %s::see the step's log for its output" % (c.status, c.name))

    order = sorted(to_run, key=lambda c: -c.secs) + sorted((c for c in checks if c.why_skip), key=lambda c: c.name)
    passed = sum(c.status == "pass" for c in to_run)
    head = "%d passed, %d failed, %d skipped in %.0f s (%s%s, %d at once)" % (
        passed, len(failed), len(checks) - len(to_run), wall, OS, part, a.jobs)
    print("\n%-8s %8s  %s" % ("result", "time", "check"))
    for c in order:
        print("%-8s %8s  %s%s" % (c.status, "" if c.why_skip else "%.1fs" % c.secs, c.name,
                                  "  (%s)" % c.why_skip if c.why_skip else ""))
    if stats:
        try:
            with open(stats, encoding="ascii", errors="replace") as f:
                words = f.read().split()
            os.remove(stats)
        except OSError:
            words = []
        print("compile cache: %d hits, %d misses, %d passed through (%s)" % (
            words.count("hit"), words.count("miss"), words.count("pass"), cache_root()))
    print(head, flush=True)

    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        mark = {"pass": "pass", "FAIL": "**FAIL**", "TIMEOUT": "**TIMEOUT**", "skip": "skip"}
        lines = ["### Tests (%s): %s" % (OS, head), ""]
        if failed:
            lines += ["Failed:", ""]
            for c in failed:
                lines.append("- **%s** `%s`: `%s`" % (c.status, c.name, first_error(c.output).replace("`", "'")[:200]))
            lines.append("")
        lines += ["<details><summary>Every check</summary>", "", "| Result | Time | Check | Note |", "|---|---:|---|---|"]
        for c in order:
            note = c.why_skip or ""
            if c.status in ("FAIL", "TIMEOUT"):
                last = [l for l in c.output.strip().splitlines() if l.strip()][-1:] or [""]
                note = "`%s`" % last[0].replace("|", "\\|").replace("`", "'")[:160]
            lines.append("| %s | %s | `%s` | %s |" % (mark[c.status], "" if c.why_skip else "%.1f s" % c.secs, c.name, note))
        lines += ["", "</details>"]
        with open(summary, "a", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n\n")
    if a.junit:
        write_junit(a.junit, checks, wall)
    if a.write_times:
        write_times(to_run)
        print("times for %s written to %s" % (OS, os.path.relpath(TIMES, ROOT)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

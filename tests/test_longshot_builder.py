"""scripts/longshot_builder.py build: the flags rustc is given for longshot-builder, read as cargo reads them (no
network, no Rust, nothing compiled: the toolchain, the crates and cargo are stubbed).

rustc gets each flag whole: the checkout's builder/ (RUST_DIR) and the work folder's crates each by a name of their own
(`--remap-path-prefix`), the Linux sysroot in the link, for Windows the C runtime linked in and no time stamp, for Linux
no build id; and so when any of those paths has a space in it (a developer's checkout, cache or sysroot under
`C:\\Portable Programs\\...`), as cargo splits RUSTFLAGS at every space. The PC's own RUSTFLAGS and
CARGO_ENCODED_RUSTFLAGS reach nothing.

And strip_archive, what `game-rust --symbols` strips the game's Rust with: each object replaced, a short import left,
the symbol table pointing at where the members are now.

And problems(): the DLLs a Windows program may import.

    python -I -B tests/test_longshot_builder.py
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


lb = load("longshot_builder_under_test", ROOT / "scripts" / "longshot_builder.py")


def rustc_flags(env):
    """rustc's flags for the target, as cargo reads them from env: CARGO_ENCODED_RUSTFLAGS, each flag whole between
    \\x1f; else RUSTFLAGS, split at every space (cargo reads no quotes there)"""
    if "CARGO_ENCODED_RUSTFLAGS" in env:
        return env["CARGO_ENCODED_RUSTFLAGS"].split("\x1f") if env["CARGO_ENCODED_RUSTFLAGS"] else []
    return env.get("RUSTFLAGS", "").split()


def pairs(flags):
    return [flags[i:i + 2] for i in range(len(flags) - 1)]


class Build(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="longshot-builder-")
        self.addCleanup(shutil.rmtree, self.dir, True)

    def build(self, target, folder):
        """`build --target <target>` with everything it reads (the checkout's builder/, llvm-mingw or the linker and the
        sysroot, the cache and the work folder) under folder; the one cargo run and its environment"""
        exe = ".exe" if os.name == "nt" else ""
        mingw = os.path.join(folder, "llvm-mingw")
        clang = os.path.join(folder, "llvm", "bin", "clang" + exe)   # (linux: the bundle's clang, which links with lld)
        sysroot = os.path.join(folder, "sysroot")
        for f in (os.path.join(mingw, "bin", "x86_64-w64-mingw32-clang" + exe), clang):
            os.makedirs(os.path.dirname(f), exist_ok=True)
            open(f, "wb").close()
            os.chmod(f, 0o755)
        os.makedirs(os.path.join(sysroot, "usr", "lib"), exist_ok=True)
        work = os.path.join(folder, "work")
        calls = []

        def run(cmd, cwd=None, env=None, **kw):
            calls.append((cmd, dict(env)))
            made = os.path.join(work, "target", lb.TARGETS[target], "dist", lb.NAMES[target])
            os.makedirs(os.path.dirname(made), exist_ok=True)
            with open(made, "wb") as f:
                f.write(b"program")
            return subprocess.CompletedProcess(cmd, 0)

        real_symlink = os.symlink

        def symlink(src, dst, *args, **kwargs):
            try:
                return real_symlink(src, dst, *args, **kwargs)
            except OSError:
                if os.name != "nt":
                    raise
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                open(dst, "wb").close()

        with mock.patch.object(lb, "RUST_DIR", os.path.join(folder, "checkout", "builder")), \
                mock.patch.object(lb.os, "symlink", symlink), \
                mock.patch.object(lb.rust_toolchain, "toolchain", lambda cache, std: os.path.join(folder, "rust", "bin")), \
                mock.patch.object(lb, "offline_cargo_home", lambda cache, work: os.path.join(work, "cargo-home")), \
                mock.patch.object(lb, "shaderc_lib", lambda target, cache: os.path.join(cache, "shaderc", target)), \
                mock.patch.object(lb, "problems", lambda data, target, **kinds: []), \
                mock.patch.object(lb.subprocess, "run", run), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            rc = lb.main(["build", "--target", target, "--llvm-mingw", mingw, "--linker", clang, "--sysroot", sysroot,
                          "--cache", os.path.join(folder, "cache"), "--work", work,
                          "--out", os.path.join(folder, "out", lb.NAMES[target])])
        self.assertEqual(rc, 0)
        (cmd, env), = calls
        self.assertEqual(env["SHADERC_LIB_DIR"], os.path.join(folder, "cache", "shaderc", target))
        return rustc_flags(env), os.path.join(folder, "checkout", "builder"), work, sysroot

    def check(self, target, folder):
        flags, rust, work, sysroot = self.build(target, folder)
        self.assertIn("--remap-path-prefix=%s=rust" % rust, flags)
        self.assertIn("--remap-path-prefix=%s=crates" % os.path.join(work, "crates"), flags)
        if target == "windows":
            for want in (["-C", "target-feature=+crt-static"], ["-C", "link-arg=-Wl,--no-insert-timestamp"],
                         ["-C", "link-arg=-l:libc++.a"], ["-C", "link-arg=-l:libc++abi.a"]):
                self.assertIn(want, pairs(flags))
        else:
            for want in (["-C", "link-arg=-Wl,--build-id=none"], ["-C", "link-arg=--sysroot=%s" % sysroot],
                         ["-C", "link-arg=-fuse-ld=lld"], ["-C", "link-arg=-l:libstdc++.a"]):
                self.assertIn(want, pairs(flags))
        # (each flag whole: a string added to the list one character at a time is not rustc's)
        self.assertEqual([f for f in flags if len(f) < 2], [], "flags of one character")
        return flags

    def test_the_flags(self):
        for target in ("windows", "linux"):
            with self.subTest(target):
                self.check(target, os.path.join(self.dir, target))

    def test_a_folder_with_a_space(self):
        # (the checkout, the work folder and the sysroot in a folder with a space, a quote and a shell's characters in
        # its name: each of rustc's flags whole)
        for target in ("windows", "linux"):
            with self.subTest(target):
                self.check(target, os.path.join(self.dir, "Portable Programs & (Jane's) " + target))

    def test_the_pcs_own_flags_are_not_read(self):
        with mock.patch.dict(os.environ, {"RUSTFLAGS": "--cfg pc", "CARGO_ENCODED_RUSTFLAGS": "--cfg=pc"}):
            flags = self.check("windows", os.path.join(self.dir, "pc"))
        self.assertNotIn("pc", flags)
        self.assertNotIn("--cfg=pc", flags)



def member(name, body):
    header = b"%-16s%-12s%-6s%-6s%-8s%-10d`\n" % (name, b"0", b"0", b"0", b"644", len(body))
    return header + body + b"\n" * (len(body) & 1)


def library(bodies):
    """A static library of bodies, its symbol table naming one symbol in each, and its long names"""
    names = b"a_long_member_name.o/\n"
    symbols = b"".join(b"s%d\0" % i for i in range(len(bodies)))
    size = 4 + 4 * len(bodies) + len(symbols)
    at = 8 + 60 + size + (size & 1) + len(member(b"//", names))
    offsets = []
    members = []
    for i, body in enumerate(bodies):
        offsets.append(at)
        members.append(member(b"m%d/" % i, body))
        at += len(members[-1])
    table = len(bodies).to_bytes(4, "big") + b"".join(o.to_bytes(4, "big") for o in offsets) + symbols
    return b"!<arch>\n" + member(b"/", table) + member(b"//", names) + b"".join(members)


class StripArchive(unittest.TestCase):
    ELF, COFF, IMPORT = b"\x7fELF", b"\x64\x86", b"\0\0\xff\xff"

    def test_the_objects_are_replaced_and_the_symbol_table_follows(self):
        bodies = [self.ELF + b"code" + b"debug" * 9, self.IMPORT + b"a.dll", self.COFF + b"cod" + b"debug" * 5]
        got = lb.strip_archive(library(bodies), lambda body: body.replace(b"debug", b""))
        # (as the library of the stripped objects would be written: the short import as it was)
        self.assertEqual(got, library([self.ELF + b"code", bodies[1], self.COFF + b"cod"]))

    def test_what_it_does_not_know_is_refused(self):
        for bad in (b"not a library", library([b"BC\xc0\xde"]), library([self.ELF])[:100],
                    b"!<arch>\n" + member(b"/", b"\0" * 4) + member(b"/", b"\0" * 4)):
            with self.subTest(bad[:20]), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                lb.strip_archive(bad, lambda body: body)


class OfflineCargoHome(unittest.TestCase):
    """offline_cargo_home: crates.io replaced by the one directory of vendored crates, so cargo downloads nothing"""

    def test_the_source_is_the_directory(self):
        with tempfile.TemporaryDirectory() as work, \
                mock.patch.object(lb.rust_toolchain, "vendor_crates", lambda cache, into, lock: os.makedirs(into)):
            home = lb.offline_cargo_home(os.path.join(work, "cache"), work)
            with open(os.path.join(home, "config.toml"), encoding="utf-8") as f:
                text = f.read()
        self.assertEqual(text, '[source.crates-io]\nreplace-with = "pinned"\n\n[source.pinned]\ndirectory = "%s"\n'
                         % os.path.join(work, "crates").replace("\\", "/"))


class WindowsImportsTest(unittest.TestCase):
    """problems(): a Windows program may import System32's DLLs, the windows' and the controllers' (cfgmgr32 among
    them, beside setupapi and hid), and nothing a player would have to install"""

    def problems(self, imports):
        with mock.patch.object(lb.rust_toolchain, "pe_info", return_value=(0x8664, imports, None)):
            return lb.problems(b"MZ", "windows")

    def test_the_controllers_dlls_are_part_of_windows(self):
        self.assertEqual(self.problems(["kernel32.dll", "hid.dll", "setupapi.dll", "cfgmgr32.dll", "winusb.dll"]), [])

    def test_a_dll_windows_does_not_have_is_refused(self):
        self.assertEqual(self.problems(["sdl2.dll"]),
                         ["needs sdl2.dll, which is not part of Windows: a player would need it installed"])


if __name__ == "__main__":
    unittest.main()

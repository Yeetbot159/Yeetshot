"""What the confined game is refused, said with who asked (host/hos_file_windows.c note_refused), on Windows itself: the
layer built with a builder that refuses everything, every native open refused as Windows refuses a container's
(hos_file_test_force).

- the program's own refusal is never said; an add-on's DLL's is, with the path and the DLL, once a path;
- Windows' shell (windows.storage.dll, which asks for folders for whoever calls it) is looked past: the program's own
  call through it is not said, an add-on's is said as the add-on's;
- past 256 paths none is said again and again;
- a module in the Windows folder (a driver's, Windows' own) is said as usual, never as an add-on's;
- a DLL that could not be loaded is said for each of LoadLibraryW, LoadLibraryExW, LoadLibraryA and LoadLibraryExA (here
  a folder by a DLL's name, which Windows answers with ERROR_ACCESS_DENIED); one that is not there is not.

    python -I -B tests/test_sandbox_refusals_windows.py [--cc clang]     (llvm-mingw's clang, as Longshot builds with)
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{clang}"]
RUN_ALL_SKIP = {"linux": "runs the Windows file layer on Windows itself; Linux' is tests/test_builder_files_linux.py's"}

ROOT = Path(__file__).resolve().parents[1]

# a DLL by the name of Windows' shell's, which other code calls through
SHELL = r"""
#include <windows.h>
__declspec(dllexport) int shell_open(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    return h != INVALID_HANDLE_VALUE;
}
"""

ADDON = r"""
#include <windows.h>
typedef int (*Open)(const wchar_t *);
__declspec(dllexport) int addon_open(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    return h != INVALID_HANDLE_VALUE;
}
__declspec(dllexport) int addon_through_shell(Open shell_open, const wchar_t *path) { return shell_open(path) + 0; }
__declspec(dllexport) int addon_load(int how, const char *a, const wchar_t *w) {
    HMODULE m = how == 0 ? LoadLibraryW(w) : how == 1 ? LoadLibraryExW(w, NULL, 0) : how == 2 ? LoadLibraryA(a) : LoadLibraryExA(a, NULL, 0);
    return m ? 0 : (int)GetLastError();
}
"""

CHILD = r"""
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hos_file_windows.h"
#include "../game/game.h"

typedef int (*Open)(const wchar_t *);
__declspec(dllimport) int addon_open(const wchar_t *path);
__declspec(dllimport) int addon_through_shell(Open shell_open, const wchar_t *path);
__declspec(dllimport) int addon_load(int how, const char *a, const wchar_t *w);
__attribute__((weak)) int hos_file_refused_usual(const wchar_t *module);   /* (weak: a layer without it fails its checks, not the link) */

int game_builder_file(int op, uint32_t access, uint32_t share, uint32_t disp, uint32_t flags, const char *path,
                      const char *path2, uint8_t *out, size_t cap, size_t *out_n) {
    (void)op, (void)access, (void)share, (void)disp, (void)flags, (void)path, (void)path2, (void)out, (void)cap;
    *out_n = 0;
    return GAME_BUILDER_E_POLICY;
}
int game_builder_file_match(const char *pattern, const char *name) { (void)pattern, (void)name; return 0; }

static int failed, checks, said_n;
static char last[2048];
#define CHECK(name, cond) do { checks++; if (cond) printf("ok %s\n", name); else { printf("FAIL %s (said %d: %s)\n", name, said_n, last); failed = 1; } } while (0)
static void log_fn(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last, sizeof last, fmt, ap);
    va_end(ap);
    said_n++;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    hos_file_set_log(log_fn);
    CHECK("the layer installed", hos_file_hooks_install());
    wchar_t shell[1024];
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, shell, 1000);
    wcscat(shell, L"\\windows.storage.dll");
    HMODULE sm = LoadLibraryExW(shell, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    Open shell_open = sm ? (Open)(void *)GetProcAddress(sm, "shell_open") : NULL;
    CHECK("the stand-in for Windows' shell loaded", shell_open != NULL);
    if (!shell_open) return 1;
    hos_file_test_force(1);
    HANDLE h = CreateFileW(L"C:\\nowhere\\own.txt", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK("the program's own refusal: refused, not said", h == INVALID_HANDLE_VALUE && said_n == 0);
    CHECK("an add-on's: refused", !addon_open(L"C:\\nowhere\\addon.ini"));
    CHECK("and said, with the path, the DLL and the question",
          said_n == 1 && strstr(last, "addon.ini") && strstr(last, "addon.dll") && strstr(last, "an add-on's?"));
    CHECK("once a path", !addon_open(L"C:\\nowhere\\addon.ini") && said_n == 1);
    CHECK("the program's own through Windows' shell: not said", !shell_open(L"C:\\nowhere\\Documents") && said_n == 1);
    CHECK("an add-on's through Windows' shell: said as the add-on's",
          !addon_through_shell(shell_open, L"C:\\nowhere\\shell.ini") && said_n == 2 && strstr(last, "addon.dll"));
    wchar_t win[MAX_PATH * 2];
    const UINT n = GetSystemWindowsDirectoryW(win, MAX_PATH);
    wcscpy(win + n, L"\\System32\\DriverStore\\FileRepository\\x\\nvdriver.dll");
    CHECK("a driver's in the Windows folder is usual", hos_file_refused_usual && hos_file_refused_usual(win));
    wcscpy(win + n, L"\\System32\\vulkan-1.dll");
    CHECK("the Vulkan loader's is not: it asks for the layers' files", hos_file_refused_usual && !hos_file_refused_usual(win));
    wcscpy(win + n, L"-mods\\x.dll");
    CHECK("one in a folder whose name only starts so is not", hos_file_refused_usual && !hos_file_refused_usual(win));
    CHECK("nor one in ProgramData", hos_file_refused_usual && !hos_file_refused_usual(L"C:\\ProgramData\\x\\x64.dll"));
    static const char *const ways[4] = {"LoadLibraryW", "LoadLibraryExW", "LoadLibraryA", "LoadLibraryExA"};
    for (int i = 0; i < 4; i++) {
        char a[1024], name[128];
        wchar_t w[1024];
        snprintf(a, sizeof a, "%s\\denied%d.dll", argv[1], i);
        MultiByteToWideChar(CP_ACP, 0, a, -1, w, 1024);
        const int before = said_n, e = addon_load(i, a, w);
        snprintf(name, sizeof name, "%s refused (error %d): said, with the path and the DLL", ways[i], e);
        CHECK(name, e == ERROR_ACCESS_DENIED && said_n == before + 1 && strstr(last, "refused loading") &&
                        strstr(last, "denied") && strstr(last, "addon.dll"));
    }
    for (int i = 0; i < 400; i++) {
        wchar_t many[64];
        swprintf(many, 64, L"C:\\nowhere\\many%d.ini", i);
        addon_open(many);
    }
    const int full = said_n;
    for (int i = 0; i < 50; i++) addon_open(L"C:\\nowhere\\many399.ini");
    CHECK("past 256 paths: none said again at every open", full <= 256 && said_n == full);
    const int before = said_n, e = addon_load(2, "not-there-at-all.dll", NULL);
    CHECK("a DLL that is not there is not said, its error kept", e == ERROR_MOD_NOT_FOUND && said_n == before);
    printf("checks %d\n", checks);
    return failed;
}
"""


def main():
    ap = argparse.ArgumentParser(description="the Windows file layer's refusals, on Windows")
    ap.add_argument("--cc", default=os.environ.get("CC", "clang"))
    cc = ap.parse_args().cc
    cc = shutil.which(cc) or cc
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "addon").mkdir()   # (not in the program's folder: what is there is the game's own)
        (tmp / "addon/shell.c").write_text(SHELL, encoding="utf-8")
        (tmp / "addon/addon.c").write_text(ADDON, encoding="utf-8")
        (tmp / "child.c").write_text(CHILD, encoding="utf-8")
        for i in range(4):
            (tmp / "addon" / ("denied%d.dll" % i)).mkdir()   # (a folder: Windows answers a load with ERROR_ACCESS_DENIED)
        # (no sibling calls: each caller keeps its frame, as who asked is read off the stack)
        flags = [cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-optimize-sibling-calls"]
        target = subprocess.run([cc, "-dumpmachine"], capture_output=True, text=True, timeout=60).stdout
        msvc = "msvc" in target.lower()
        implib = "libaddon.lib" if msvc else "libaddon.a"
        implib_flag = "-Wl,/implib:" + implib if msvc else "-Wl,--out-implib," + implib
        subprocess.run([*flags, "-shared", "addon/shell.c", "-o", "addon/windows.storage.dll"],
                       cwd=tmp, check=True, timeout=120)
        subprocess.run([*flags, "-shared", "addon/addon.c", "-o", "addon/addon.dll", implib_flag],
                       cwd=tmp, check=True, timeout=120)
        subprocess.run([*flags, "-I", str(ROOT / "host"), "-I", str(ROOT / "game"), "-I", str(ROOT / "builder/rt"),
                        "child.c", str(ROOT / "host/hos_file_windows.c"), implib, "-o", "child.exe",
                        "-lshell32", "-lole32", "-luuid"], cwd=tmp, check=True, timeout=120)
        # (the compiler's own folder: its runtime's DLLs, should the program need one)
        env = dict(os.environ, PATH=os.pathsep.join([str(tmp / "addon"), os.environ["PATH"], str(Path(cc).parent)]))
        r = subprocess.run([str(tmp / "child.exe"), str(tmp / "addon")], cwd=tmp, env=env, capture_output=True, text=True,
                           errors="replace", timeout=120)
        bad = [line for line in r.stdout.splitlines() if line.startswith("FAIL")]
        if bad or r.returncode or "checks " not in r.stdout:
            print(r.stdout[-4000:])
            print(r.stderr[-2000:], file=sys.stderr)
            raise SystemExit("FAIL: %s" % ("; ".join(bad) or "ended with %d" % r.returncode))
    print("PASS: a refusal said with who asked: %d checks" % r.stdout.count("ok "), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

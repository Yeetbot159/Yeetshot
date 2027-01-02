"""The process sandbox (host/sandbox_plan.h's decisions, host/sandbox_linux.c applying them; docs/dev/reference/sandbox.md), with no
kernel call:

- HOS_SANDBOX's values (unset, 0 and other words: off; 1: confined; strict) and when the game confines
  itself (on and strict);
- what each Landlock ABI number lets the game restrict (the rights handled, TCP, signals from 6, abstract sockets from 9,
  TSYNC from 8) and what it says stays open: the session bus below 9, and on every ABI X11, PulseAudio, PipeWire;
- the seccomp filter, run here by a BPF interpreter of this test's own on x86-64's and aarch64's call numbers: sockets but
  UNIX and netlink refused, io_uring and clone3 ENOSYS, clone and unshare with a namespace flag, setns, userfaultfd, the
  keyrings' calls, perf_event_open, bpf and ptrace EPERM, a thread's and a process's clone allowed;
- host/sandbox_linux.c itself, built with HOS_SANDBOX_TEST over a stand-in kernel: the game adds no Landlock rule of its
  own (the builder confines it: build_core::sandbox_linux, whose Rust tests check the rules applied, the folders made and
  the private folders); it takes the builder's word only with the kernel's (the root folder refused), routes mods' network to the builder,
  closes the network with seccomp (not twice after a restart), holds a player's script below ABI 9 unless
  /proc/self/mountinfo shows the private folders (with the builder's reason, its hello's "private"), and refuses to
  start under HOS_SANDBOX=strict when its files were not confined;
- what the game reads of the private folders below ABI 9 (host/sandbox_plan.h sbx_private_*): /proc/self/mountinfo
  read for a restart, the gate (sbx_lets_scripts) for every combination and the held reason's text (AppArmor, the
  sysctls, threads, a Flatpak); the rules, the binds and the namespace are the builder's (build_core::sandbox_linux,
  build_core::private_folders, with their Rust tests);
- host/hos_main.c tells the game side whether a player's script may start (game_set_confined: files and the network both
  confined, never one of the two, and on Linux the local services out of reach: Landlock ABI 9 or later, or the private
  folders below it; else held with the log saying why, a restart's too), and the game side's own reading of HOS_SANDBOX
  (game/crates/longshot-game/src/runtime.rs) takes the words host/sandbox_plan.h's sbx_mode_of takes as off, and no other;
- in the source: the broker's main before the mod tool in main(), the user folder chosen and the
  sandbox started before SDL's first thread, HOS_SANDBOX refused from longshot_env.txt, its row in gpu/vk/switches.def.

    python -I -B tests/test_sandbox_linux.py [--cc gcc]
"""
import argparse
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the sandbox here is Linux's (Landlock, seccomp); Windows' is tests/test_sandbox_windows.py's"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

PLAN_DRIVER = r"""
#include "sandbox_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "abi")) {
        for (int abi = -1; abi <= 11; abi++) {
            const SbxAbiPlan p = sbx_abi_plan(abi);
            printf("abi %d %d %llu %llu %llu %u\n", abi, p.abi, (unsigned long long)p.fs, (unsigned long long)p.net,
                   (unsigned long long)p.scoped, p.restrict_flags);
            for (int i = 0; sbx_abi_open(&p, i); i++) printf("open %d %s\n", abi, sbx_abi_open(&p, i));
            const SbxAbiPlan q = sbx_abi_plan_for(abi, 1);
            printf("private %d %llu %llu %d\n", abi, (unsigned long long)q.fs, (unsigned long long)q.scoped, q.private_folders);
            for (int i = 0; sbx_abi_open(&q, i); i++) printf("popen %d %s\n", abi, sbx_abi_open(&q, i));
        }
    } else if (!strcmp(argv[1], "gate")) {
        for (int fs = 0; fs < 2; fs++)
            for (int net = 0; net < 2; net++)
                for (int abi = -1; abi <= 11; abi++)
                    for (int pf = 0; pf < 2; pf++) printf("gate %d %d %d %d %d\n", fs, net, abi, pf, sbx_lets_scripts(fs, net, abi, pf));
    } else if (!strcmp(argv[1], "why")) {   /* why status err apparmor userns_clone max_userns flatpak threads */
        SbxPrivate p;
        memset(&p, 0, sizeof p);
        p.status = atoi(argv[2]), p.err = atoi(argv[3]), p.apparmor_restrict = atoi(argv[4]), p.userns_clone = atoi(argv[5]);
        p.max_userns = atol(argv[6]), p.flatpak = atoi(argv[7]), p.threads = atoi(argv[8]);
        p.step = "tmpfs on /run", p.exe = "/home/p/Games/Longshot/bin/longshot";
        char out[2048];
        sbx_private_why(&p, 7, out, sizeof out);
        printf("why %s\n", out);
    } else if (!strcmp(argv[1], "mountinfo")) {   /* mountinfo <file> <dir>... */
        FILE *f = fopen(argv[2], "rb");
        static char text[65536];
        const size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f) fclose(f);
        text[n] = 0;
        for (int i = 3; i < argc; i++) printf("mounted %d %s\n", sbx_mountinfo_private(text, argv[i]), argv[i]);
    } else if (!strcmp(argv[1], "bpf")) {
        SbxBpf prog[64];
        const unsigned arch = (unsigned)strtoul(argv[2], NULL, 0);
        const int n = sbx_seccomp_build_for(arch, prog, 64, argc > 3 && atoi(argv[3]), argc > 4 && atoi(argv[4]));
        printf("n %d\n", n);
        for (int i = 0; i < n; i++) printf("insn %u %u %u %u\n", prog[i].code, prog[i].jt, prog[i].jf, prog[i].k);
        printf("small %d\n", sbx_seccomp_build(arch, prog, 4));
    } else if (!strcmp(argv[1], "mode")) {
        static const char *vals[] = {"", "1", "0", "off", "OFF", "false", "no", "strict", "STRICT", "yes", "on", "2",
                                     "a-very-long-value-indeed", NULL};
        printf("mode null %d\n", sbx_mode_of(NULL));
        for (int i = 0; vals[i]; i++) printf("mode [%s] %d\n", vals[i], sbx_mode_of(vals[i]));
        for (int m = 0; m < 4; m++) printf("confine %d %d\n", m, sbx_should_confine(m));
    }
    return 0;
}
"""

# host/sandbox_linux.c over a stand-in kernel. The rules are recorded by the path their fd names, as the kernel takes them
APPLY_DRIVER = r"""
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <windows.h>   /* (host/posix's: DWORD, GetModuleFileNameA) */
#include "sandbox_plan.h"   /* (SbxPrivate, for the private folders' stand-in) */

int hos_sandbox_start(int argc, char **argv);
const char *hos_sandbox_held_why(void);
const char *hos_sandbox_note(void);
const char *hos_sandbox_said(void);
const char *hos_user_dir;   /* (host/nn_fs.c's: the user folder main() chose before the sandbox, T_USER_DIR here) */
/* (host/nn_fs.c's: the profile's saves/, chosen and made before the sandbox; T_SAVE_DIR here, made by the case) */
const char *hos_save_dir_chosen(void) { return getenv("T_SAVE_DIR") && *getenv("T_SAVE_DIR") ? getenv("T_SAVE_DIR") : NULL; }
int hos_sandbox_confined(void);
int hos_sandbox_lets_scripts(void);

DWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD cap) {
    (void)m;
    return (DWORD)snprintf(out, cap, "%s", getenv("T_EXE"));
}
const char *hos_options_file(void) { return getenv("T_OPTIONS") ? getenv("T_OPTIONS") : ""; }
/* The game's settings interface, standing in for its TOML reader in this sandbox-only harness. */
void game_options_value(const char *key, char *out, size_t cap) {
    int graphics = 0, on = 0;
    FILE *f = fopen(hos_options_file(), "r");
    char line[256];
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '[') graphics = strncmp(line, "[\"system/graphics\"]", 19) == 0;
            else if (graphics && strcmp(key, "headset") == 0 && strncmp(line, "headset = true", 14) == 0) on = 1;
        }
        fclose(f);
    }
    snprintf(out, cap, "%d", on);
}
void hos_log(const char *fmt, ...) { (void)fmt; }
static int write_text(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    const int ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}
int hos_atomic_write(const char *path, const void *data, size_t size) { return write_text(path, data, size); }
int hos_atomic_copy_file(const char *from, const char *to) {
    FILE *f = fopen(from, "rb");
    if (!f) return 0;
    char buf[65536];
    const size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return write_text(to, buf, n);
}
void hos_language_txt_ensure(void) {
    char path[4096];
    snprintf(path, sizeof path, "%s/data/image.bin", getenv("T_GAME"));   /* (host/nn_applet.c: config/ in an organized folder) */
    const int organized = access(path, F_OK) == 0;
    snprintf(path, sizeof path, "%s/%s", getenv("T_GAME"), organized ? "config/language.txt" : "language.txt");
    if (organized) {
        char dir[4096];
        snprintf(dir, sizeof dir, "%s/config", getenv("T_GAME"));
        mkdir(dir, 0755);
    }
    if (access(path, F_OK)) write_text(path, "en-US\n", 6);
}
/* (mods' network routed to the builder: game/game.h's, the game side's Rust) */
void bnet_use_builder(int (*running)(void), int (*channel)(void)) { (void)running, (void)channel; printf("builder net\n"); }
int game_builder_net_running(void) { return 0; }
int game_builder_net_channel(void) { return -1; }
/* (what the builder's hello said: game/game.h's, the game side's Rust; T_SAID_LANDLOCK and T_SAID_PRIVATE here) */
int game_builder_said(const char *key, char *out, size_t cap) {
    const char *v = !strcmp(key, "landlock") ? getenv("T_SAID_LANDLOCK") : !strcmp(key, "private") ? getenv("T_SAID_PRIVATE") : NULL;
    if (!v || !*v || strlen(v) >= cap) return -1;
    snprintf(out, cap, "%s", v);
    return (int)strlen(out);
}
int sbx_test_prctl(int op, unsigned long arg) { (void)op, (void)arg; return 0; }
/* (a restart's look at the kernel: T_KERNEL_CONFINED, the run before confined this process whole, so a network socket and
   a write of the trust file are refused as seccomp and Landlock refuse them; else the real calls) */
int sbx_test_socket(int domain, int type, int protocol) {
    if (getenv("T_KERNEL_CONFINED") && (domain == 2 || domain == 10)) return errno = EACCES, -1;
    return socket(domain, type, protocol);
}
int sbx_test_open(const char *path, int flags) {
    /* (T_BUILDER_CONFINED: the builder's Landlock in place, which lists no rule for the root folder) */
    if (getenv("T_BUILDER_CONFINED") && !strcmp(path, "/")) return errno = EACCES, -1;
    if (getenv("T_KERNEL_CONFINED") && (flags & O_ACCMODE) != O_RDONLY) return errno = EACCES, -1;
    return open(path, flags);
}

/* (T_MOUNTINFO: the restart's /proc/self/mountinfo; T_PROC_SYS: a folder standing in for /proc/sys; else none there) */
const char *sbx_test_proc(const char *path) {
    static char p[4096];
    if (!strcmp(path, "/proc/self/mountinfo")) return getenv("T_MOUNTINFO") ? getenv("T_MOUNTINFO") : "/nonexistent/mountinfo";
    if (!strncmp(path, "/proc/sys/", 10) && getenv("T_PROC_SYS")) return snprintf(p, sizeof p, "%s/%s", getenv("T_PROC_SYS"), path + 10), p;
    return "/nonexistent/sys";
}

struct attr { uint64_t fs, net, scoped; };
struct beneath { uint64_t access; int32_t fd; } __attribute__((packed));
static uint64_t handled;
#define FILE_RIGHTS ((1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 14) | (1ull << 15) | (1ull << 16))
long sbx_test_syscall(long nr, ...) {
    va_list ap;
    va_start(ap, nr);
    long r = 0;
    if (nr == 444) {
        struct attr *a = va_arg(ap, struct attr *);
        (void)va_arg(ap, size_t);
        const unsigned flags = va_arg(ap, unsigned);
        if (!a && flags == 1) r = atoi(getenv("T_ABI"));
        else handled = a->fs, r = 900, printf("ruleset %llu %llu %llu\n", (unsigned long long)a->fs, (unsigned long long)a->net,
                                              (unsigned long long)a->scoped);
    } else if (nr == 445) {
        (void)va_arg(ap, int);
        (void)va_arg(ap, int);
        struct beneath *b = va_arg(ap, struct beneath *);
        struct stat st;
        char link[64], path[4096];
        snprintf(link, sizeof link, "/proc/self/fd/%d", b->fd);
        const ssize_t k = readlink(link, path, sizeof path - 1);
        path[k > 0 ? k : 0] = 0;
        const int dir = fstat(b->fd, &st) == 0 && S_ISDIR(st.st_mode);
        if ((!dir && (b->access & ~FILE_RIGHTS)) || (b->access & ~handled) || !b->access) r = -1, errno = EINVAL;
        else if (getenv("T_REFUSE_RESOLVE_FILE") && !dir && (b->access & (1ull << 16))) r = -1, errno = EINVAL;
        else printf("rule %llu %s\n", (unsigned long long)b->access, path);
    } else if (nr == 446) {
        (void)va_arg(ap, int);
        const unsigned flags = va_arg(ap, unsigned);
        printf("restrict %u\n", flags);
        if (getenv("T_REFUSE_TSYNC") && (flags & 8)) r = -1, errno = EINVAL;
    } else {   /* (seccomp) */
        (void)va_arg(ap, unsigned);
        const unsigned flags = va_arg(ap, unsigned);
        printf("seccomp %u\n", flags);
        if (getenv("T_NO_SPEC_ALLOW") && (flags & 4)) r = -1, errno = EINVAL;   /* (a kernel before 4.17) */
        if (getenv("T_REFUSE_SECCOMP")) r = -1, errno = EINVAL;   /* (a container whose own filter refuses seccomp(2)) */
    }
    va_end(ap);
    return r;
}
int main(int argc, char **argv) {
    hos_user_dir = getenv("T_USER_DIR");
    const int r = hos_sandbox_start(argc, argv);
    printf("result %d confined %d\n", r, hos_sandbox_confined());
    printf("scripts %d\n", hos_sandbox_lets_scripts());
    printf("held %s\n", hos_sandbox_held_why());
    printf("note %s\n", hos_sandbox_note());
    printf("mesa %s\n", getenv("MESA_SHADER_CACHE_DIR") ? getenv("MESA_SHADER_CACHE_DIR") : "-");
    printf("dbus %s\n", getenv("DBUS_SESSION_BUS_ADDRESS") ? getenv("DBUS_SESSION_BUS_ADDRESS") : "-");
    for (const char *s = hos_sandbox_said(); *s;) {
        const char *e = strchr(s, '\n');
        printf("said %.*s\n", e ? (int)(e - s) : (int)strlen(s), s);
        if (!e) break;
        s = e + 1;
    }
    return 0;
}
"""

FS_EXECUTE, FS_WRITE_FILE, FS_READ_FILE, FS_READ_DIR = 1 << 0, 1 << 1, 1 << 2, 1 << 3
FS_MAKE_REG, FS_MAKE_DIR, FS_REFER, FS_TRUNCATE, FS_IOCTL_DEV, FS_RESOLVE_UNIX = 1 << 8, 1 << 7, 1 << 13, 1 << 14, 1 << 15, 1 << 16
FS_REMOVE_FILE = 1 << 5
X86_64, AARCH64, I386 = 0xC000003E, 0xC00000B7, 0x40000003
SOCKET = {X86_64: 41, AARCH64: 198}
# (the kernel's numbers: arch/x86/entry/syscalls/syscall_64.tbl, include/uapi/asm-generic/unistd.h)
CALLS = {X86_64: {"clone": 56, "clone3": 435, "unshare": 272, "setns": 308, "userfaultfd": 323, "keyctl": 250, "add_key": 248,
                  "request_key": 249, "perf_event_open": 298, "bpf": 321, "ptrace": 101, "execve": 59,
                  "execveat": 322, "process_vm_readv": 310, "process_vm_writev": 311, "truncate": 76},
         AARCH64: {"clone": 220, "clone3": 435, "unshare": 97, "setns": 268, "userfaultfd": 282, "keyctl": 219, "add_key": 217,
                   "request_key": 218, "perf_event_open": 241, "bpf": 280, "ptrace": 117, "execve": 221,
                   "execveat": 281, "process_vm_readv": 270, "process_vm_writev": 271, "truncate": 45}}
ALLOW, ERRNO = 0x7FFF0000, 0x00050000
EPERM, EACCES, ENOSYS = 1, 13, 38
SIGCHLD, CLONE_VM, CLONE_FS, CLONE_FILES, CLONE_VFORK = 17, 0x100, 0x200, 0x400, 0x4000
PTHREAD_FLAGS = 0x3D0F00   # (glibc's clone for a thread: VM, FS, FILES, SIGHAND, THREAD, SYSVSEM, SETTLS, the TIDs)
CLONE_NEWTIME, CLONE_NEWNS, CLONE_NEWCGROUP, CLONE_NEWUTS = 0x80, 0x20000, 0x2000000, 0x4000000
CLONE_NEWIPC, CLONE_NEWUSER, CLONE_NEWPID, CLONE_NEWNET = 0x8000000, 0x10000000, 0x20000000, 0x40000000
W = FS_WRITE_FILE


def run(exe, *args, env=None):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, check=True, timeout=60, env=env).stdout.splitlines()


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def bpf_run(prog, arch, nr, arg0=0):
    """Classic BPF as seccomp runs it: struct seccomp_data {int nr; u32 arch; u64 ip; u64 args[6]}, little-endian"""
    data = struct.pack("<iIQ6Q", nr, arch, 0, arg0, 0, 0, 0, 0, 0)
    a, pc, steps = 0, 0, 0
    while True:
        steps += 1
        check(steps < 1000 and 0 <= pc < len(prog), "the filter runs off its end or loops")
        code, jt, jf, k = prog[pc]
        if code == 0x20:
            check(k + 4 <= len(data) and k % 4 == 0, "a load outside seccomp_data")
            a = struct.unpack_from("<I", data, k)[0]
            pc += 1
        elif code == 0x54:
            a &= k
            pc += 1
        elif code == 0x15:
            pc += 1 + (jt if a == k else jf)
        elif code == 0x35:
            pc += 1 + (jt if a >= k else jf)
        elif code == 0x06:
            return k
        else:
            raise SystemExit("FAIL: an instruction this filter should not have: %#x" % code)


def allowed(rules, path):
    """The rights rules give path: a rule covers its path and, for a folder, what is under it"""
    have = 0
    for acc, p in rules:
        if path == p or path.startswith(p.rstrip("/") + "/"):
            have |= acc
    return have


def test_mode(exe):
    out = {}
    for line in run(exe, "mode"):
        key, value = line.rsplit(" ", 1)
        out[key] = int(value)
    ON, OFF, STRICT = 1, 0, 2
    want = {"mode null": OFF, "mode []": OFF, "mode [1]": ON, "mode [0]": OFF, "mode [off]": OFF, "mode [OFF]": OFF,
            "mode [false]": OFF, "mode [no]": OFF, "mode [strict]": STRICT, "mode [STRICT]": STRICT, "mode [yes]": ON,
            "mode [on]": ON, "mode [2]": OFF, "mode [a-very-long-value-indeed]": OFF}
    check(all(out[k] == v for k, v in want.items()), "HOS_SANDBOX's values: %s" % out)
    for m, c in ((OFF, 0), (ON, 1), (STRICT, 1)):
        check(out["confine %d" % m] == c, "when to confine: mode %d (every mode but off)" % m)


def test_abi(exe):
    plans, opened = {}, {}
    for line in run(exe, "abi"):
        word, rest = line.split(" ", 1)
        if word == "abi":
            abi, eff, fs, net, scoped, flags = map(int, rest.split())
            plans[abi] = (eff, fs, net, scoped, flags)
        else:
            abi, text = rest.split(" ", 1)
            opened.setdefault(int(abi), []).append(text)
    check(plans[-1] == (0, 0, 0, 0, 0) and plans[0] == (0, 0, 0, 0, 0), "no Landlock: nothing handled")
    check(plans[1][1] == (1 << 13) - 1, "ABI 1: EXECUTE to MAKE_SYM")
    for abi in range(1, 12):
        eff, fs, net, scoped, flags = plans[abi]
        check(eff == min(abi, 9), "ABI %d is capped at the newest known, 9" % abi)
        check(bool(fs & FS_REFER) == (abi >= 2), "REFER from ABI 2 (%d)" % abi)
        check(bool(fs & FS_TRUNCATE) == (abi >= 3), "TRUNCATE from ABI 3 (%d)" % abi)
        check((net == 3) == (abi >= 4) and (net == 0) == (abi < 4), "TCP bind and connect from ABI 4 (%d)" % abi)
        check(bool(fs & FS_IOCTL_DEV) == (abi >= 5), "IOCTL_DEV from ABI 5 (%d)" % abi)
        check(bool(scoped & 2) == (abi >= 6), "signals scoped from ABI 6 (%d)" % abi)
        check(bool(scoped & 1) == (abi >= 9), "abstract sockets scoped from ABI 9 only: obs-vkcapture below it (%d)" % abi)
        check((flags == 8) == (abi >= 8) and (flags == 0) == (abi < 8), "TSYNC from ABI 8 (%d)" % abi)
        check(bool(fs & FS_RESOLVE_UNIX) == (abi >= 9), "RESOLVE_UNIX from ABI 9 (%d)" % abi)
    for abi in range(0, 12):
        texts = " | ".join(opened.get(abi, []))
        check(("session bus" in texts) == (abi < 9), "the session bus said open below ABI 9 only (%d)" % abi)
        check(("ioctls" in texts) == (abi < 5), "device ioctls said open below ABI 5 only (%d)" % abi)
        check(("TCP" in texts) == (abi < 4), "inherited TCP said open below ABI 4 only (%d)" % abi)
        for always in ("XTEST", "PulseAudio", "PipeWire", "GPU"):
            check(always in texts, "%s said open on every ABI (%d)" % (always, abi))
    check(any("Landlock is not in this kernel" in t for t in opened[0]), "no Landlock is said")
    # (the private folders: abstract sockets scoped from ABI 6 with them, as ABI 9 does without; nothing else changed; what
    # stays open said without the session bus)
    private, popened = {}, {}
    for line in run(exe, "abi"):
        word, rest = line.split(" ", 1)
        if word == "private":
            abi, fs, scoped, flag = map(int, rest.split())
            private[abi] = (fs, scoped, flag)
        elif word == "popen":
            abi, text = rest.split(" ", 1)
            popened.setdefault(int(abi), []).append(text)
    for abi in range(-1, 12):
        fs, scoped, flag = private[abi]
        check(fs == plans[abi][1], "the private folders change no file right (%d)" % abi)
        check(flag == (1 <= abi < 9), "the private folders are a plan's below ABI 9 only (%d)" % abi)
        check(bool(scoped & 1) == (abi >= 6), "with the private folders, abstract sockets scoped from ABI 6 (%d)" % abi)
        check(bool(scoped & 2) == (abi >= 6), "signals scoped from ABI 6 (%d)" % abi)
    for abi in range(1, 9):
        texts = " | ".join(popened.get(abi, []))
        check("session bus" not in texts and "private folders do not hide" in texts, "with them, the bus not said open (%d)" % abi)
        check(("abstract UNIX sockets" in texts) == (abi < 6), "abstract sockets said open below ABI 6 only (%d)" % abi)


def test_private_plan(exe, tmp):
    """What the game reads of the private folders (host/sandbox_plan.h sbx_private_*): the gate, the held reason, a
    restart's reading of mountinfo (the builder makes them and plans their binds: build_core::private_folders)"""
    # the gate: files and the network both, and ABI 9 or the private folders (with some Landlock); never either alone
    for line in run(exe, "gate"):
        fs, net, abi, pf, lets = map(int, line.split()[1:])
        want = fs and net and (abi >= 9 or (abi >= 1 and pf))
        check(lets == bool(want), "the gate for files %d, network %d, ABI %d, private folders %d: %d" % (fs, net, abi, pf, lets))

    # the held reason: why, and what lets it
    def why(status, err=1, apparmor=-1, clone=-1, maxns=-1, flatpak=0, threads=0):
        return run(exe, "why", status, err, apparmor, clone, maxns, flatpak, threads)[0].split(" ", 1)[1]
    USERNS, STEP, THREADS, BUS_ELSEWHERE, BUS_ABSTRACT, ROOT, RESTART = 6, 7, 5, 2, 3, 4, 10
    t = why(USERNS, apparmor=1)
    check("AppArmor" in t and "apparmor_restrict_unprivileged_userns" in t and "userns," in t and
          "/home/p/Games/Longshot/bin/longshot" in t, "Ubuntu's AppArmor restriction named, with its profile and the sysctl: %s" % t)
    t = why(STEP, err=1, apparmor=1)
    check("AppArmor" in t, "AppArmor's refusal at a mount (unshare allowed, no capability in it) named too: %s" % t)
    t = why(USERNS, clone=0)
    check("kernel.unprivileged_userns_clone=1" in t, "Debian's switch named: %s" % t)
    t = why(USERNS, err=28, maxns=0)
    check("user.max_user_namespaces" in t, "user.max_user_namespaces named: %s" % t)
    check("Flatpak" in why(USERNS, flatpak=1, apparmor=1), "a Flatpak named first")
    check("3 threads" in why(THREADS, threads=3), "threads already running named")
    check("DBUS_SESSION_BUS_ADDRESS" in why(BUS_ELSEWHERE) and "abstract" in why(BUS_ABSTRACT) and "root" in why(ROOT) and
          "restart" in why(RESTART), "the bus elsewhere, an abstract bus, root and a restart named")
    t = why(STEP, err=5)
    check("tmpfs on /run" in t and "left as it was" in t, "a failed step named, the game left as it was: %s" % t)
    for st in (USERNS, STEP, THREADS, BUS_ELSEWHERE):
        t = why(st, apparmor=1)
        check(t.startswith("a player's script mod is held") and "ABI 9 (kernel 7.1)" in t and "HOS_SANDBOX=0" in t,
              "every reason says ABI 9 and HOS_SANDBOX=0 too: %s" % t)

    # a restart's look at /proc/self/mountinfo: the private tmpfs on top of the folder, nothing else
    info = tmp / "mountinfo"
    info.write_text("22 1 0:21 / /run rw,nosuid,nodev shared:5 - tmpfs tmpfs rw,mode=755\n"
                    "23 1 0:22 / /tmp rw shared:6 - tmpfs tmpfs rw\n"
                    "90 22 0:50 / /run rw,nosuid,nodev - tmpfs longshot-private rw,mode=755,uid=1000\n"
                    "91 23 0:51 / /tmp rw - tmpfs longshot-private rw\n"
                    "92 91 0:52 / /tmp rw - tmpfs other rw\n"
                    "93 1 0:53 / /mnt/with\\040space rw - tmpfs longshot-private rw\n"
                    "94 1 0:54 / /srv rw - ext4 longshot-private rw\n", encoding="utf-8")
    got = {line.split(" ", 2)[2]: int(line.split(" ", 2)[1])
           for line in run(exe, "mountinfo", info, "/run", "/tmp", "/mnt/with space", "/srv", "/opt")}
    check(got == {"/run": 1, "/tmp": 0, "/mnt/with space": 1, "/srv": 0, "/opt": 0},
          "mountinfo: the private tmpfs on top only (another mount over it, another type, none): %r" % got)


def test_bpf(exe):
    for arch in (X86_64, AARCH64):
        out = run(exe, "bpf", arch)
        n = int(out[0].split()[1])
        prog = [tuple(map(int, line.split()[1:])) for line in out[1:1 + n]]
        check(n == len(prog) and n > 6, "the filter for %#x" % arch)
        check(out[-1] == "small 0", "a filter that does not fit is not built")
        sock = SOCKET[arch]
        for family, want in ((1, ALLOW), (16, ALLOW), (2, ERRNO | EACCES), (10, ERRNO | EACCES), (17, ERRNO | EACCES),
                             (31, ERRNO | EACCES), (40, ERRNO | EACCES), (0, ERRNO | EACCES)):
            check(bpf_run(prog, arch, sock, family) == want, "socket(%d) on %#x" % (family, arch))
        check(bpf_run(prog, arch, sock, (1 << 32) | 2) == ERRNO | EACCES, "AF_INET with high bits set")
        check(bpf_run(prog, arch, 425) == ERRNO | ENOSYS, "io_uring_setup refused")
        for nr in (0, 1, 3, 42, 57, 60, 202):
            check(bpf_run(prog, arch, nr, 2) == ALLOW, "call %d allowed on %#x" % (nr, arch))
        # (no namespace, and none of the kernel's riskier corners: the user namespace is the way to nf_tables)
        nr = CALLS[arch]
        check(bpf_run(prog, arch, nr["clone3"], 0) == ERRNO | ENOSYS, "clone3 is ENOSYS (glibc falls back to clone) on %#x" % arch)
        for flags in (SIGCHLD, PTHREAD_FLAGS, CLONE_VM | CLONE_VFORK | SIGCHLD):
            check(bpf_run(prog, arch, nr["clone"], flags) == ALLOW, "clone(%#x) allowed on %#x" % (flags, arch))
        for flag in (CLONE_NEWNS, CLONE_NEWCGROUP, CLONE_NEWUTS, CLONE_NEWIPC, CLONE_NEWUSER, CLONE_NEWPID, CLONE_NEWNET):
            check(bpf_run(prog, arch, nr["clone"], SIGCHLD | flag) == ERRNO | EPERM, "clone with %#x refused on %#x" % (flag, arch))
            check(bpf_run(prog, arch, nr["unshare"], flag) == ERRNO | EPERM, "unshare(%#x) refused on %#x" % (flag, arch))
        check(bpf_run(prog, arch, nr["unshare"], CLONE_NEWTIME) == ERRNO | EPERM, "unshare(CLONE_NEWTIME) refused")
        check(bpf_run(prog, arch, nr["unshare"], CLONE_FS | CLONE_FILES) == ALLOW, "unshare of the files or the cwd allowed")
        check(bpf_run(prog, arch, nr["clone"], (1 << 32) | SIGCHLD) == ALLOW, "clone's flags: the low 32 bits")
        for name in ("setns", "userfaultfd", "keyctl", "add_key", "request_key", "perf_event_open", "bpf", "ptrace",
                     "execve", "execveat", "process_vm_readv", "process_vm_writev"):
            check(bpf_run(prog, arch, nr[name], 0) == ERRNO | EPERM, "%s refused on %#x" % (name, arch))
        check(bpf_run(prog, I386, 102, 2) == ERRNO | ENOSYS and bpf_run(prog, I386, 359, 2) == ERRNO | ENOSYS,
              "another architecture's socketcall and socket refused")
        if arch == X86_64:
            check(bpf_run(prog, arch, 0x40000000 | 41, 2) == ERRNO | ENOSYS, "x32's socket refused")
    check(run(exe, "bpf", I386)[0] == "n 0", "no filter for an architecture the game is not built for")
    # (below Landlock ABI 3: truncate by path refused with EACCES, which the game's file layer asks the builder for)
    for arch in (X86_64, AARCH64):
        out = run(exe, "bpf", arch, 1)
        n = int(out[0].split()[1])
        prog = [tuple(map(int, line.split()[1:])) for line in out[1:1 + n]]
        nr = CALLS[arch]
        check(bpf_run(prog, arch, nr["truncate"], 0) == ERRNO | EACCES, "truncate refused below ABI 3 on %#x" % arch)
        check(bpf_run(prog, arch, SOCKET[arch], 1) == ALLOW and bpf_run(prog, arch, nr["execve"]) == ERRNO | EPERM,
              "the rest of the filter as without it on %#x" % arch)
        plain = [tuple(map(int, line.split()[1:])) for line in run(exe, "bpf", arch)[1:-1]]
        # (netlink: a game that reads its own pads alone; refused to one the builder confined, whose pads it reads)
        out = run(exe, "bpf", arch, 0, 1)
        confined = [tuple(map(int, line.split()[1:])) for line in out[1:1 + int(out[0].split()[1])]]
        check(bpf_run(confined, arch, SOCKET[arch], 16) == ERRNO | EACCES and bpf_run(plain, arch, SOCKET[arch], 16) == ALLOW,
              "netlink refused to a game the builder confined, allowed to one reading its own pads, on %#x" % arch)
        check(bpf_run(confined, arch, SOCKET[arch], 1) == ALLOW, "UNIX sockets still allowed on %#x" % arch)
        check(bpf_run(plain, arch, nr["truncate"], 0) == ALLOW, "truncate allowed from ABI 3 on %#x" % arch)


def profile_of(home):
    """The layout's profile (LONGSHOT_PROFILE)"""
    return home / ".local/share/longshot-launcher/profiles/ana"


def layout(tmp, trust=False, nup=False, headset=None, organized=False):
    """A launcher's layout: ~/.local/share/longshot (the launcher's launcher/ and the game's user folder), an installed game
    folder with bin/longshot, and a profile with a mod (whatever mods are on, every run is confined). nup: the game's files
    read in place from a .nup in ~/Downloads, which the game folder's index names. trust: the profile's trust.json there
    already, as the run before a restart made it. headset: "1" for the Headset row on, "0" for off. organized: #2708's layout
    (the image in data/)"""
    home = tmp / "home"
    user = home / ".local/share/longshot"
    (user / "launcher/work").mkdir(parents=True, exist_ok=True)
    (user / "launcher/settings.json").write_text("{}", encoding="utf-8")
    (profile_of(home) / "settings").mkdir(parents=True, exist_ok=True)   # (the settings' own folder: host/options_path.c)
    (profile_of(home) / "settings/settings.toml").write_text(
        '["system/graphics"]\n' + ("headset = %s\n" % ("true" if headset == "1" else "false") if headset else ""), encoding="utf-8")
    (home / ".cache").mkdir(parents=True, exist_ok=True)
    (home / ".ssh").mkdir(exist_ok=True)
    (home / ".ssh/id_ed25519").write_text("k", encoding="utf-8")
    game = tmp / "game"
    for sub in ("bin", "cache", "logs", "system_mods/discord"):
        (game / sub).mkdir(parents=True, exist_ok=True)
    if organized:
        (game / "data").mkdir()
    for f in ("data/image.bin" if organized else "image.bin", "bin/longshot", "longshot_env.txt", "longshot_version.txt"):
        (game / f).write_text("x", encoding="utf-8")
    profile = profile_of(home)
    (profile / "mods/heart").mkdir(parents=True, exist_ok=True)
    (profile / "mods/heart/mod.json").write_text(json.dumps({"id": "a/heart", "name": "Heart", "runtime": "js"}), encoding="utf-8")
    if nup:
        (home / "Downloads").mkdir(exist_ok=True)
        (home / "Downloads/game.nup").write_bytes(b"NUP\x01" + bytes(124))
        (home / "Downloads/other.txt").write_text("x", encoding="utf-8")
        path = str(home / "Downloads/game.nup").encode()
        head = bytearray(0x40)
        head[0:4] = b"LSRI"
        head[4:8] = struct.pack("<I", 1)
        head[0x38:0x3c] = struct.pack("<I", len(path))
        (game / "longshot_romfs.idx").write_bytes(bytes(head) + path)
    else:
        (game / "romfs").mkdir(exist_ok=True)
    run_dir = tmp / "run"
    run_dir.mkdir(exist_ok=True)
    (run_dir / "wayland-0").write_text("", encoding="utf-8")   # (a file standing in for the socket)
    (run_dir / "bus").write_text("", encoding="utf-8")
    if trust:
        (profile / "trust.json").write_text('{\n  "mods": []\n}\n', encoding="utf-8")
    return home, user, game, run_dir


def apply(exe, tmp, abi=9, sandbox="1", extra=None, no_user=False, no_profile=False, **kw):
    home, user, game, run_dir = layout(tmp, **kw)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "RX_", "LONGSHOT_", "XDG_", "VK_", "LD_", "MESA_",
                                                                       "__GL_", "Steam", "STEAM_", "WAYLAND", "PULSE", "PIPEWIRE",
                                                                       "DBUS_", "T_", "XR_"))}
    env.update(HOME=str(home), XDG_RUNTIME_DIR=str(run_dir), WAYLAND_DISPLAY="wayland-0", T_EXE=str(game / "bin/longshot"),
               T_GAME=str(game), T_OPTIONS=str(profile_of(home) / "settings/settings.toml"), T_ABI=str(abi))
    if not no_profile:
        env["LONGSHOT_PROFILE"] = str(profile_of(home))
    if sandbox is not None:
        env["HOS_SANDBOX"] = sandbox
    # (the builder names the drivers' caches of the game's own before it starts the game: build_core::driver_caches)
    (home / ".cache/longshot/mesa").mkdir(parents=True, exist_ok=True)
    env["MESA_SHADER_CACHE_DIR"] = str(home / ".cache/longshot/mesa")
    env.update(extra or {})
    out = run(exe, *(() if no_user else ("--user", str(user))), env=env)
    rules, said, info = [], [], {"restrict": [], "seccomp": [], "builder": [], "dbus": [], "trust": [], "scripts": [], "note": [], "mesa": [],
                                 "ruleset": [], "private": [], "bind": [], "held": [], "order": []}
    for line in out:
        word, _, rest = line.partition(" ")
        info["order"].append(word)
        if word == "rule":
            acc, path = rest.split(" ", 1)
            rules.append((int(acc), path))
        elif word == "said":
            said.append(rest)
        elif word in info:
            info[word].append(rest)
        elif word == "result":
            info["result"] = rest
    return rules, said, info, (home, user, game, run_dir)


def test_apply(cc, tmp_root):
    """host/sandbox_linux.c over a stand-in kernel: the builder confines the game (build_core::sandbox_linux, its own tests
    there), and the game only checks with the kernel, routes mods' network to the builder and adds seccomp. It never adds a Landlock rule"""
    (tmp_root / "exe").mkdir()
    exe = tmp_root / "exe/apply"
    src = tmp_root / "apply.c"
    src.write_text(APPLY_DRIVER, encoding="utf-8")
    subprocess.run([cc, "-std=gnu11", "-D_GNU_SOURCE", "-DHOS_SANDBOX_TEST", "-O1", "-Wall", "-I", str(ROOT / "host/posix"),
                    "-I", str(ROOT / "host"), str(src), str(ROOT / "host/sandbox_linux.c"), "-o", str(exe)],
                   check=True, timeout=120)
    n = [0]

    def fresh():
        n[0] += 1
        d = tmp_root / ("case%d" % n[0])
        d.mkdir()
        return d

    by = {"T_SAID_LANDLOCK": "9", "T_BUILDER_CONFINED": "1"}   # (the builder's hello's word, and the kernel's)
    # ABI 9, confined by the builder: seccomp alone, mods' network the builder's, scripts let
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra=by)
    check(not rules and not info["ruleset"] and not info["restrict"], "the game adds no Landlock rule of its own: %r" % rules)
    check(info["result"] == "0 confined 1" and info["scripts"] == ["1"] and info["seccomp"], "ABI 9: confined, scripts let")
    check(any("confined by the builder (Landlock ABI 9)" in s for s in said), "said: the builder confined it")
    # off, the default: the Mods tab gets no line (nothing is held, and the player chose nothing)
    for value in (None, "0"):
        rules, said, info, _ = apply(exe, fresh(), sandbox=value)
        check(info["result"] == "0 confined 0" and info["note"] == [""] and any(s.startswith("sandbox: off") for s in said),
              "HOS_SANDBOX=%s: off in the log, no note: %r" % (value, info["note"]))
    # the builder's word without the kernel's: files open, seccomp, scripts held
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra={"T_SAID_LANDLOCK": "9"})
    check(info["result"] == "0 confined 0" and info["scripts"] == ["0"] and not info["restrict"],
          "the builder's word alone is never taken: files open, the network closed, scripts held")
    check(info["note"][0].startswith("Sandbox: not confined whole"), "asked to confine and could not: the note: %r" % info["note"])
    # no word from the builder: the same, and strict refuses
    rules, said, info, _ = apply(exe, fresh(), trust=True)
    check(info["result"] == "0 confined 0" and not rules, "not confined by the builder: files open, seccomp")
    rules, said, info, _ = apply(exe, fresh(), trust=True, sandbox="strict")
    check(info["result"].startswith("-1"), "HOS_SANDBOX=strict refuses a game whose files the builder did not confine")
    # below ABI 9: scripts only with the private folders, as the kernel shows them
    rules, said, info, _ = apply(exe, fresh(), abi=8, trust=True, extra=dict(by, T_SAID_PRIVATE="6 1", T_SAID_LANDLOCK="8"))
    check(info["result"] == "0 confined 1" and info["scripts"] == ["0"] and info["held"] and info["held"][0],
          "ABI 8 without the private folders: confined, a player's script held with the builder's reason (%r)" % info["held"])
    tmp = fresh()
    home, user, game, run_dir = layout(tmp, trust=True)
    lines = "".join("%d 1 0:%d / %s rw - tmpfs longshot-private rw\n" % (30 + i, 40 + i, d)
                    for i, d in enumerate(("/run", "/tmp", str(run_dir))))
    (tmp / "mountinfo").write_text(lines, encoding="utf-8")
    rules, said, info, _ = apply(exe, tmp, abi=8, trust=True, extra=dict(by, T_SAID_LANDLOCK="8", T_SAID_PRIVATE="0 0",
                                                                         T_MOUNTINFO=str(tmp / "mountinfo")))
    check(info["scripts"] == ["1"] and any("private folders hold" in s for s in said),
          "ABI 8 with the private folders the kernel shows: scripts let (%r)" % said)
    # a restart: the network closed already, no second filter
    rules, said, info, _ = apply(exe, fresh(), trust=True, extra=dict(by, T_KERNEL_CONFINED="1"))
    check(info["result"] == "0 confined 1" and not info["seccomp"], "a restart: the filter of the run before kept")
    # no Landlock, strict
    rules, said, info, _ = apply(exe, fresh(), abi=0, sandbox="strict")
    check(info["result"].startswith("-1"), "HOS_SANDBOX=strict without Landlock refuses to start")


def test_game_told():
    """host/hos_main.c tells the game side what the sandbox did, once its log is open: files and the network both confined
    (never one of the two). And the game side's own reading of HOS_SANDBOX (game/crates/longshot-game/src/runtime.rs confined) takes
    as on exactly the words host/sandbox_plan.h sbx_mode_of takes as on: a word the host confines for must never let a
    player's script start unconfined"""
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    told = "game_set_confined(hos_sandbox_lets_scripts());"
    check(told in main, "host/hos_main.c does not tell the game side whether a player's script may start: %s" % told)
    check("game_set_held_why(hos_sandbox_held_why());" in main, "host/hos_main.c hands the game side the held reason")
    linux = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    check("lets_scripts = sbx_lets_scripts(fs, net, abi, hidden)" in linux,
          "Linux: files, the network and the local services (ABI 9, or the private folders)")
    windows = (ROOT / "host/sandbox_windows.c").read_text(encoding="utf-8")
    check("const char *hos_sandbox_held_why(void) { return lets_scripts ? \"\" : held_why; }" in linux and
          "const char *hos_sandbox_held_why(void) {" in windows, "the held reason given on both")
    check("int hos_sandbox_lets_scripts(void) { return confined && network_closed; }" in windows,
          "Windows: the container and no capability, never one of the two")
    banner = between(main, '    hos_log("run_id: %s", hos_report_run_id());', "    void hos_control_start(const char *version);")
    check(banner.index("hos_sandbox_log();") < banner.index(told), "what the sandbox did, in the log's banner, then the game side told")
    check(main.index(told) < main.index("    game_init();"), "the game side told before game_init")
    plan = (ROOT / "host/sandbox_plan.h").read_text(encoding="utf-8")
    mode_of = block(plan, "static inline int sbx_mode_of(const char *v) {")
    host_on = set(re.findall(r'!strcmp\(low, "([a-z0-9]+)"\)', mode_of))
    runtime = (ROOT / "game/crates/longshot-game/src/runtime.rs").read_text(encoding="utf-8")
    confined = block(runtime, "fn confined() -> bool {")
    game_on = set(re.findall(r'"([a-z0-9]+)"', between(confined, "HOS_SANDBOX", "eq_ignore_ascii_case")))
    check(host_on == {"1", "on", "true", "yes", "strict"} and game_on == host_on,
          "HOS_SANDBOX's on words: the host's %s, the game side's %s" % (sorted(host_on), sorted(game_on)))
    check("eq_ignore_ascii_case" in confined and "trim" not in confined, "the game side compares as the host does (any case, no trim)")


def test_source():
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    linux_main = main[main.rindex("int main(int argc, char **argv) {"):]
    check("hos_broker_main" not in main and "--broker" not in main,
          "no broker process: the game's program is never started as one (the builder serves what it did)")
    start = linux_main.index("hos_sandbox_start(argc, argv) < 0")
    check(linux_main.index("user_dir_early();") < start, "the user folder taken (the builder's) before the sandbox")
    check(start < linux_main.index("hos_display_init();") and start < linux_main.index("CreateThread("),
          "the sandbox before SDL and the game's thread")
    check(linux_main.index("hos_options_choose();") < start, "the sandbox after the settings file is chosen")
    src = ROOT / "builder/crates/build-core/src"
    linux_src = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    own = (src / "env_own.rs").read_text(encoding="utf-8")   # (the list build_core::game_env never takes from a file)
    game_env = (src / "game_env.rs").read_text(encoding="utf-8")
    for name in ("HOS_SANDBOX", "LONGSHOT_BUILDER_PIPES", "LONGSHOT_PADS_FD", "LONGSHOT_FILES_FD", "LONGSHOT_CRASH_BLOCK"):
        check('"%s",' % name in own, "%s is refused from longshot_env.txt and HOS_ENV_FILE's file" % name)
    check('pub const OWN_PREFIX: &str = "LONGSHOT_SANDBOX_";' in own, "and every LONGSHOT_SANDBOX_ name, the sandbox's switches")
    # (what the builder decided is said in its channel's hello, never handed in the environment: build_core::channel::Start)
    for gone in ("LONGSHOT_SANDBOX_BY_BUILDER", "LONGSHOT_SANDBOX_PRIVATE"):
        check(gone not in linux_src and gone not in (src / "sandbox_linux.rs").read_text(encoding="utf-8"),
              "%s is gone: the ABI and the private folders' status are hello's (game_builder_said)" % gone)
    check("if crate::env_own::own_on(name, case_blind) {" in game_env and "load_longshot_env" not in main,
          "the sandbox's switches come from the real environment only, never longshot_env.txt or HOS_ENV_FILE's file")
    linux = linux_src
    check("landlock_add_rule" not in linux and "landlock_restrict_self" not in linux and "unshare(" not in linux,
          "the game never confines its own files nor makes the private folders: the builder does (build_core::sandbox_linux)")
    check(linux.index("confined_by_builder()") < linux.rindex("return builder_confined(mode, plan.abi, game, fs);"),
          "the builder's word taken only with the kernel's")
    check(not (ROOT / "host/sandbox_private.h").exists(), "host/sandbox_private.h is gone (build_core::private_folders)")
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    check("SW(HOS_SANDBOX, player, enum," in table, "HOS_SANDBOX has its row")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "plan.c", tmp / "plan"
        src.write_text(PLAN_DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        test_mode(exe)
        test_abi(exe)
        test_bpf(exe)
        test_private_plan(exe, tmp)
        test_apply(args.cc, tmp)
        test_game_told()
    test_source()
    print("PASS: HOS_SANDBOX and when it confines (off unless on or strict), the Landlock plan per ABI, the seccomp "
          "filter, the private folders' gate, sandbox_linux.c over a stand-in kernel, the game side told, the order "
          "in main()")


if __name__ == "__main__":
    main()

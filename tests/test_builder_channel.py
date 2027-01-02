"""The game's side of its channel to the builder (host/builder_channel.{h,c}; docs/dev/reference/build.md, "The game's
channel to its builder"): the variable's value, and the ends claimed on a real SOCK_SEQPACKET socket pair (made
close-on-exec so nothing the game starts has it, the variable taken out of the environment) and handed over once; on
Windows a real pipe's two handles, made not inheritable the same way; the variable's name the builder's side
(build_core::channel) gives. The frames and messages are the game side's client's (game/crates/longshot-game
builder_link.rs) and its tests'. No game or GPU.

python -I -B tests/test_builder_channel.py [--cc gcc]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]

CHANNEL_TEST = r"""
#include "builder_channel.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

static void the_variable(void) {
    long long r = 0, w = 0;
    assert(bc_parse_env("5,6", &r, &w) == 2 && r == 5 && w == 6);
    assert(bc_parse_env("12345678,0", &r, &w) == 2 && r == 12345678 && w == 0);
    assert(bc_parse_env("5", &r, &w) == 1 && r == 5 && w == 5);
    assert(!bc_parse_env(NULL, &r, &w) && !bc_parse_env("", &r, &w));
    assert(!bc_parse_env("5,", &r, &w) && !bc_parse_env(",6", &r, &w) && !bc_parse_env("5,6,7", &r, &w));
    assert(!bc_parse_env("a,6", &r, &w) && !bc_parse_env("5, 6", &r, &w) && !bc_parse_env("-1,6", &r, &w));
    assert(!bc_parse_env("99999999999999999999999,6", &r, &w));
}

#ifdef _WIN32
static int inheritable(HANDLE h) {
    DWORD flags = 0;
    return GetHandleInformation(h, &flags) && (flags & HANDLE_FLAG_INHERIT);
}

static void put(const char *value) { _putenv_s(LONGSHOT_BUILDER_CHANNEL, value ? value : ""); }

static void ends(char *value, size_t cap, HANDLE rd, HANDLE wr) {
    snprintf(value, cap, "%lld,%lld", (long long)(intptr_t)rd, (long long)(intptr_t)wr);
}

/* What is no channel: nothing changed, or -1 and the variable taken out */
static void not_a_channel(void) {
    HANDLE rd, wr;
    char value[64];
    long long r = -1, w = -1;
    put(NULL);
    assert(bc_take(&r, &w) == 0 && r == -1);
    put("junk");
    assert(bc_take(&r, &w) == -1 && !getenv(LONGSHOT_BUILDER_CHANNEL));
    put("5");
    assert(bc_take(&r, &w) == -1 && "one number: Linux's socket, not Windows' pipes");
    assert(CreatePipe(&rd, &wr, NULL, 0));
    ends(value, sizeof value, rd, wr);
    CloseHandle(rd), CloseHandle(wr);
    put(value);
    assert(bc_take(&r, &w) == -1 && "handles that are not open");
    assert(r == -1 && w == -1);
}

/* bc_claim at the start: both ends private (not inherited by what the game starts) and the variable gone before
   anything is started; bc_take later hands them over, once */
static void claimed_at_the_start(void) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};   /* (the game's ends as the builder leaves them: inheritable) */
    HANDLE rd, wr;
    char value[64];
    long long r = -1, w = -1;
    assert(CreatePipe(&rd, &wr, &sa, 0) && inheritable(rd) && inheritable(wr));
    ends(value, sizeof value, rd, wr);
    put(value);
    assert(bc_claim() == 1);
    assert(!inheritable(rd) && !inheritable(wr) && !getenv(LONGSHOT_BUILDER_CHANNEL));
    assert(bc_claim() == 1 && "claimed: the same answer again");
    assert(bc_take(&r, &w) == 1 && r == (long long)(intptr_t)rd && w == (long long)(intptr_t)wr);
    assert(bc_take(&r, &w) == 0 && "taken: no second owner of the same end");
    CloseHandle(rd), CloseHandle(wr);
}
#else
static int cloexec(int fd) { return (fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0; }

static void pair(int sv[2]) {
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) == 0);
    /* (the game's end as the builder leaves it: inheritable) */
    fcntl(sv[1], F_SETFD, 0);
}

/* What is no channel: nothing changed, or -1 and the variable taken out */
static void not_a_channel(void) {
    int p[2];
    char value[32];
    long long r = -1, w = -1;
    unsetenv(LONGSHOT_BUILDER_CHANNEL);
    assert(bc_take(&r, &w) == 0 && r == -1);
    setenv(LONGSHOT_BUILDER_CHANNEL, "junk", 1);
    assert(bc_take(&r, &w) == -1 && !getenv(LONGSHOT_BUILDER_CHANNEL));
    setenv(LONGSHOT_BUILDER_CHANNEL, "1000", 1);
    assert(bc_take(&r, &w) == -1 && "a descriptor that is not open");
    setenv(LONGSHOT_BUILDER_CHANNEL, "5,6", 1);
    assert(bc_take(&r, &w) == -1 && "two numbers: Windows' pipes, not Linux's socket");
    assert(pipe(p) == 0);
    snprintf(value, sizeof value, "%d", p[0]);
    setenv(LONGSHOT_BUILDER_CHANNEL, value, 1);
    assert(bc_take(&r, &w) == -1 && "a pipe is not the socket");
    close(p[0]), close(p[1]);
    assert(r == -1 && w == -1);
}

/* bc_claim at the start: the end private and the variable gone before anything is started; bc_take later hands it
   over, once */
static void claimed_at_the_start(void) {
    int sv[2];
    char value[32];
    long long r = -1, w = -1;
    pair(sv);
    snprintf(value, sizeof value, "%d", sv[1]);
    setenv(LONGSHOT_BUILDER_CHANNEL, value, 1);
    assert(bc_claim() == 1);
    assert(cloexec(sv[1]) && !getenv(LONGSHOT_BUILDER_CHANNEL));
    assert(bc_claim() == 1 && "claimed: the same answer again");
    assert(bc_take(&r, &w) == 1 && r == sv[1] && w == sv[1]);
    assert(bc_take(&r, &w) == 0 && "taken: no second owner of the same end");
    close(sv[0]), close(sv[1]);
}
#endif

int main(void) {
    the_variable();
    not_a_channel();
    claimed_at_the_start();
    puts("builder channel: ok");
    return 0;
}
"""


def sources():
    """The game's constants are the builder's"""
    header = (ROOT / "host" / "builder_channel.h").read_text(encoding="utf-8")
    core = (ROOT / "builder" / "crates" / "build-core" / "src" / "channel.rs").read_text(encoding="utf-8")
    name = re.search(r'#define LONGSHOT_BUILDER_CHANNEL "([A-Z_]+)"', header).group(1)
    if f'pub const ENV: &str = "{name}";' not in core:
        raise SystemExit("build_core::channel::ENV is not host/builder_channel.h's LONGSHOT_BUILDER_CHANNEL")
    # (never from a file of switches: a path's name, build_core::env_own's list)
    own = (ROOT / "builder" / "crates" / "build-core" / "src" / "env_own.rs").read_text(encoding="utf-8")
    by_name = own[own.index("pub const PATH_BY_NAME"):]
    if '"LONGSHOT_BUILDER_CHANNEL",' not in by_name[:by_name.index("];")]:
        raise SystemExit("build_core::env_own: longshot_env.txt may set LONGSHOT_BUILDER_CHANNEL (it must refuse it)")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    sources()
    scratch = ROOT / "target" / "test-scratch"
    scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="builder-channel-", dir=scratch) as tmp:
        src, exe = Path(tmp) / "channel_test.c", Path(tmp) / "channel-test"
        src.write_text(CHANNEL_TEST, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src),
                        str(ROOT / "host" / "builder_channel.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the game's channel to its builder")


if __name__ == "__main__":
    main()

"""Mods' network engine in the game (host/net_engine.c: the in-process engine of a run with no builder; the builder's
own is builder/crates/net-broker, whose tests hold the framing and the policy), and the renderer's table of the
builder's ops:

- the in-process engine's address rule's special ranges;
- MkwVkHost's version 51: the builder's op (game/game.h game_builder_perf_send), then
  versions 54's, 55's and 56's, in the struct (tests/vk_host_members.py: together, in version order), each set to the
  game side's function in host/rx_backend.c's table.

The frames of the builder's connections are Rust's now: build_core::frame's tests and builder_link's slots.rs tests.

    python -I -B tests/test_net_engine.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from vk_host_members import api_version, host_members, host_sets, host_table, in_order  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the engine's test driver is built for Linux (pthreads, libdl)"}

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>

static int failed;
#define CHECK(name, cond) do { if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

/* (game/game.h's, the game side's Rust in the game: stand-ins) */
void game_free(void *p) { free(p); }
int game_builder_net_channel(void) { return -1; }
int game_builder_net_running(void) { return 0; }
/* (host/net_engine.c's: the build's system mods' ipc patterns; none here) */
int game_system_ipc(int i, const char **pattern) { (void)i, (void)pattern; return 0; }

/* host/net_engine.c's address rule (the in-process engine's, for a game the sandbox does not confine) */
static void net_rules(void) {
    int bnet_peer_refused(const char *text, int lan);
    CHECK("net 192.0.0/24 and 192.88.99/24 are local", bnet_peer_refused("192.0.0.8", 0) && bnet_peer_refused("192.88.99.1", 0));
    CHECK("net 6to4 of a private address is local", bnet_peer_refused("[2002:c0a8:0101::1]", 0) &&
                                                    !bnet_peer_refused("2002:cb00:7105::1", 0));
    CHECK("net a public address is not", !bnet_peer_refused("203.0.113.5", 0) && !bnet_peer_refused("192.0.1.1", 0));
}

int main(void) {
    net_rules();
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "driver.c", tmp / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "host"), str(src),
                        str(ROOT / "host/net_engine.c"), "-o", str(exe), "-pthread", "-ldl"], check=True, timeout=120)
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    # (version 51: the builder's op in MkwVkHost, then version 54's texture packs, version 55's effects' reports
    #  and world layer and 56's models; later versions' after those: tests/vk_host_members.py; host/rx_backend.c's
    #  vk_host sets each to the game side's function)
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    later = ["game_texture_replacement", "game_texture_replacement_image", "game_texture_replacement_free", "game_post_report",
             "game_world_draws", "game_world_models"]
    if api_version(api) < 51 or not in_order(host_members(api), ["builder_perf_send"] + later):
        raise SystemExit("FAIL: vk_api.h: MkwVkHost's builder ops are not version 51's, then version 54's texture packs, "
                         "version 55's two and 56's one")
    wrong = host_sets(host_table((ROOT / "host/rx_backend.c").read_text(encoding="utf-8")),
                      [(m, "game_" + m) for m in ("builder_perf_send",)] +
                      [(m, m) for m in later])
    if wrong:
        raise SystemExit("FAIL: host/rx_backend.c: vk_host does not set the builder's op, the texture packs', "
                         "version 55's two and 56's one to the game side's (member, wanted, set): %r" % wrong)
    for f, needs in (("gpu/vk/perf_report.cpp", "if (host && host->builder_perf_send) {"),):
        if needs not in (ROOT / f).read_text(encoding="utf-8"):
            raise SystemExit("FAIL: %s does not ask the builder first (%s)" % (f, needs))
    lines = out.stdout.splitlines()
    bad = [line for line in lines if line.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d" % out.returncode]))
    print("PASS: %d checks of the in-process network engine's address rule, and the renderer's table of the builder's "
          "ops" % len(lines))


if __name__ == "__main__":
    main()

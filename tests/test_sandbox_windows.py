"""The Windows process sandbox's decisions (host/sandbox_win_plan.h, the game's side; the builder works out the plan and
starts the confined game, builder/crates/build-core/src/sandbox_windows.rs and its plan.rs and gather.rs, and serves its
files and pads; host/sandbox_windows.c runs inside, game/crates/longshot-game's builder_link is the confined game's side;
docs/dev/reference/sandbox.md#windows), with no Windows: the plain-C parts built for this host, and the sources read. The
plan's rules (the ACL plan for a launcher's layout, nothing at or above the player's own folders or the record's, the
access masks), the record of the grants and a grant that failed are the builder's Rust and its unit tests
(cargo test -p build-core sandbox_windows).

- the start decision: HOS_SANDBOX's values (1: a game outside a container refuses to start, the builder starts it
  in one; unset and 0: it runs; strict), a process already in an AppContainer (always INSIDE, whatever HOS_SANDBOX says), the
  builder's --prepare-shaders;
- the note's lines (the builder's hello's note: sandbox lines only, no control characters), the .nup's handle text, the
  needs list read back;
- in the sources: the builder starts each process suspended with a handle list and the AppContainer with no capability,
  puts the game in its job before it runs, makes each of the game's pipes itself (one instance, its owner's DACL,
  connected by the builder) and serves them, works out the plan itself (no run of the game's program before the game's),
  tries a start Windows could not
  load once more without extension points and writes logs\\longshot_sandbox.txt; the game never starts itself confined
  and makes or names no pipe; there is no process of the game's serving anything and nothing impersonates the game; the builder's file service
  opens a folder at a time, never through a link, and hands no more than the access decided; the client takes each
  handle from the builder's list once and then from its reconnect, and reads each reply into a buffer of the call's own; Windows' main() calls the sandbox after the settings file is chosen and before the log and
  the game run's start; the sandbox's variables are refused from longshot_env.txt and have their rows;
- with LONGSHOT_MINGW set (llvm-mingw's folder), every Windows file of the sandbox and the game's side syntax-checked for
  x86_64-w64-mingw32.

    python -I -B tests/test_sandbox_windows.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "builds the plan's plain C with the host's gcc; the Windows code itself is a Windows run's (docs/dev/reference/sandbox.md#windows)"}

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include "sandbox_win_plan.h"
#include <stdio.h>
#include <stdlib.h>

static int failed, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

static void decide(void) {
    CHECK("unset: run", sbxw_decide(sbx_mode_of(NULL), 0, 0) == SBXW_RUN);
    CHECK("empty: run", sbxw_decide(sbx_mode_of(""), 0, 0) == SBXW_RUN);
    CHECK("1: refused", sbxw_decide(sbx_mode_of("1"), 0, 0) == SBXW_REFUSE);
    CHECK("strict: refused", sbxw_decide(sbx_mode_of("strict"), 0, 0) == SBXW_REFUSE);
    CHECK("0: run", sbxw_decide(sbx_mode_of("0"), 0, 0) == SBXW_RUN);
    CHECK("off, FALSE, no: run", sbxw_decide(sbx_mode_of("off"), 0, 0) == SBXW_RUN &&
                                 sbxw_decide(sbx_mode_of("FALSE"), 0, 0) == SBXW_RUN && sbxw_decide(sbx_mode_of("no"), 0, 0) == SBXW_RUN);
    CHECK("in a container, 0: inside", sbxw_decide(sbx_mode_of("0"), 1, 0) == SBXW_INSIDE);
    CHECK("in a container, unset: inside", sbxw_decide(sbx_mode_of(NULL), 1, 0) == SBXW_INSIDE);
    CHECK("prepare-shaders, 1: run", sbxw_decide(sbx_mode_of("1"), 0, 1) == SBXW_RUN);
    CHECK("prepare-shaders, unset: run", sbxw_decide(sbx_mode_of(NULL), 0, 1) == SBXW_RUN);
    CHECK("prepare-shaders in a container: inside", sbxw_decide(sbx_mode_of("1"), 1, 1) == SBXW_INSIDE);
    CHECK("an unknown value is unset's: run", sbxw_decide(sbx_mode_of("maybe"), 0, 0) == SBXW_RUN);
}

static void note(void) {
    CHECK("note: a sandbox line", sbxw_note_line_ok("sandbox: confined", 17));
    CHECK("note: another line", !sbxw_note_line_ok("vk: hello there", 15));
    CHECK("note: a control character", !sbxw_note_line_ok("sandbox: a\033[2J", 14));
}

/* a player's report (Windows 11): the .nup's read grant failed with error 5, which ended the start with nup_moved: the
   builder opens the .nup and passes its handle */
static void handles_and_failures(void) {
    uint64_t h = 0;
    CHECK("nup handle: read", sbxw_handle_parse("0x1a4", &h) && h == 0x1a4);
    CHECK("nup handle: not hex, empty, too long, a low bit refused",
          !sbxw_handle_parse("1a4", &h) && !sbxw_handle_parse("0x", &h) && !sbxw_handle_parse("0x1a4g", &h) &&
          !sbxw_handle_parse("0x100000000", &h) && !sbxw_handle_parse("0x1a6", &h) && !sbxw_handle_parse("0x0", &h) &&
          !sbxw_handle_parse(NULL, &h));
    const char *needs = "D:\\Game|E:\\a.nup";   /* (the builder's list: build_core::sandbox_windows::plan::needs_add) */
    char one[SBXW_PATH_MAX];
    size_t at = 0;
    CHECK("needs: read back in order", sbxw_needs_next(needs, &at, one, sizeof one) && !strcmp(one, "D:\\Game") &&
                                       sbxw_needs_next(needs, &at, one, sizeof one) && !strcmp(one, "E:\\a.nup") &&
                                       !sbxw_needs_next(needs, &at, one, sizeof one));
    at = 0;
    CHECK("needs: empty parts skipped", sbxw_needs_next("||D:\\x|", &at, one, sizeof one) && !strcmp(one, "D:\\x"));
}

int main(void) {
    handles_and_failures();
    decide();
    note();
    printf("checks %d\n", checks);
    return failed;
}
"""


def check(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def test_source():
    sbx = (ROOT / "host/sandbox_windows.c").read_text(encoding="utf-8")
    # (the confined game's side of the builder's pipes: game/crates/longshot-game's builder_link, in Rust)
    link = ROOT / "game/crates/longshot-game/src/builder_link"
    slots = (link / "slots.rs").read_text(encoding="utf-8")
    client = "".join((link / f).read_text(encoding="utf-8") for f in ("slots.rs", "files.rs", "pads.rs")) + \
        (link.parent / "builder_link.rs").read_text(encoding="utf-8")
    rs = (ROOT / "builder/crates/build-core/src/sandbox_windows.rs").read_text(encoding="utf-8")
    # (the builder starts the confined game: build_core::sandbox_windows; nothing of the game starts a process confined)
    start = between(rs, "fn start(s: Start<'_>)", "use windows_sys::Win32::System::Threading::UpdateProcThreadAttribute;")
    check("caps.AppContainerSid = sid.0" in start and "PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES" in start and
          "CapabilityCount" not in start and "Capabilities =" not in start, "the AppContainer is given no capability")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", sbx + client + rs, flags=re.S)
    check("S-1-15-3-" not in code and "WinCapability" not in code and "DeriveCapabilitySids" not in code,
          "no capability SID anywhere in the sandbox's code (internetClient is S-1-15-3-1)")
    check("CREATE_SUSPENDED" in start and "PROC_THREAD_ATTRIBUTE_HANDLE_LIST" in start and "STARTF_USESTDHANDLES" in start,
          "a process is started suspended, inheriting its handle list alone, its standard handles the builder's")
    check("EXTENSION_POINT_DISABLE" in start and "if s.no_extensions" in start,
          "the second try turns Windows' legacy extension points off")
    confined = between(rs, "    fn confined(", "    /// The connections the builder serves the game")
    check(confined.index("adopt(game.as_raw_handle())") < confined.index("serving.serve(slot, server)") <
          confined.index("ResumeThread(thread.as_raw_handle()"),
          "the game is put in the builder's job, its pipes served, then let go")
    check(confined.index("gather::plan_for(cmd, settings.as_deref())") < confined.index("files.root(p, *a)") < confined.index("grant(p, *a, &sid)") <
          confined.index("sid: Some(&sid)"), "the builder's plan, then the roots and the grants, then the game")
    check(confined.count("start(Start {") == 1 and "plan_only" not in rs and "LONGSHOT_SANDBOX_PLAN" not in rs,
          "no run of the game's program before the game's own: the builder works the plan out itself")
    gather = (ROOT / "builder/crates/build-core/src/sandbox_windows/gather.rs").read_text(encoding="utf-8")
    plan_rs = (ROOT / "builder/crates/build-core/src/sandbox_windows/plan.rs").read_text(encoding="utf-8")
    check("CreateProcess" not in gather and "Command::new" not in gather and "plan::plan(&input)" in gather and
          "never: never_of(&env)" in gather and "record_dir: record" in gather,
          "the plan is the builder's own, made with the never list and the record's folder, starting nothing")
    add = between(plan_rs, "    pub fn add(&mut self", "    /// `dir\\leaf` added")
    check(add.index("norm.len() <= 3") < add.index("input.never") < add.index("input.record_dir") < add.index("self.g.push("),
          "a grant: no drive's root, nothing at or above the never list or the record's folder, before it is added")
    files_rs = (ROOT / "builder/crates/build-core/src/files_windows.rs").read_text(encoding="utf-8")
    check("FILE_OPEN_REPARSE_POINT" in files_rs and "DUPLICATE_CLOSE_SOURCE" in files_rs and "fn open_parent(" in files_rs and
          "is_reparse(&next)" in files_rs and "opened_ok(r, &h, link_ok)" in files_rs,
          "the builder's file service walks a folder at a time, never through a link, checks what it opened, then gives it")
    check("CreateProcessW" not in re.sub(r"/\*.*?\*/|//[^\n]*", "", sbx, flags=re.S) and "start_confined" not in sbx and
          "relaunch(" not in sbx, "the game never starts itself or another process in the container")
    check("JOB_OBJECT_LIMIT_BREAKAWAY_OK" not in code, "nothing breaks away from the job")
    # (the pipes: made by the builder, one instance, its owner's alone, connected by the builder and checked)
    pipe = between(rs, "    pub fn pipe_pair()", "    /// The environment block")
    check("FILE_FLAG_FIRST_PIPE_INSTANCE" in pipe and "PIPE_REJECT_REMOTE_CLIENTS" in pipe and '"D:P(A;;GA;;;OW)"' in pipe and
          "GetNamedPipeClientProcessId" in pipe and "SECURITY_IDENTIFICATION" in pipe,
          "each of the builder's pipes: the first instance, local only, its owner's DACL, its client the builder's own end")
    # (mods' network channels are the builder's too, build_driver::net: the same pipe_pair)
    check("CreateNamedPipe" not in client and "ConnectNamedPipe" not in client and "LONGSHOT_BROKER_PIPE" not in client + sbx,
          "the game makes, listens on and names no pipe")
    # (the .nup: opened by the builder and passed; a confined game that cannot read what it needs ends)
    check("LONGSHOT_NUP_HANDLE" in confined and "code == 72" in confined,
          "the .nup's handle passed; a confined game that could not read what it needs is said")
    # (what the builder decided: in the game's hello (build_core::channel::Start), before the start, never its environment)
    said = between(confined, "// (what the builder decided, said in the game's hello", "let env = env_block(cmd, &set);")
    check("s.needs = needs.split('|')" in said and "s.note = note_lines(&said);" in said and
          confined.index("start_said.lock()") < confined.index("start(Start {"),
          "the builder says the needs and its notes in the game's hello, before the game starts (the user folder: every start's, crate::channel::Start::of)")
    plan_h = (ROOT / "host/sandbox_win_plan.h").read_text(encoding="utf-8")
    note_max = re.search(r"#define SBXW_NOTE_MAX (\d+)u", plan_h)
    check(note_max and "const NOTE_MAX: usize = %s;" % note_max.group(1) in rs,
          "the builder cuts its notes at what the game reads (SBXW_NOTE_MAX)")
    main_c = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    for gone in ("LONGSHOT_SANDBOX_NEEDS", "LONGSHOT_SANDBOX_NOTE", "LONGSHOT_SANDBOX_USER"):
        check(gone not in rs + sbx + plan_h + main_c, "%s is gone: hello says it (game_builder_said)" % gone)
    inner = block(sbx, "static void inside(void) {")
    check('game_builder_said("note"' in inner and
          inner.index("hos_file_hooks_install()") < inner.index('game_builder_said("needs"') < inner.index("bnet_use_builder") and
          "TerminateProcess(GetCurrentProcess(), SBXW_NEED_EXIT)" in inner,
          "the confined game installs its file layer, then probes what it needs (through the builder) before anything else")
    ix = (ROOT / "host/romfs_index.c").read_text(encoding="utf-8")
    check("SBXW_NUP_HANDLE_ENV" in ix and "FILE_TYPE_DISK" in ix and "nup_denied:" in ix and "ERROR_ACCESS_DENIED" in ix,
          "the .nup's reader takes the passed handle, and says denied apart from gone")
    # (a confined start Windows could not load: once more without extension points, never unconfined; the report)
    run = between(rs, "    pub fn run(", "    /// One confined start:")
    check("confined(cmd, started, adopt, true, block, start)" in run and "report(cmd, code, what, &second)" in run and
          "longshot_sandbox.txt" in run, "a start Windows could not load: tried again confined, the report written")
    sandbox_start = block(sbx, "int hos_sandbox_start(int argc, char **argv) {")
    check("SBXW_REFUSE" in sandbox_start and "return -1;" in sandbox_start and 'getenv("HOS_SANDBOX")' in sandbox_start,
          "a game to be confined that the builder did not start in its container does not start")
    check("SBXW_PLAN_ENV" not in sbx and "sbxw_plan" not in sbx and "@@plan" not in sbx,
          "the game makes no plan: the builder's (build_core::sandbox_windows::plan)")

    # (no other process: the game's side only connects, and nothing acts as the game)
    check("hos_broker_win_main" not in client + sbx and "CreateThread(" not in client and "BROKER_WIN_SERVE_ENV" not in client + sbx,
          "no process of the game's serves anything: the builder serves the game's pipes")
    check("ImpersonateLoggedOnUser(" not in client and "ImpersonateNamedPipeClient(" not in client,
          "nothing acts as the game: what the game names is the builder's (its save_download)")
    # (two pipes, the pads' and the files': no main one, whose greeting only said what hello says)
    check("pub const SLOTS: usize = 2;" in slots and "const SLOTS: usize = 2;" in rs and "MAIN" not in slots and
          "game_builder_connect" not in client + sbx, "the builder's pipes are the pads' and the files' alone")
    slot = between(slots, "pub fn slot_end(slot: usize)", "#[cfg(unix)]")
    check("PIPES_ENV" in slots and "TAKEN" in slot and "swap(true" in slot and "game_builder_reconnect(" in slot,
          "the game takes each of its pipe ends once from the builder's list, then from the builder's reconnect")
    check("SetHandleInformation(raw, HANDLE_FLAG_INHERIT, 0)" in slots, "the game's pipe ends are kept from what it starts")
    serve_rs = between(rs, "    pub(crate) mod serve {", "    /// The grants added this start written to the record")
    check("RECONNECTS_MAX" in serve_rs and "slot != PADS" in serve_rs and "T_FILE if slot == FILES" in serve_rs,
          "the builder: the pads only on the pads' connection, the files only on the files', reconnects bounded")
    # (a request's buffers are the connection's own: no allocation per request, each connection behind its own lock)
    conn = between(slots, "pub struct Conn {", "impl Default for Conn")
    check("out: [u8;" in conn and "back: [u8;" in conn, "a connection's buffers are its own arrays")
    # (the grants' record: the container's SID from its name, never the record's; its paths held to the never list)
    revoke_all = between(rs, "    pub fn revoke_all()", "    /// A handle made inheritable")
    check("r.sid" not in revoke_all and "container_sid(false)" in revoke_all and "r.keep(&never(" in revoke_all,
          "sandbox-revoke takes the container's SID from its name, never the record's, and drops what the never list holds")
    check('l.call_for("perf_send"' in client and "side_request" not in client,
          "a summary's send is the builder's (its channel's perf_send, on a thread of the builder's): no side channel")

    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    win_main = between(main, "int main(int argc, char **argv) {\n#else\nstatic int game_main(int argc, char **argv) {",
                       "longshot_log.txt")
    at = win_main.index("hos_sandbox_start(argc, argv)")
    check(win_main.index("hos_options_choose();") < at, "the sandbox after the settings file is chosen")
    check("hos_sandbox_exit_code" not in main and "sandbox > 0" not in win_main, "no plan-only run, and no exit code of one")
    check("hos_sandbox_probe" not in main, "no probe at main's first line: the builder only starts the game again")
    rest = main[main.index("hos_sandbox_start(argc, argv);\n        if (sandbox < 0)"):]
    check(rest.index("longshot_log.txt") < rest.index("    game_init();"), "the sandbox before the log and the game side's start")
    # (build_core::env_own's list: never from longshot_env.txt or HOS_ENV_FILE's file, build_core::game_env)
    allowed = (ROOT / "builder/crates/build-core/src/env_own.rs").read_text(encoding="utf-8")
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    for name in ("LONGSHOT_NUP_HANDLE", "LONGSHOT_BUILDER_PIPES"):
        check('"%s"' % name in allowed and "SW(%s," % name in table,
              "%s is refused from longshot_env.txt and has its row" % name)
    for name in ("LONGSHOT_SANDBOX_NEEDS", "LONGSHOT_SANDBOX_NOTE", "LONGSHOT_SANDBOX_USER"):
        check("GONE(%s," % name in table and "SW(%s," % name not in table, "%s's row is a GONE one" % name)
    check("LONGSHOT_BROKER_PIPE" not in allowed + table and "LONGSHOT_SANDBOX_PROBE" not in allowed + table and
          "LONGSHOT_SANDBOX_PLAN" not in allowed + table, "the named pipe's, the probe's and the plan-only run's variables are gone")
    # (the saves' folder: chosen by the builder as the game would, the confined game told the one chosen)
    check(win_main.index("user_dir_early();") < at, "the user folder is taken before the sandbox")
    early = block(main, "static void user_dir_early(void) {")
    check('game_builder_said("user", said, sizeof said)' in early, "the game takes the user folder the builder chose, as its hello says")
    check("crate::user_folder::user_of(" in gather and ", false, &mut notes)" in gather,
          "the plan serves the user folder the builder chose (build_core::user_folder), moving nothing itself")
    if (ROOT / "host/net_engine.c").exists():   # (mods' network engine)
        net = (ROOT / "host/net_engine.c").read_text(encoding="utf-8")
        link = block(net, "BNetLink *bnet_link_open(void) {")
        check(link.index("routed()") < link.index("bnet_link_from_handle") < link.index("engine_new("),
              "a confined game asks the builder for mods' network and never starts an engine of its own")


def test_mingw():
    mingw = os.environ.get("LONGSHOT_MINGW")
    clang = Path(mingw, "bin", "x86_64-w64-mingw32-clang") if mingw else None
    if not clang or not clang.exists():
        print("(no LONGSHOT_MINGW: the Windows files were not syntax-checked here)")
        return 0
    files = ["host/sandbox_windows.c", "host/hos_file_windows.c"]
    files += ["host/net_engine.c"] if (ROOT / "host/net_engine.c").exists() else []
    for f in files:
        r = subprocess.run([str(clang), "-fsyntax-only", "-std=gnu11", "-fms-extensions", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "host"), "-I", str(ROOT / "builder/rt"), "-I", str(ROOT / "game"), str(ROOT / f)],
                           capture_output=True, text=True, timeout=120)
        check(r.returncode == 0, "%s for x86_64-w64-mingw32: %s" % (f, r.stderr.strip()[:2000]))
    return len(files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "driver.c", tmp / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(src), "-o", str(exe)], check=True, timeout=120)
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    lines = out.stdout.splitlines()
    bad = [l for l in lines if l.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d" % out.returncode]))
    # (37 checks and the driver's last line now: the pipes' framing is the Rust builder link's, game/crates/longshot-game's
    # builder_link/slots.rs and its unit tests, and the .nup handle's text the builder's (sandbox_windows.rs handle_text),
    # no longer this driver's C)
    if len(lines) < 20:   # (the paths' form is the builder's, build_core::sandbox_windows path_norm's unit test)
        raise SystemExit("FAIL: only %d checks ran" % len(lines))
    test_source()
    syntax = test_mingw()
    print("PASS: %d checks of the Windows sandbox's start decision, path form, note and handles' text; "
          "the sources' order and limits (the plan's rules: build-core's tests)%s" %
          (len(lines) - 1, "; %d Windows files syntax-checked" % syntax if syntax else ""))


if __name__ == "__main__":
    main()

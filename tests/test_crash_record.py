"""The crash record, game-free: the game's half (host/hos_crash_record.c, the real file) in a tiny child the builder's
own code starts with a crash block, waits for and reads from outside (builder/crates/crash/examples/record_child.rs:
build_core::crash_block, crash::record), and the source rules that keep every exit of the game classified.

Linux: the child crashes for real (a fault, a fatal error, a kill) and the record is checked. Windows' half (the events,
the context copied, dbghelp's walk and the minidump) is the builder's crash_block and sandbox_windows::dump, run only in
a real game run.
"""
import argparse
import ast
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}", "--cargo", "{cargo}"]
ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    assert text.count(marker) == 1, marker
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


LOCK_FREE_FORBIDDEN = (
    "std::mutex", "std::lock_guard", "std::unique_lock", "std::shared_lock", "std::recursive_mutex",
    "std::condition_variable", "EnterCriticalSection", "AcquireSRWLock", "WaitOnAddress",
    "new ", "malloc(", "calloc(", "realloc(", "free(", "std::string", "std::vector", "winrt::",
    "hos_log(", "logf(", "printf(", "snprintf(", "fopen(",
)


def assert_lock_free(name, text):
    for gone in LOCK_FREE_FORBIDDEN:
        assert gone not in text, "%s must stay lock-free: found %r" % (name, gone)


def assert_relaxed_loads(text, names):
    for name in names:
        assert "%s.load(std::memory_order_relaxed)" % name in text, name


def assert_relaxed_stores(text, names):
    for name in names:
        assert re.search(r"%s\.store\([^;]*std::memory_order_relaxed" % name, text, re.S), name


def crash_snapshot_contract(launcher, veh):
    # (both crash paths read only atomic snapshots, with no locks, allocation or logging)
    uwp_header = (ROOT / "host/uwp/uwp_platform.h").read_text(encoding="utf-8")
    assert "uint64_t used_mb, limit_mb, own_mb;" in uwp_header
    assert "int32_t level, making, waiting;" in uwp_header
    assert "void (*memory_snapshot)(LongshotUwpMemorySnapshot *out);" in uwp_header
    assert "const lx::CrashMemorySnapshot snap = lx::platform_crash_memory();" in veh
    assert "snap.making, snap.waiting" in veh
    assert "using RendererMemorySnapshot = void (*)(uint64_t*, uint64_t*, int32_t*, int32_t*, int32_t*);" in launcher
    assert "std::atomic<RendererMemorySnapshot> g_renderer_snapshot{nullptr};" in launcher
    refresh = block(launcher, "void refresh_crash_memory(")
    assert "g_renderer_snapshot.load(std::memory_order_relaxed)" in refresh
    assert "snapshot(nullptr, &limit, &level, &making, &waiting)" in refresh
    assert "lx::platform_crash_memory_update(used_mb, limit, own_mb, level, making, waiting)" in refresh
    watch = block(launcher, "void watch_code(")
    assert 'proc_address(r, "longshot_d3d12_memory_snapshot")' in watch
    assert "g_renderer_snapshot.store(snap, std::memory_order_relaxed)" in watch

    platform = (ROOT / "xbox/app/platform.cpp").read_text(encoding="utf-8")
    assert "std::atomic<uint64_t> g_crash_used_mb{0}, g_crash_limit_mb{0}, g_crash_own_mb{0};" in platform
    assert "std::atomic<int32_t> g_crash_level{0}, g_crash_making{0}, g_crash_waiting{0};" in platform
    platform_snap = block(platform, "void crash_memory_snapshot(")
    assert_lock_free("crash_memory_snapshot", platform_snap)
    assert_relaxed_loads(platform_snap, ("g_crash_used_mb", "g_crash_limit_mb", "g_crash_own_mb",
                                         "g_crash_level", "g_crash_making", "g_crash_waiting"))
    platform_update = block(platform, "void platform_crash_memory_update(")
    assert_lock_free("platform_crash_memory_update", platform_update)
    assert_relaxed_stores(platform_update, ("g_crash_used_mb", "g_crash_limit_mb", "g_crash_own_mb",
                                            "g_crash_level", "g_crash_making", "g_crash_waiting"))
    assert "g_table.memory_snapshot = crash_memory_snapshot;" in platform
    platform_get = block(platform, "CrashMemorySnapshot platform_crash_memory()")
    assert_lock_free("platform_crash_memory", platform_get)
    assert "crash_memory_snapshot(&out);" in platform_get and "return out;" in platform_get

    texture = (ROOT / "gpu/d3d12/d3d_texture.cpp").read_text(encoding="utf-8")
    assert "std::atomic<uint64_t> crash_used_mb{0}, crash_limit_mb{0};" in texture
    assert "std::atomic<int32_t> crash_level{0}, crash_making{0}, crash_waiting{0};" in texture
    names = ("crash_used_mb", "crash_limit_mb", "crash_level", "crash_making", "crash_waiting")
    renderer_snap = block(texture, "void longshot_d3d12_memory_snapshot(")
    assert_lock_free("longshot_d3d12_memory_snapshot", renderer_snap)
    assert_relaxed_loads(renderer_snap, names)
    assert_relaxed_stores(block(texture, "int hard_limit_level("), names)


def source_contract():
    # (the launcher's crash line in its fixed buffer: the longest module name and every numeric field at its largest value)
    launcher = (ROOT / "xbox/app/launcher.cpp").read_text(encoding="utf-8")
    veh = block(launcher, "LONG CALLBACK launcher_crash_veh(")
    line_size = int(re.search(r"char\s+line\[(\d+)\];", veh).group(1))
    mod_size = int(re.search(r"char\s+mod\[(\d+)\]", veh).group(1))
    call = re.search(r"snprintf\(line,\s*sizeof line,\s*((?:\"(?:\\.|[^\"\\])*\"\s*)+),", veh, re.S)
    assert call, "launcher_crash_veh does not format its line with snprintf(line, sizeof line, ...)"
    literals = re.findall(r'"(?:\\.|[^"\\])*"', call.group(1))
    fmt = "".join(ast.literal_eval(s) for s in literals)
    assert fmt == (
        "%02u:%02u:%02u  CRASH: exception 0x%08lx (%s 0x%llx) at %s+0x%zx (tid %lu, rip 0x%llx rsp 0x%llx) "
        "mem %llu/%llu MB level %d, %d making, %d waiting\r\n"
    ), fmt
    max_args = [
        "23", "59", "59", "f" * 8, "write", "f" * 16, "x" * (mod_size - 1), "f" * 16,
        str(2**32 - 1), "f" * 16, "f" * 16, str(2**64 - 1), str(2**64 - 1),
        str(-(2**31)), str(-(2**31)), str(-(2**31)),
    ]
    it = iter(max_args)
    rendered = re.sub(r"%[0-9]*[a-zA-Z]+", lambda _: next(it), fmt)
    assert len(rendered) <= line_size - 1, "launcher crash line is %d bytes, buffer is %d" % (len(rendered), line_size)
    glue = (ROOT / "host/mkw_glue.c").read_text(encoding="utf-8")
    threads = (ROOT / "host/hos_thread.c").read_text(encoding="utf-8")
    report = block(glue, "static LONG WINAPI report_crash(")
    assert report.index("record_exception(info);") < report.index("GetModuleHandleExA(")
    assert 'if (code == 0xC0000374 || code == 0xC0000409) report_crash(info);' in glue
    assert 'SetUnhandledExceptionFilter(report_crash);' in glue
    assert 'AddVectoredExceptionHandler(1, commit_on_touch);' in glue
    for line in ('CRASH: exception %#lx (%s %#llx, guest %#llx) at %s+%#llx',
                 'CRASH: host backtrace:', 'CRASH: thread %s, sp %#llx',
                 'CRASH: guest backtrace: lr %#llx',
                 'CRASH: [x%d+%#05x] %016llx %016llx %016llx %016llx'):
        assert line in report, line
    host_line = ('CRASH: exception %#lx (%s %#llx, guest %#llx) at %s+%#llx mem %llu/%llu MB level %d, '
                 '%d making, %d waiting')
    assert host_line in report, "host crash line must include memory level and making/waiting fields"
    assert 'LongshotUwpMemorySnapshot snap = {0, 0, 0, 0, 0, 0};' in report
    assert 'if (have_snap) hos_uwp->memory_snapshot(&snap);' in report
    assert '(int)snap.making, (int)snap.waiting' in report, "host crash line must pass making/waiting counts"
    fatal = block(threads, "void hos_fatal(")
    assert fatal.index("hos_crash_record_fatal(") < fatal.index("vsnprintf(")
    assert "hos_log_flush();" in report and "log_flush();" in fatal
    # (the failing thread's half: numbers into the block and the wait, nothing that opens, formats or allocates)
    record = (ROOT / "host/hos_crash_record.c").read_text(encoding="utf-8")
    writer = block(record, "int hos_crash_record_write(")
    for gone in ("hos_log(", "printf(", "malloc(", "fopen(", "open(", "process_vm_readv"):
        assert gone not in writer, gone
    assert "process_vm_readv" not in record, "the game reads no memory of its own with it: the seccomp filter refuses it"
    crash_snapshot_contract(launcher, veh)

    renderer = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    replay = block(renderer, "[[noreturn]] void replay_fatal(const char* why) {")   # (the definition, not its declaration)
    assert replay.index('logf("vk: FATAL:') < replay.index("std::_Exit(3)")
    assert 'strstr(buf, "VK_ERROR_DEVICE_LOST") ? HOS_CRASH_REASON_DEVICE_LOST' in threads
    logger = block(threads, "static void hos_vlog(")
    assert logger.index("hos_crash_record_fatal(") < logger.index("snprintf(line,")
    assert "redact" not in logger, "the game logs raw: the builder redacts each line (build_core::game_log)"
    for marker in ("void hos_log(", "void hos_log_at("):
        wrapper = block(threads, marker)
        assert "hos_vlog(" in wrapper and "hos_crash_record_fatal(" not in wrapper
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    # (every start maps the builder's block, else records nothing: the game opens no log or record of its own)
    assert "hos_crash_record_start(LONGSHOT_VERSION);" in main
    assert "LONGSHOT_LOG_PATH" not in main and "hos_crash_record_log_notes" not in main
    assert 'freopen(path, "w", stderr)' not in main and "longshot_log.txt\", 17" not in main
    banner = main[main.index('    hos_log("longshot %s", LONGSHOT_VERSION);'):main.index("    void hos_control_start(const char *version);")]
    assert re.findall(r'hos_log\("([^"]+)"', banner)[:2] == ["longshot %s", "run_id: %s"]
    assert banner.index('hos_log("run_id: %s",') < banner.index("hos_game_layout_log();")
    assert main.index("hos_crash_record_start(LONGSHOT_VERSION);") < main.index('    hos_log("longshot %s", LONGSHOT_VERSION);')
    linux_main = main[main.rindex("int main(int argc, char **argv) {"):]
    assert linux_main.index("hos_game_layout();") < linux_main.index("hos_display_init();")
    assert "hos_crash_clean_end();" in block(main, "static DWORD WINAPI game_thread(")
    relaunch = (ROOT / "host/hos_close.c").read_text(encoding="utf-8")
    finish = block(relaunch, "void hos_close_finish(")
    assert finish.count("hos_crash_clean_end();") == 1
    assert finish.index("hos_log_flush();") < finish.index("hos_crash_clean_end();")
    stop = (ROOT / "host/windows_stop.c").read_text(encoding="utf-8")
    worker = block(stop, "static DWORD WINAPI stop_worker(")
    assert worker.index("hos_close_finish();") < worker.index("TerminateProcess(GetCurrentProcess(), 0);")
    monitor = block(stop, "static DWORD WINAPI stop_messages(")
    assert "hos_close_finish(" not in monitor and "hos_crash_clean_end(" not in monitor

    # An exhaustive inventory: a new process exit must be classified, not silently
    # start generating unclean records. Declarations and comments are not calls.
    expected = {
        "control.c": ["ExitProcess(0);"],
        "display.c": ["ExitProcess(1);", "ExitProcess(1);"],  # a window that failed to start; the renderer did not start (#2102)
        # the game thread's end (the builder starts the confined game itself: no first process hands over)
        "hos_main.c": ["ExitProcess(result);"],
        # the game's own quit (hos_quit: the test mode's end), from its thread or from here, and the window closed (a
        # restart through the builder too: game_restart_via_builder, then a normal exit)
        "hos_close.c": ["ExitProcess((UINT)quit_code);", "ExitProcess((UINT)code);", "ExitProcess(0);"],
        "hos_svc.c": ["ExitProcess(0);"],
        "hos_thread.c": ["ExitProcess(3);"],  # fatal: record, not a clean end
        "posix/display_sdl.c": ["ExitProcess(1);", "ExitProcess(1);", "ExitProcess(1);"],  # the renderer did not start (#2102); no window
        "windows_stop.c": ["TerminateProcess(GetCurrentProcess(), 0);",
                           "TerminateProcess(GetCurrentProcess(), STOP_TIMEOUT_EXIT);"],
        "posix/win32_posix.c": ["_exit((int)code);", "ExitProcess(code);"],  # platform implementations
        # the confined game that cannot read what it needs ends before the log: SBXW_NEED_EXIT
        "sandbox_windows.c": ["TerminateProcess(GetCurrentProcess(), SBXW_NEED_EXIT);"],
    }
    observed = {}
    for path in list((ROOT / "host").rglob("*.c")) + list((ROOT / "game").rglob("*.c")):   # (game/: none expected)
        rel = (path.relative_to(ROOT / "host") if path.is_relative_to(ROOT / "host") else path.relative_to(ROOT)).as_posix()
        text = path.read_text(encoding="utf-8")
        text = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)
        calls = []
        for match in re.finditer(r"\b(?:ExitProcess|TerminateProcess|_exit|_Exit)\s*\([^;{}\n]*\);", text):
            prefix = text[text.rfind("\n", 0, match.start()) + 1:match.start()]
            if re.search(r"\bvoid\s*$", prefix):
                continue
            calls.append(match.group())
            exempt = rel == "hos_thread.c" or rel == "posix/win32_posix.c" or (
                rel == "windows_stop.c" and match.group() == "TerminateProcess(GetCurrentProcess(), STOP_TIMEOUT_EXIT);") or (
                match.group() in ("TerminateProcess(GetCurrentProcess(), SBXW_PROBE_EXIT);",
                                  "TerminateProcess(GetCurrentProcess(), SBXW_NEED_EXIT);")) or (
                match.group().startswith("TerminateProcess(") and not match.group().startswith("TerminateProcess(GetCurrentProcess(),"))
            if not exempt:
                clean = "hos_close_finish();" if rel in ("control.c", "hos_close.c", "windows_stop.c") else "hos_crash_clean_end();"
                assert clean in text[max(0, match.start() - 180):match.start()], rel
        if calls:
            observed[rel] = calls
    assert observed == expected, (observed, expected)
    assert not (ROOT / "host/hos_update.c").exists(), "the removed in-game updater must not return"
    # no start is refused with a code of its own: the builder makes and tries the profile's folders before it starts the
    # game (build_driver::play::prepare_profile), and an unusable save folder is a plain fatal error of the game's
    main_src = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    for gone in ("refuse_start", "HOS_EXIT_REFUSED", "start refused:"):
        assert gone not in main_src, f"{gone} must not return: exit 3 and its line are the crash crate's no more"
    assert re.search(r"if \(!hos_save_dir_choose\(\)\) \{\n\s+hos_log\(\"fatal: the save folder can't be used", main_src), \
        "an unusable save folder is a plain fatal error"
    facts = (ROOT / "builder/crates/crash/src/facts.rs").read_text(encoding="utf-8")
    assert "start refused" not in facts and "REFUSED" not in facts and "REBUILD" not in facts, \
        "the builder's crash crate has no exit code of its own to key on: a normal exit is no crash"
    print("PASS: every remaining host and game process exit classified; normal exits mark, fatal exits do not")
    return glue, threads, main


def build(cc, cargo, temp):
    exe = temp / "child"
    subprocess.run([cc, "-std=gnu11", "-O1", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                    str(ROOT / "tests/crash_record_test.c"), str(ROOT / "host/hos_report_run.c"), "-o", str(exe)],
                   check=True, timeout=120)
    subprocess.run([cargo, "build", "-q", "-p", "crash", "--example", "record_child"], cwd=ROOT / "builder", check=True,
                   timeout=1800)
    # (where cargo put it: CARGO_TARGET_DIR, relative to the folder cargo ran in, else the workspace's target/)
    target = ROOT / "builder" / os.environ["CARGO_TARGET_DIR"] if os.environ.get("CARGO_TARGET_DIR") else ROOT / "target"
    return exe, target / "debug" / "examples" / "record_child"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("gcc") or "clang")
    parser.add_argument("--cargo", default="cargo")
    args = parser.parse_args()
    source_contract()
    if os.name == "nt":
        print("PASS: the sources; the child runs on Linux only (Windows' half is the builder's, in a real game run)")
        return
    with tempfile.TemporaryDirectory(prefix="longshot-crash-record-") as tmp:
        temp = Path(tmp)
        child, example = build(args.cc, args.cargo, temp)
        env = os.environ.copy()
        env.update(USER="private-user")

        def run(mode, *extra):
            game = temp / (mode + "-" + "-".join(extra))
            (game / "logs").mkdir(parents=True)
            r = subprocess.run([str(example), str(child), mode, str(game), *extra], env=env, capture_output=True, text=True,
                               timeout=60)
            assert r.returncode == 0, (mode, r.stderr)
            head, _, record = r.stdout.partition("record: ")
            values = {}
            for line in record.splitlines()[2:]:
                assert re.fullmatch(r"[a-z_]+: [^\r\n]*", line), (mode, line)
                key, value = line.split(": ", 1)
                values.setdefault(key, []).append(value)
            run_id = re.search(r"run_id: ([0-9a-f]{32})", r.stderr)
            return head, record, values, r.stderr, run_id.group(1) if run_id else None

        def one(values, key):
            assert len(values[key]) == 1, (key, values[key])
            return values[key][0]

        for mode in ("return", "clean-code"):
            head, record, _, _, _ = run(mode)
            assert not record and "shown: no" in head, (mode, head, record)
        print("PASS: a return and a clean end with an exit code leave no record")

        head, record, values, stderr, run_id = run("killed")
        assert "exit: signal" in head and "shown: yes" in head
        assert record.splitlines()[1] == "Longshot unclean record 1" and one(values, "run_id") == run_id
        assert one(values, "version") == "fixture-v1-g1234" and one(values, "crash_handler") == "not observed"
        head, record, values, _, _ = run("quit")
        assert "shown: no" in head and one(values, "quit_asked") == "yes", "a kill after a quit is no crash"
        print("PASS: a kill is an unclean end, a kill after a quit says nothing")

        for mode in ("segv", "fatal"):
            for copy in ((), ("copy",)):
                head, record, values, stderr, run_id = run(mode, *copy)
                assert record.splitlines()[1] == "Longshot crash record 1", (mode, record)
                assert "shown: yes" in head
                assert one(values, "run_id") == run_id and one(values, "version") == "fixture-v1-g1234"
                assert one(values, "thread") == "fixture-thread"
                assert re.fullmatch(r"child\+0x[0-9a-f]+", one(values, "module_offset")), values["module_offset"]
                assert one(values, "stack_source").startswith("the game's own copy" if copy else "read by the builder")
                assert len(values["host_backtrace"]) >= 2, (mode, copy, values["host_backtrace"])
                assert "x0=0x1000" in values["guest_register"] and "x31=0x80" in values["guest_register"][31]
                assert values["guest_backtrace"][:2] == ["0x80005678", "0x80001234"], values["guest_backtrace"]
                assert one(values, "record_complete") == "yes"
                if mode == "segv":
                    assert "exit: signal" in head and one(values, "signal") == "11" and one(values, "signal_code") == "1"
                    assert one(values, "reason") == "fatal signal" and one(values, "fault_address_class") == "other"
                    assert "CRASH: went on after the builder's read" in stderr, "the game goes on once read"
                else:
                    assert "exit: 3" in head and one(values, "reason") == "hos_fatal"
                    assert "FATAL: went on (1 0)" in stderr, "the first fault wins; the second waits and writes nothing"
        print("PASS: a real fault and a fatal error, read by the builder and from the game's own copies")

        _, record, values, _, _ = run("bad-pointers")
        assert one(values, "thread") == "unknown" and "guest_register" not in values, record
        _, record, values, _, _ = run("private")
        assert one(values, "thread") == "redacted"
        for secret in ("private-user", os.environ.get("HOME", "/home/")):
            assert secret not in record, (secret, record)
        print("PASS: bad pointers copied as nothing, never a second fault; a private label left out whole")


if __name__ == "__main__":
    main()

"""The Insert menu's Bug report: the game's part, and what ties it to the builder, which writes the report.

gpu/vk/vk_bug_report.cpp is compiled alone with a driver that stands in for the renderer (the picture written on a thread, as
vk_replay.cpp's shot_ask does) and for the builder (MkwVkHost.builder_bug_report). Checked:

- the game sends only what it alone knows: its version, the GPU and its driver, the settings changed, and the picture's
  bytes (written into its own temp folder, then removed); without a frame it sends none; a picture that comes after the
  report went without it is removed; one report at a time; the builder's refusal, or no builder, is what the menu shows;
- the wiring: the Gameplay tab's row and its help, the press, the picture asked of shot_ask (its own image, copied from the
  game's frame without the menu), the host's map line the builder takes the place from, the switches the builder lists by
  the names longshot_env.txt takes, the issue form's fields the builder's link fills (build_driver::bug_report, whose own
  tests assemble a report from a canned request).

python -I -B tests/test_bug_report.py [--cxx g++]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import setting  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import renderer_text   # noqa: E402

DRIVER = r'''#include "vk_bug_report.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
using namespace mkwvk::bug_report;
static int fails;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)
static void say(const char* line) { std::printf("LOG %s\n", line); }
static std::thread painter;
static std::string asked_path;
static bool ask(const char* path, uint64_t ticket) {   // (vk_replay.cpp's part: the PNG of a later present, on a thread)
    asked_path = path;
    painter = std::thread([p = std::string(path), ticket] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (FILE* f = std::fopen(p.c_str(), "wb")) std::fputs("\x89PNG\r\n\x1a\nstand-in", f), std::fclose(f);
        picture_written(ticket, true);
    });
    return true;
}
static std::string late_path;
static uint64_t late_ticket;
static bool ask_late(const char* path, uint64_t ticket) { late_path = path, late_ticket = ticket; return true; }
static std::string sent_version, sent_gpu, sent_options, sent_picture;
static int answer = 1;
static int send(const char* version, const char* gpu, const char* options, const void* picture, size_t size, char* dir, size_t cap) {
    sent_version = version, sent_gpu = gpu, sent_options = options;
    sent_picture = picture ? std::string((const char*)picture, size) : std::string();
    std::snprintf(dir, cap, "%s", answer == 1 ? "bug-reports/2026-11-29_22-41-05" : "the folder could not be made");
    return answer;
}
static std::atomic<bool> held{true};
static bool ask_held(const char*, uint64_t) {   // (no frame comes: the report goes without a picture)
    while (held.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return false;
}
static bool gone(const std::string& p) { FILE* f = std::fopen(p.c_str(), "rb"); if (f) std::fclose(f); return !f; }

int main() {
    Inputs in;
    in.version = "v3.1.0";
    in.gpu = "NVIDIA GeForce RTX 4090, NVIDIA 580.95.05";
    in.options = "Upscaler: NVIDIA DLSS (default: Game's)\n";
    in.log = say;
    in.send = send;
    in.picture_wait_ms = 30000;   // (a picture ends the wait as soon as it is written)
    in.ask_picture = ask;
    CHECK(write(in) == "bug-reports/2026-11-29_22-41-05");
    if (painter.joinable()) painter.join();
    CHECK(sent_version == "v3.1.0" && sent_gpu == in.gpu && sent_options == in.options);
    CHECK(sent_picture == std::string("\x89PNG\r\n\x1a\nstand-in"));
    CHECK(gone(asked_path));   // (the picture's file removed once its bytes went)
    CHECK(asked_path.find("longshot-bug-report-") != std::string::npos);

    in.picture_wait_ms = 300;
    in.ask_picture = ask_late;
    CHECK(!write(in).empty() && sent_picture.empty());   // (no frame in time: sent without a picture)
    if (FILE* f = std::fopen(late_path.c_str(), "wb")) std::fputs("late", f), std::fclose(f);
    picture_written(late_ticket, true);
    CHECK(gone(late_path));   // (and the late one removed)

    answer = 0;
    in.ask_picture = nullptr;
    CHECK(write(in).empty());
    answer = 1;
    in.send = nullptr;   // (no builder: the menu says why)
    CHECK(write(in).empty());

    in.send = send;
    in.ask_picture = ask_held;
    CHECK(start(in));
    CHECK(state() == kSaving);
    CHECK(!start(in));   // (one at a time)
    held = false;
    for (int i = 0; i < 3000 && state() == kSaving; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(state() == kSaved && shown() == "bug-reports/2026-11-29_22-41-05");
    answer = 0;
    CHECK(start(in));
    for (int i = 0; i < 3000 && state() == kSaving; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(state() == kFailed && shown() == "the folder could not be made");
    std::printf("SYSTEM %s\n", system_text().c_str());
    return fails ? 1 : 0;
}
'''


def check(ok, why):
    if not ok:
        raise SystemExit("bug report: " + why)


def wiring():
    menu = renderer_text()
    # (#2434 f: the row is system/gameplay's declaration, Restart and Quit after it; its press is bug_report.cpp's)
    row = setting("bug_report")
    check(row is not None and row.get("type") == "button" and row.get("verb") == "Save", "no Bug report button that says Save")
    for word in ("report.txt", "logs", "picture", "user name", "No saves", "nothing is sent"):
        check(word in row.get("help", ""), "the row's help does not say " + word)
    after = [setting(k) for k in ("restart", "quit")]
    check(all(d and d["place"].get("after") == "bug_report" for d in after) and
          after[0]["place"]["order"] < after[1]["place"]["order"], "the row is not the one before Restart")
    module = (ROOT / "gpu" / "vk" / "settings" / "bug_report.cpp").read_text(encoding="utf-8")
    check('RENDERER_ACTION(bug_report, "bug_report", false) { bug_report_save(); }' in module,
          "a press of the row (the game's typed press, by key) does not save the report")
    save = menu[menu.index("void bug_report_save() {"):]
    save = save[:save.index("\n}\n")]
    # (the changed settings are the game's, every mod's: longshot-game menu.rs changed_text, whose test
    # the_bug_report_lists_the_changed_settings_and_no_device_names runs it)
    for call in ("device_report_text()", "host->game_settings_changed(changed, sizeof changed);",
                 "in.send = host->builder_bug_report;", "bug_report::start("):
        check(call in save, "bug_report_save does not call " + call)
    check("fill_here" not in save and "game_dir" not in save, "the game gathers what the builder does (this PC, the logs)")
    picture = menu[menu.index("bool bug_report_picture(const char* path, uint64_t ticket) {"):]
    picture = picture[:picture.index("\n}\n")]
    check("in.ask_picture = bug_report_picture;" in save and "shot_ask_next(path," in picture and
          "bug_report::picture_written(" in picture, "the report's picture is not asked of shot_ask_next")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    nxt = replay[replay.index("int shot_ask_next("):]
    check("return shot_ask(path, -1, done, ctx);" in nxt[:nxt.index("\n")], "shot_ask_next does not ask for the next present")
    record = replay[replay.index("void shot_ask_record("):]
    record = record[:record.index("\n}\n")]
    check("blit_crop(cmd, src, sw, sh, crop, ask_image," in record and "menu" not in record and "ReportShot" not in replay,
          "the picture is not copied from the game's frame into shot_ask's own image, or the menu is drawn into it")
    travel = (ROOT / "game" / "crates" / "game-core" / "src" / "travel.rs").read_text(encoding="utf-8")
    check('log::info(&format!("map: {line}"));' in travel and "m.text(layout::SEQ_CURRENT_BANC)" in travel,
          "the host does not log the map (Sequence_CurrentBanc) the report's place comes from")
    # (the switches the report lists are the names longshot_env.txt takes: the builder's env_line's prefixes)
    line_rs = (ROOT / "builder" / "crates" / "build-core" / "src" / "env_line.rs").read_text(encoding="utf-8")
    allowed = re.findall(r'"([A-Z]+_)"', re.search(r"let ours = \[([^\]]*)\]", line_rs).group(1))
    report = (ROOT / "builder" / "crates" / "build-driver" / "src" / "bug_report.rs").read_text(encoding="utf-8")
    listed = re.findall(r'"([A-Z]+_)"', re.search(r"const PREFIXES: \[&str; \d+\] = \[([^\]]*)\]", report).group(1))
    check(listed == allowed, "the report lists switches by %s, longshot_env.txt takes %s" % (listed, allowed))
    form = (ROOT / ".forgejo" / "ISSUE_TEMPLATE" / "1-game-problem.yml").read_text(encoding="utf-8")
    # (this fork's own forms, for the console: no link of the game's fills them in, and each says what must never be attached)
    for own, kept in (("1-game-problem.yml", "crash dump"), ("2-install-or-build-problem.yml", "game files")):
        text = (ROOT / ".github" / "ISSUE_TEMPLATE" / own).read_text(encoding="utf-8")
        check("Never attach game files" in text and kept in text, "GitHub's %s does not say what never to attach" % own)
    check("github.com" not in report, "the report's link goes to GitHub, whose form has other fields")
    for label in ("Longshot version", "Where in the game", "Graphics card and driver version", "CPU, RAM and operating system",
                  "Changes from the defaults", "longshot_log.txt", "Screenshots or video"):
        check("label: " + label + "\n" in form, "the issue form has no field " + label)
    # (every field the link fills is one of the form's, by the name Forgejo reads: field:<id>)
    filled = re.findall(r'&field:([a-z]+)=', report)
    check(sorted(filled) == ["gpu", "settings", "system", "version", "where"], "the link fills in %s" % filled)
    check(not re.search(r'[{}"]&(?!field:)[a-z]+=', report), "the link has a part Forgejo does not fill a field from")
    for field in filled:
        check("id: " + field + "\n" in form, "the issue form has no field id " + field)
    check('"https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new?template=.forgejo/ISSUE_TEMPLATE/1-game-problem.yml"'
          in report, "the link does not open the game problem form")
    game = (ROOT / "gpu" / "vk" / "vk_bug_report.cpp").read_text(encoding="utf-8")
    for gone in ("copy_log", "fill_here", "bug-reports", "longshot_redact", "environ"):
        check(gone not in game, "the game still does the builder's part: " + gone)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    wiring()
    windows = os.name == "nt"
    with tempfile.TemporaryDirectory(prefix="bug-report-") as tmp:
        tmp = Path(tmp)
        cpp = tmp / "driver.cpp"
        exe = tmp / ("driver.exe" if windows else "driver")
        cpp.write_text(DRIVER, encoding="utf-8")
        # (_CRT_SECURE_NO_WARNINGS: the MSVC CRT's getenv deprecation, as the game's own Windows build passes)
        subprocess.run([a.cxx, "-std=c++20", "-O1", *([] if windows else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                        "-D_CRT_SECURE_NO_WARNINGS", "-I", str(ROOT / "gpu" / "vk"), str(cpp),
                        str(ROOT / "gpu" / "vk" / "vk_bug_report.cpp"), "-o", str(exe)], check=True)
        env = dict(os.environ, TMPDIR=str(tmp), TEMP=str(tmp), TMP=str(tmp))
        out = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8", timeout=60, env=env)
        check(out.returncode == 0, "the driver failed:\n" + out.stdout + out.stderr)
        check("LOG menu: bug report written to bug-reports/2026-11-29_22-41-05, with its picture" in out.stdout,
              "the written report's line: " + out.stdout)
        check("LOG menu: bug report not written: the game was not started by Longshot" in out.stdout, "no builder's line")
        check(not list(tmp.glob("longshot-bug-report-*")), "a picture left in the temp folder")
        check(re.search(r"SYSTEM .+\(\d+ threads\)", out.stdout) is not None, "the system text: " + out.stdout)
    print("PASS: the game sends its version, GPU, settings changed and picture; the builder writes the report")


if __name__ == "__main__":
    main()

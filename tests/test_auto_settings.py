"""Compile and run the Quality preset Auto (this PC)'s choice and its measuring in play (gpu/vk/auto_settings.h; no game/GPU),
and check that the renderer reports them as facts (its capabilities and status) and makes no rule of its own: the preset row
reaches Auto, the hardware is read once the window is known, and the game's engine_rules keeps the rules.

python -I -B tests/test_auto_settings.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
import sys  # noqa: E402
sys.path.insert(0, str(ROOT / "tests"))
from menu_model_fixture import menu_sources  # noqa: E402
from area_settings import setting  # noqa: E402


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_source():
    menu = menu_sources(ROOT)   # (vk_menu.cpp and its modules, their rows as table lines, #1633)
    # (#2434 f: the row is system/graphics' declaration, Auto (this PC) its last choice)
    preset = setting("quality_preset")
    if not preset or preset.get("options", [])[-1:] != ["Auto (this PC)"] or len(preset["options"]) != 7:
        raise SystemExit("system/graphics: the Quality preset row does not end in Auto (this PC), its seventh")
    # (the renderer reports the facts, Auto's choice and this PC's fingerprint in its capabilities, what it measured in play
    # in its status; the rules are the game's: longshot-game engine_rules auto_chooses, auto_resolution_for and auto_tune,
    # held by its tests, and settings_now.rs take_facts)
    need("vk_menu.cpp", menu, ["::auto_settings::choose(hw)", "auto_fp = ::auto_settings::fingerprint(hw, props.vendorID, props.deviceID);",
                               "out->auto_fingerprint = auto_fp;", "::auto_settings::measure(auto_tuning,",
                               "out->auto_load = auto_load.load(std::memory_order_relaxed);"])
    for gone in ("hand_line(", "auto_chosen", "apply_auto", "apply_preset", "game_options_load"):
        if gone in menu:
            raise SystemExit("vk_menu.cpp: %s is back: the game makes Auto (this PC)'s rules and keeps its lines" % gone)
    need("settings/options.h", (ROOT / "gpu/vk/settings/options.h").read_text(encoding="utf-8"), ["constexpr int kAutoPreset = 6;"])
    if "constexpr int kAutoPreset" in menu:
        raise SystemExit("vk_menu.cpp defines kAutoPreset again: vk_menu.h has it")
    # (Auto never sets the Output resolution: host/hos_main.c reads it at boot, before the card is known, so a size chosen here
    # only applied at the next start, and a new install's first close of the menu asked to restart for it)
    if "output_w" in (ROOT / "gpu/vk/auto_settings.h").read_text(encoding="utf-8"):
        raise SystemExit("auto_settings.h: Auto sets the Output resolution (a new install's first menu close asks to restart)")
    if "auto_output" in menu:
        raise SystemExit("auto_output= is written again (Auto sets no Output resolution)")
    tune = body(menu, "void auto_tune_measure(double gpu_ms, double draws, double fps) {")
    # (measured only under Auto, Frame generation off: the windows gathered again when the picture changes)
    need("auto_tune_measure", tune, ["s.quality_preset != kAutoPreset || framegen_running()", "auto_tuning = {}"])
    # (the tiers' own Render resolution in auto_settings.h is the game's presets': engine_rules PRESETS' first column)
    rules = (ROOT / "game/crates/longshot-game/src/engine_rules.rs").read_text(encoding="utf-8")
    table = rules[rules.index("pub const PRESETS"):]
    tiers = [line.split("[")[1].split(",")[0] for line in table[:table.index("\n];")].splitlines()[1:6]]
    if "constexpr int kTierResolution[] = {0, %s};" % ", ".join(tiers) not in (ROOT / "gpu/vk/auto_settings.h").read_text(encoding="utf-8"):
        raise SystemExit("auto_settings.h kTierResolution is not engine_rules PRESETS' Render resolutions: %s" % tiers)
    # (a preset chosen through the game, the bridge or a mod runs the game's copy of these rules: longshot-game
    # engine_rules.rs preset_lines, whose tests check the Upscaler comes first and the Output resolution never)
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    need("vk_main.cpp", main, ["auto_profile();   // (the Quality preset Auto (this PC)", "auto_for_gpu(p, hw);",
                               "hw.mesh_native = dev.mesh_capable;", "hw.mesh_as_compute = dev.mesh_capable && !dev.mesh_shader;"])
    # (the card's mesh shaders from its feature query, before the Mesh shaders mode turns them off for this run)
    if not main.index("dev.mesh_capable = m.meshShader && m.taskShader;") < main.index(
            "if (mesh_mode_used == 2) dev.mesh_shader = false;"):
        raise SystemExit("vk_main.cpp: dev.mesh_capable must be read before the Mesh shaders mode is applied")
    need("vk_replay.cpp", (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"), ["auto_tune_measure(gpu_ms, draws, 120.0 / secs);"])
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    need("vk_api.h", api, ["#define MKWVK_WINDOW_VERSION 3", "void (*desktop_size)(void *window, int *width, int *height);"])
    host = (ROOT / "host/posix/display_sdl.c").read_text(encoding="utf-8")
    need("host/posix/display_sdl.c", host, ["refresh_mhz, desktop_size};"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="auto-settings-") as tmp:
        exe = Path(tmp) / "auto-settings"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_auto_settings.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()

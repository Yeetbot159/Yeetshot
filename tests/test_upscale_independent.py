"""Execute production scaler/init functions with authored API spies, without a game or Vulkan device.

The direct-present view's forwarding/age bookkeeping is a separate, explicitly source-based wiring check.
--scale-source can supply an original vk_framegen.cpp for the runtime negative control.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
RUN_ALL_ARGS = ["--cxx", "{cxx}"]

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

ROOT = Path(__file__).resolve().parents[1]


def block(source, marker):
    if source.count(marker) != 1:
        raise ValueError("Expected exactly one " + marker)
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--scale-source", type=Path)
    a = p.parse_args()
    source = (ROOT / "gpu/vk/vk_framegen.cpp").read_text(encoding="utf-8")
    scale_source = a.scale_source.read_text(encoding="utf-8") if a.scale_source else source
    replay = block((ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"), "void do_present(")
    # Wiring check only: resource/dispatch behavior is exercised by the real functions below.
    capture = replay.index("direct_view = texture_view(")
    age = replay.index("texture_frame(completed());")
    assert replay.index("std::lock_guard lk(replay_mu)") < capture < age
    assert capture < replay.index("tex->last_frame = texture_frame_no();") < age
    assert capture < replay.index("tex->last_value = std::max(tex->last_value, value);") < age
    assert "present_image_with_trial(src, sw, sh, crop, direct_view, source_srgb, direct_scale, trial);" in replay
    functions = (block(source, "struct ScaleState") + " scale;\n" + block(source, "struct WideSides") + ";\nstd::atomic<WideSides> wide_now;\n" +
                 block(source, "bool init_scale(") + "\n" +
                 block(source, "bool framegen_wanted(") + "\n" + block(source, "bool framegen_on(") + "\n" +
                 block(scale_source, "VkImage framegen_scale("))
    template = (ROOT / "tests/upscale_independent_test.cpp").read_text(encoding="utf-8")
    assert template.count("// PRODUCTION_FUNCTIONS") == 1
    fixture = template.replace("// PRODUCTION_FUNCTIONS", block(source, "void drop_pipe(") + "\n" + functions)
    with tempfile.TemporaryDirectory(prefix="upscale-independent-") as tmp:
        owned = Path(tmp).resolve()
        assert owned.parent == Path(tempfile.gettempdir()).resolve() and owned.name.startswith("upscale-independent-")
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-include", ENV_ON_H, "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu/vk"),
                        str(cpp), "-o", str(exe)], check=True)
        # (frame generation not allowed, with the upscale log; allowed, so the matrix's frame generation state has it on;
        # and a filter the menu changes meanwhile, at each reading or once after the first, second or third, the SDR
        # picture's and Native HDR's, the log's first line checked against the dispatch)
        # (and the first dispatch's line, for Native HDR's picture too, with each filter (Off, Catmull-Rom, Lanczos), menu
        # sides none, blurred or black, and a 2560x1440 window for a picture of its size, the same cropped, larger, smaller)
        runs = [("0", "1", None, None, None), ("0", "1", None, "1", None), ("1", None, None, None, None)]
        runs += [("1", "1", change, pq, None) for change in ("0", "1", "2", "3") for pq in (None, "1")]
        sizes = ("2560 1440 2560 1440 0", "2560 1600 2560 1440 80", "3840 2160 2560 1440 0", "1280 720 2560 1440 0")
        runs += [("0", "1", None, pq, "%d %d %s" % (f, side, size)) for f in (0, 1, 2) for side in (0, 1, 2) for size in sizes
                 for pq in ((None, "1") if size == sizes[0] else (None,))]
        for allow, log, change, pq, first in runs:
            env = os.environ.copy()
            env["RX_VK_FRAMEGEN"] = allow
            for key, value in (("RX_VK_UPSCALE_LOG", log), ("UPSCALE_FLIP", change), ("UPSCALE_PQ", pq), ("UPSCALE_FIRST", first)):
                if value is None:
                    env.pop(key, None)
                else:
                    env[key] = value
            subprocess.run([str(exe)], env=env, check=True)
    scaler = block(scale_source, "VkImage framegen_scale(")
    # (one framegen_scale for every build: no preprocessor conditional in it, as in the fixture's)
    assert not [line for line in scaler.splitlines() if line.lstrip().startswith("#")], \
        "framegen_scale: a preprocessor line in it: the fixture checks one build only"


if __name__ == "__main__":
    main()

"""The FPS counter's levels (gpu/vk/fps_stats.h, vk_fps.cpp, vk_menu.cpp's stats for longshot/stats; the row and the drawing the
system mod fps-counter's): Off, FPS, Frame time,
Graph, Breakdown and Dev on one row, an options file's old fps_counter=1 (On) read as FPS; the ring of frames, the averages, the 1% low, the graph's columns
and scale (tests/test_fps_stats.cpp); and that the renderer and the host feed them: a frame at each present, the renderer's
entries and waits timed only while the Breakdown shows, the host's sleeps of the presenting thread. No game or GPU.

python -I -B tests/test_fps_stats.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "scripts"))
from devtools import mod_manifest  # noqa: E402
from vk_host_members import host_sets, host_table  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import renderer_text   # noqa: E402
RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def setting(key):
    """`key`'s declaration in the fps-counter system mod's mod.toml (#2434), or None"""
    m = mod_manifest.read(ROOT / "game" / "mods" / "fps-counter")
    return next((s for s in m.get("settings", []) if s["id"] == key), None)


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    vk = ROOT / "gpu" / "vk"
    menu = renderer_text()
    # (#2434: the counter is the system mod fps-counter's, on longshot/stats: the rows its declarations, the renderer's
    # part the measuring a mod's read asks for)
    row = setting("fps_counter")
    need(row and row.get("type") == "choice" and row.get("place", {}).get("tab") == "debug",
         "the Debug tab has no FPS counter row")
    stats = (vk / "fps_stats.h").read_text(encoding="utf-8")
    levels = re.search(r"enum Level \{([^}]*)\}", stats).group(1).split(",")
    names = re.findall(r'"([^"]+)"', body(stats, "inline const char* level_name("))
    need(len(levels) - 1 == len(row["options"]) and row["options"] == names[:len(row["options"])],
         "the FPS counter row's choices are not fps_stats.h's levels, Off first (an options file's old 1, On, reads as FPS)")
    corner = setting("fps_counter_position")
    need(corner and len(corner.get("options", [])) == 4, "the Debug tab has no FPS counter position row (four corners)")
    counter = (ROOT / "game" / "mods" / "fps-counter" / "src" / "counter.ts").read_text(encoding="utf-8")
    need('DETAIL = [null, "fps", "frameTime", "graph", "breakdown", "dev"]' in counter,
         "the mod does not ask stats.frame for each level's detail, in fps_stats.h's order")
    texts = body(menu, "static void fps_texts(")
    for use in ("fs::kDev", "draw_stats(", "draw_stats2(", "texture_stats(", "vram_usage(", "texture_count()", "out.dev"):
        need(use in texts, "fps_texts does not write the Dev level's %s" % use)
    tick = body(menu, "void stats_tick()")
    need("fps_level_now.store(" in tick and "fps_texts(" in tick and "fps_graph(" in tick and "stats_asked.exchange(0" in tick,
         "stats_tick does not tell vk_fps.cpp the level a mod asked for, or write the lines and the graph")
    need("stats_tick();" in menu[menu.index("void renderer_tick()"):menu.index("void record_overlays(")], "renderer_tick does not run stats_tick")
    need("stats_asked.compare_exchange_weak(" in body(menu, "int fill_frame_stats("), "a mod's read does not ask for its detail")
    target = body(menu, "double fps_target_ms()")
    cap = body(menu, "int fps_cap_now()")   # (the cap in effect: the target's, and the performance summary's label)
    need("fps_stats::cap_rate(settings_now().frame_rate_cap" in cap and "HOS_FPS_MAX" in cap and "fps_cap_now()" in target
         and "vsync_row() == 1" in target,
         "the target is not the Game frame rate cap row's (HOS_FPS_MAX over it), or the display's with V-Sync On")
    need("draw_fps" not in menu, "the renderer still draws a counter of its own")

    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    present = body(replay, "void present_tagged(const nvn_tex* t, const int crop[4], uint64_t generation)")
    need("fps_presented();" in present.split("\n")[1], "present does not stamp the frame first, on the presenting thread")
    need("FpsRender" in body(replay, "void submit_q("), "the submits' replay is not timed as the renderer's")
    need("st_wait_ns +=" in body(replay, "Recording& begin_recording(") and "slot_wait_ns()" in body(
        (vk / "vk_fps.cpp").read_text(encoding="utf-8"), "void fps_presented()"), "the recording slot's wait is not a GPU wait")
    need("fps_wait(fps_stats::kPace" in body(replay, "void present_image_with_trial(VkImage src, uint32_t sw, uint32_t sh, const int crop[4], VkImageView view,\n                              bool source_srgb, bool allow_scale, OutputTrialSource trial, VkFormat framegen_format) {"), "the swapchain's acquire is not the pacing's")
    # (a present that returned only once the frame's copy, not done when it was called, was done waited for the GPU, not vsync:
    # NVIDIA on Linux; read with two fence reads, nothing waited for)
    out = body(replay, "static bool present_out(uint32_t index, std::unique_lock<decltype(dev.present_mu)>& qk, OutputTrialSource trial, bool preview_path) {")
    need("copy_was_done" in out and "waited_gpu ? fps_stats::kGpuWait : fps_stats::kPace" in out,
         "the present's wait is not split into the GPU's (the copy not done before, done after) and the pacing's")
    need("(::vkx::vkWaitForFences)(dev.device, 1, &copy, VK_TRUE, 0)" in out and out.count("vkWaitForFences") == 1,
         "present_out waits for the copy to time it (only a wait of no time, its state): the Breakdown would change the present")
    need("presenter.copy_done_at" in body(replay, "bool presenter_wait_idle(") and "presenter_wait_idle(lk)" in body(
        replay, "void present_hand_off(uint32_t index, VkFence done, uint64_t reflex_id, uint64_t antilag_id, OutputTrialFrame trial, uint64_t gate) {"), "the wait for the presenter thread is not split at the end of its wait for the copy")
    fps = (vk / "vk_fps.cpp").read_text(encoding="utf-8")
    # (off and FPS: nothing measured; the Breakdown's timers only while it shows)
    pres = body(fps, "void fps_presented()")
    need(pres.index("fs::kFrameTime") < pres.index("fps_clock()"), "fps_presented reads the clock below Frame time")
    need("fps_breakdown_on()" in body(fps, "FpsRender::FpsRender()"), "the renderer's timer runs while the Breakdown is off")
    need("fps_breakdown_on()" in (vk / "vk_fps.h").read_text(encoding="utf-8"), "FpsWait is not gated on the Breakdown")
    need("host->slept_ns" in pres, "the host's sleeps (pacing, the game's present poll) are not read")

    api = (vk / "vk_api.h").read_text(encoding="utf-8")
    ver = int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1))
    need(ver >= 15 and "slept_ns" in api, "MkwVkHost has no slept_ns (API version 15)")
    backend = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    need(not host_sets(host_table(backend), [("slept_ns", "host_slept_ns"), ("fps_timing", "host_fps_timing")]),
         "host/rx_backend.c does not give the back end its sleeps")
    need("host->fps_timing(" in pres, "the host is not told when to time its sleeps")
    threads = (ROOT / "host" / "hos_thread.c").read_text(encoding="utf-8")
    need("present_poll_next = 1;" in body(threads, "int hos_site_present_poll_sleep(")
         and "slept_since(present_poll, t0)" in body(threads, "HLE(_ZN2nn2os11SleepThread")
         and "hos_poll_slept_ns" in backend and "hos_acquire_slept_ns" in backend,
         "the guest's sleeps are not counted, the game's present poll apart")
    # (off: the host reads no clock for them)
    need("hos_fps_timing ? hos_now_ns() : 0" in body(threads, "HLE(_ZN2nn2os11SleepThread")
         and "if (hos_fps_timing)" in body((ROOT / "host" / "nn_vi.c").read_text(encoding="utf-8"), "void hos_vi_native_acquire(")
         and "hos_fps_timing ? hos_now_ns() : 0" in (ROOT / "host" / "hos_svc.c").read_text(encoding="utf-8"),
         "the host times its sleeps while the Breakdown is off")
    need("hos_acquire_slept_ns" in body((ROOT / "host" / "nn_vi.c").read_text(encoding="utf-8"), "void hos_vi_native_acquire("),
         "the window acquire's pacing sleep is not counted")

    with tempfile.TemporaryDirectory(prefix="fps-stats-") as tmp:
        exe = Path(tmp) / "fps-stats"
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "test_fps_stats.cpp"), "-o",
                        str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the FPS counter's levels, its numbers and what feeds them")


if __name__ == "__main__":
    main()

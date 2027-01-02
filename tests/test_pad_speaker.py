"""The controller speaker's output (host/pad_speaker.c): the DualSense's audio endpoint, its ring and its output report.

Compiles host/pad_speaker.c as it is around a made-up pad (tests/pad_speaker_test.c): no SDL, no controller, no sound
device and no game file. Checked: it stays shut without a wired DualSense or when switched off; the report that sends
the pad's sound to its speaker and the one that gives the jack back; the mixer's mono samples on the endpoint's first
two channels and silence on the voice coils' two; the 40 ms start, the under-run and the trim; the test tone; a pad
that changes, dies or leaves; the game closing; each route's mode and rumble from the game side; the menu's Controller
speaker page (its rows' keys, as the game declares them and the host reads them).

python -I -B tests/test_pad_speaker.py [--cc gcc]
"""
import sys
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = []
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, os.path.join(ROOT, "scripts"))   # (devtools.mod_manifest: a mod's mod.toml)
from devtools import mod_manifest  # noqa: E402
SWITCHES = [name for name in os.environ if name.startswith("HOS_PAD_SPEAKER")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pad-speaker-") as tmp:
        exe = Path(tmp) / "fixture.exe"
        cmd = [args.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
               "-I", str(ROOT / "host"), str(ROOT / "tests/pad_speaker_test.c"), "-o", str(exe), *([] if os.name == "nt" else ["-lm"])]
        if os.name != "nt":
            cmd += ["-I", str(ROOT / "host/posix"), "-pthread"]
        subprocess.run(cmd, check=True, timeout=120)
        base = {k: v for k, v in os.environ.items() if k not in SWITCHES}
        for mode, env in (("off", {"HOS_PAD_SPEAKER": "0"}),
                          ("modes", {}),
                          ("menu", {}), ("ride", {}), ("ride_other", {}), ("wrap", {}), ("reject", {}), ("bluetooth", {}), ("play", {}),
                          ("legacy", {"HOS_PAD_SPEAKER_HPF": "0", "HOS_PAD_SPEAKER_LIMITER": "0", "HOS_PAD_SPEAKER_LOW_LATENCY": "0"})):
            subprocess.run([str(exe), mode], check=True, timeout=60, env={**base, **env})
    # the mixer hands it every frame, and both ways out of the game give the jack back
    audio = (ROOT / "host/nn_audio.c").read_text(encoding="utf-8")
    loop = audio[audio.index("static DWORD WINAPI renderer_main"):]
    assert "if (speaker_on) {" in loop and "hos_pad_speaker_write(speaker_frame, FRAME);" in loop
    for rel, before in (("host/hos_close.c", 'hos_log("stop: close work done'), ("host/hos_main.c", "hos_crash_clean_end();\n    return 0;")):
        text = (ROOT / rel).read_text(encoding="utf-8")
        assert text.index("hos_pad_speaker_shutdown();") < text.index(before), rel
    assert "hos_pad_speaker_pad(dualsense," in (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
    # the menu's Controller speaker page: the speaker's own rows; the kinds of sound's rows are the controller-speaker
    # system mod's (game/mods/controller-speaker), and the host knows no kind of sound
    speaker = (ROOT / "host/pad_speaker.c").read_text(encoding="utf-8")
    keys = ["pad_speaker_volume", "pad_speaker_sync", "pad_speaker_headphones", "pad_speaker_headphone_volume"]
    # (#2434 f: the host reads the four from the game's snapshot, the sync held to -100..150 ms as its row; the menu
    # mod's layout has the page and the Audio tab's link to it)
    for key in keys:
        assert "HOS_SETTING(%s, " % key in speaker, key
    assert "sync = sync < -100 ? -100 : sync > 150 ? 150 : sync;" in speaker
    layout = (ROOT / "game/mods/menu/src/layout.ts").read_text(encoding="utf-8")
    assert '{ link: "controller_speaker", opens: "controller_speaker", label: "Controller speaker",' in layout
    assert '{ key: "controller_speaker", label: "Controller speaker", entries: [' in layout
    assert "game_pad_route_mode(i)" in speaker and "Navi" not in speaker and "ocarina_seen" not in speaker
    # (#2434: the game owns the speaker's own rows now: system/audio declares each, in the page's order, and the host
    # reads them from the game's snapshot)
    audio = mod_manifest.read(ROOT / "game/mods/audio")
    decls = {s["id"]: s for s in audio["settings"] if s["id"].startswith("pad_speaker_")}
    assert list(decls) == keys, (list(decls), keys)
    assert (decls["pad_speaker_sync"]["min"], decls["pad_speaker_sync"]["max"], decls["pad_speaker_sync"]["step"]) == (-100, 150, 10)
    assert (decls["pad_speaker_volume"]["min"], decls["pad_speaker_volume"]["max"], decls["pad_speaker_volume"]["default"]) == (0, 200, 100)
    assert decls["pad_speaker_headphones"]["default"] == 2 and decls["pad_speaker_headphone_volume"]["default"] == 80
    assert all("host" in s.get("abi", []) for s in decls.values())
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    assert "t.option = " not in replay and "opts.pad_speaker[" not in replay   # (the host reads the snapshot, #2434 f)
    # the vibration's stream carries the speaker's channels (host/rumble_renhdrum.c), both ways out of its pull
    vib = (ROOT / "host/rumble_renhdrum.c").read_text(encoding="utf-8")
    pull = vib[vib.index("static void usb_pull("):vib.index("int rh_usb_find(void *pad)")]
    assert pull.count("speaker_first(l, f, frames)") == 2, "usb_pull does not hand the speaker its channels"
    first = vib[vib.index("static void speaker_first("):vib.index("static void speaker_other(")]
    assert "hos_pad_speaker_fill(f, frames);" in first, "the first cable's channels do not reach the speaker"
    # (the other cabled pads add what the game's sounds added, keeping their own HD Haptics' taps)
    assert "f[i * 4 + ch] + mirror[" in vib[vib.index("static void speaker_other("):vib.index("static void usb_pull(")]
    # one speaker block for HD Haptics and the game's sounds: opened and given back in usb_speaker_sync alone
    assert vib.count("rh.hd_haptics_speaker_block(") == 1, "the cable's speaker is opened in more than one place"
    sync = vib[vib.index("static int usb_speaker_sync("):vib.index("static void usb_hd_set(Link *l, int on) {")]
    assert "rh.hd_haptics_speaker_block(" in sync
    # (#2822 B12: with the builder's pads, the speaker's report and the pad's sound card are still found: the effect
    # goes to the builder, which looks up the pad's device container for the game, never handing it a path)
    sdl = (ROOT / "host/hos_sdl.c").read_text(encoding="utf-8")
    endpoint = sdl[sdl.index("static int pad_endpoint(void *pad, PadVolume *volume) {"):]
    endpoint = endpoint[:endpoint.index("\n}\n")]
    assert "game_builder_pad_container(pad, " in endpoint, "the builder's DualSense: its sound card is never found"
    effect = sdl[sdl.index("int hos_sdl_pad_effect(void *pad,"):]
    assert "PAD_REMOTE(game_builder_pad_effect(pad, data, size));" in effect[:effect.index("\n}\n")], \
        "the builder's DualSense: the speaker's effects report is dropped"
    print("PASS: the controller speaker's endpoint, ring, report and shutdown")


if __name__ == "__main__":
    main()

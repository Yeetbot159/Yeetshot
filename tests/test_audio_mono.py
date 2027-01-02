"""Live final stereo mixing: safe averages, non-Mono identity, and unchanged surround.

Compile the real mixer helper, and check its live option, menu row and default.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import HOS_SETTING_C, setting  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import renderer_text   # noqa: E402


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    source = read("host/nn_audio.c")
    start = source.index("static void audio_mono(")
    function = source[start:source.index("\n}", start) + 2]
    loop = source[source.index("static DWORD WINAPI renderer_main"):]
    mix_call = re.search(r"audio_mono\(pcm, FRAME, out_channels, [^;]+;", loop).group(0)
    fixture = r"""
#include <stdint.h>
#include <assert.h>
#include <string.h>
FUNCTION
static int output_choice;
static int setting_value(const char *field, int otherwise) {
    assert(strcmp(field, "audio_output") == 0 && otherwise == 0);
    return output_choice;
}
HOS_SETTING_H
static void mix_output(int16_t *pcm, int FRAME, int out_channels) {
    MIX_CALL
}
int main(void) {
    const int16_t original[] = {32767,32767,-32768,-32768,32767,-32768,0,2000,-3000,1000,0,0};
    const int16_t expected[] = {32767,32767,-32768,-32768,0,0,1000,1000,-1000,-1000,0,0};
    int16_t pcm[12];
    memcpy(pcm, original, sizeof pcm);
    audio_mono(pcm, 6, 2, 0);
    assert(memcmp(pcm, original, sizeof pcm) == 0);
    audio_mono(pcm, 6, 2, 1);
    assert(memcmp(pcm, expected, sizeof pcm) == 0);
    /* Turning Off on the next frame restores stereo, without a restart. */
    memcpy(pcm, original, sizeof pcm);
    audio_mono(pcm, 6, 2, 0);
    assert(memcmp(pcm, original, sizeof pcm) == 0);
    audio_mono(pcm, 2, 6, 1);
    assert(memcmp(pcm, original, sizeof pcm) == 0);
    audio_mono(pcm, 0, 2, 1);
    assert(memcmp(pcm, original, sizeof pcm) == 0);
    /* The renderer's actual option expression: Auto never means Mono, even on stereo. */
    const int choices[] = {0, 1, 2, 3, 1, 3, 0};
    for (unsigned i = 0; i < sizeof choices / sizeof *choices; i++) {
        output_choice = choices[i];
        memcpy(pcm, original, sizeof pcm);
        mix_output(pcm, 6, 2);
        assert(memcmp(pcm, output_choice == 3 ? expected : original, sizeof pcm) == 0);
        memcpy(pcm, original, sizeof pcm);
        mix_output(pcm, 2, 6);
        assert(memcmp(pcm, original, sizeof pcm) == 0);
    }
}
""".replace("FUNCTION", function).replace("MIX_CALL", mix_call).replace("HOS_SETTING_H", HOS_SETTING_C)
    # (#2434: the game's settings snapshot, read at each frame: Mono and back with no restart)
    mix = loop.index("audio_mono(pcm, FRAME, out_channels, HOS_SETTING(audio_output, 0) == 3)")
    layout = setting("audio_output")
    assert layout and layout.get("options") == ["Auto", "Stereo", "5.1", "Mono"] and layout.get("default", 0) == 0, layout
    assert "host" in layout.get("abi", []) and layout.get("presetExempt") is True, layout
    assert loop.index("audio_apply_gain(pcm") < mix < loop.index("output_frame(pcm)")
    assert "t.option = " not in read("gpu/vk/vk_replay.cpp")   # (#2434 f: the host reads the game's snapshot, not the renderer)
    # (the Speaker layout row: system/audio's, on the Audio tab, its channel layout taking a restart)
    assert layout.get("label") == "Speaker layout" and layout.get("restart") is True and layout["place"]["tab"] == "audio", layout
    assert "mono_audio" not in read("gpu/vk/settings/options.h")
    assert '"Mono audio"' not in renderer_text()
    assert "HOS_OPT_MONO_AUDIO" not in read("gpu/vk/vk_api.h")
    with tempfile.TemporaryDirectory() as directory:
        c = Path(directory) / "mono.c"
        c.write_text(fixture, encoding="utf-8")
        exe = Path(directory) / ("mono.exe" if os.name == "nt" else "mono")
        subprocess.run([args.cc, "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: live mono, extremes, silence, non-Mono identity, surround unchanged, menu wiring and default")


if __name__ == "__main__":
    main()

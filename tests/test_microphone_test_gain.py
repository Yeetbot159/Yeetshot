"""Native microphone test/gain lifecycle and sample-processing checks, with fake SDL/clock.

No hardware capture, game, GPU, or installation. The test's start and stop paths are devices.rs's tests.
python -I -B tests/test_microphone_test_gain.py --cc clang --cxx clang++
"""
import argparse
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between
from area_settings import setting  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ['--cc', '{cc}', '--cxx', '{cxx}']


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='gcc')
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location('audio_fixture', ROOT/'tests/test_audio_in.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    # (#2434 f: the rows are system/audio's declarations; the live meter is the renderer's status, mic_state and
    # mic_levels, which settings-host hands the menu mod (status_json's "mic") to draw as a bar: nothing saved)
    gain, test = setting('microphone_gain'), setting('test_microphone')
    assert gain and test and gain['place']['tab'] == test['place']['tab'] == 'audio'
    assert (gain['type'], gain['min'], gain['max'], gain['step'], gain['store']) == ('slider', 0, 400, 10, 'options')
    assert test['type'] == 'button' and 'store' not in test
    devices = (ROOT/'game/crates/api/src/services/devices.rs').read_text(encoding='utf-8')
    assert 's.mic_state = self.mic_state;' in devices and 's.mic_levels = self.mic_levels.map(|l| l.clamp(0, 1000));' in devices
    host = (ROOT/'game/crates/api/src/services/settings_host.rs').read_text(encoding='utf-8')
    assert '"state": s.map_or(0, |s| s.mic_state),' in host and 's.mic_levels[1].clamp(0, 1000)' in host
    # (the test is session-only: nothing is saved, and its gain is the game's setting, read as it runs; when it runs is
    # api services/devices.rs's own test)
    assert '(self.mic_state, self.mic_levels) = host::mic_test(self.mic_testing, s.microphone_gain);' in devices

    with tempfile.TemporaryDirectory(prefix='mic-test-gain-') as folder:
        work = Path(folder)
        for name, text in (('hos.h', helper.HOS_H), ('windows.h', helper.WINDOWS_H),
                           ('hos_sdl.h', (ROOT/'host/hos_sdl.h').read_text(encoding='utf-8')),
                           ('nn_audio_in.c', (ROOT/'host/nn_audio_in.c').read_text(encoding='utf-8'))):
            (work/name).write_text(text, encoding='utf-8')
        fixture = between(helper.FIXTURE, '#include <stdarg.h>', 'int main(void) {')
        fixture += (ROOT/'tests/microphone_test_gain_test.c').read_text(encoding='utf-8')
        (work/'fixture.c').write_text(fixture, encoding='utf-8')
        exe = work/('fixture.exe' if os.name == 'nt' else 'fixture')
        subprocess.run([args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-include', helper.ENV_ON_H,
                        '-I', str(work), str(work/'fixture.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

        # Exercise the actual SDL2 ring callback/read and SDL3 read wrapper, without loading SDL.
        sdl = (ROOT/'host/hos_sdl.c').read_text(encoding='utf-8')
        mic_type = between(sdl, 'typedef struct {\n    uint32_t dev;', 'static void mic2_push(')
        adapter = r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
static int version, lock_calls, unlock_calls;
static struct { int ok; void *GetData, *LockDevice, *UnlockDevice; } rec;
static void take_lock(uint32_t dev) { (void)dev; lock_calls++; }
static void release_lock(uint32_t dev) { (void)dev; unlock_calls++; }
static int read_three(void *mic, void *dst, int count) {
    (void)mic;
    int16_t sample = 1234;
    if (count < 2) return -1;
    memcpy(dst, &sample, 2); return 2;
}
@TYPE@
@PUSH@
@LOCK@
@READ@
int main(void) {
    rec.ok = 1; rec.LockDevice = (void *)take_lock; rec.UnlockDevice = (void *)release_lock;
    uint8_t ring[8] = {}, in[12] = {0,1,2,3,4,5,6,7,8,9,10,11}, out[8] = {};
    Mic2 mic = {1, ring, sizeof ring, 0, 0}; version = 2;
    mic2_push(&mic, in, 6);
    assert(hos_sdl_mic_read(&mic, out, 4) == 4 && !memcmp(out, in, 4));
    mic2_push(&mic, in + 6, 6); // wrap; only the newest eight bytes remain
    assert(hos_sdl_mic_read(&mic, out, 8) == 8 && !memcmp(out, in + 4, 8));
    assert(lock_calls == 2 && unlock_calls == 2);
    version = 3; rec.GetData = (void *)read_three;
    int16_t sample = 0;
    assert(hos_sdl_mic_read(&mic, &sample, 2) == 2 && sample == 1234);
    assert(hos_sdl_mic_read(&mic, &sample, 1) == 0); // SDL3 read error becomes no samples
    assert(hos_sdl_mic_read(0, &sample, 2) == 0);
}
'''
        for marker, value in (('@TYPE@', mic_type), ('@PUSH@', block(sdl, 'static void mic2_push(')),
                              ('@LOCK@', block(sdl, 'static void mic2_lock(')),
                              ('@READ@', block(sdl, 'int hos_sdl_mic_read('))):
            adapter = adapter.replace(marker, value)
        (work/'adapter.c').write_text(adapter, encoding='utf-8')
        exe = work/('adapter.exe' if os.name == 'nt' else 'adapter')
        subprocess.run([args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(work/'adapter.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

    print('PASS: SDL2 ring/locking, SDL3 reads/errors, persistence')


if __name__ == '__main__':
    main()

"""Startup playback preference uses the real shared options path, never a second beside-game reader.

Compiles production audio_output_devices.c and options_path.c, with the POSIX shim on Linux; the settings file is the
one the builder's hello says (stood in for: TEST_SAID). No device is enumerated, opened or recorded. Each process starts
fresh and the only files are synthetic ini files under a temporary directory.
python -I -B tests/test_audio_output_preferences.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]

MAIN = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "options_path.h"
#include "audio_output_devices.h"
#include "game_options_stub.h"   /* (the game's lines: tests/fixtures) */
void hos_log(const char *fmt, ...) { (void)fmt; }
/* (the builder's hello, game/game.h: TEST_SAID its settings file) */
int game_builder_said(const char *key, char *out, size_t cap) {
    const char *v = !strcmp(key, "settings") ? getenv("TEST_SAID") : NULL;
    if (!v || !*v || strlen(v) >= cap) return -1;
    snprintf(out, cap, "%s", v);
    return (int)strlen(out);
}
int main(void) {
    if (!getenv("TEST_NO_PATH")) hos_options_choose();
    char id[HOS_OUTPUT_ID_CAP] = "not initialized";
    unsigned generation = 0;
    hos_audio_output_preference(id, sizeof id, &generation);
    assert(generation != 0);
    const char *expected = getenv("TEST_EXPECTED_ID");
    assert(expected && !strcmp(id, expected));
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='gcc')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='audio-output-preferences-') as temp:
        temp = Path(temp)
        game, profile, other = temp/'game', temp/'profile', temp/'other'
        for folder in [game, profile, other]:
            folder.mkdir(parents=True, exist_ok=True)
        source = temp/'main.c'
        source.write_text(MAIN, encoding='utf-8')
        executable = game/('fixture.exe' if os.name == 'nt' else 'fixture')
        command = [args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT/'host'), '-I', str(ROOT/'tests/fixtures')]
        if os.name != 'nt':
            command += ['-I', str(ROOT/'host/posix')]
        command += [str(source), str(ROOT/'host/audio_output_devices.c'), str(ROOT/'host/options_path.c')]
        if os.name == 'nt':
            command += ['-lole32', '-lwinmm']
        else:
            # Match the production POSIX layer, without making its pre-existing warnings part of the fixture contract.
            shim = temp/'posix.o'
            subprocess.run([args.cc, '-std=gnu11', '-I', str(ROOT/'host/posix'), '-c',
                            str(ROOT/'host/posix/win32_posix.c'), '-o', str(shim)], check=True)
            command += [str(shim), '-lpthread', '-ldl']
        subprocess.run(command + ['-o', str(executable)], check=True)
        (game/'image.bin').write_text('synthetic fixture marker', encoding='utf-8')
        (profile/'settings').mkdir()
        (game/'settings').mkdir()
        files = {game/'settings'/'settings.toml': '["system/audio"]\naudio_output_device_id = "from-game"\n',
                 profile/'settings'/'settings.toml': '["system/audio"]\naudio_output_device_id = "from-profile"\n',
                 other/'settings.toml': '["system/audio"]\naudio_output_device_id = "from-user"\n',
                 temp/'override.ini': 'audio_output_device_id=from-override\n'}
        for path, text in files.items():
            path.write_text(text, encoding='utf-8')
        baseline = {path: path.read_bytes() for path in files}

        def run(expected, *argv, **overrides):
            env = {k: v for k, v in os.environ.items() if k not in
                   ('HOS_OPTIONS_FILE', 'LONGSHOT_PROFILE', 'TEST_NO_PATH', 'TEST_EXPECTED_ID', 'TEST_SAID')}
            env.update(TEST_EXPECTED_ID=expected, **overrides)
            subprocess.run([str(executable), *map(str, argv)], cwd=temp, env=env, check=True, timeout=30)

        said = str(profile/'settings'/'settings.toml')
        run('from-profile', TEST_SAID=said)
        run('from-profile', '--user', other, TEST_SAID=said)   # (--user names no settings file)
        run('from-profile', TEST_SAID=said, HOS_OPTIONS_FILE=str(temp/'override.ini'))   # (a gone switch)
        run('from-profile', TEST_SAID=said, LONGSHOT_PROFILE=str(other))   # (the builder's word, not the profile's)
        run('', LONGSHOT_PROFILE=str(profile))   # (none said: none, the game works no file out)
        run('', TEST_SAID=str(temp/'missing-profile'/'settings'/'settings.toml'))
        run('', TEST_SAID=said, TEST_NO_PATH='1')
        run('from-game', TEST_SAID=str(game/'settings'/'settings.toml'))
        run('from-game', '--user', other, TEST_SAID=str(game/'settings'/'settings.toml'))
        for path, original in baseline.items():
            assert path.read_bytes() == original, 'Preference lookup must not modify settings'
        assert not (temp/'missing-profile').exists()
    print('PASS: startup output preference follows the settings file the builder said (not --user, not HOS_OPTIONS_FILE, '
          'not LONGSHOT_PROFILE alone), and missing/empty paths')


if __name__ == '__main__':
    main()

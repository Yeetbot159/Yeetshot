"""Playback selector source contracts and compiled fake-device fixtures. --source-only never invokes a compiler."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from area_settings import setting  # noqa: E402
from vk_host_members import host_table  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import renderer_text   # noqa: E402


def source_contracts():
    menu = renderer_text()
    audio = (ROOT / 'host/nn_audio.c').read_text(encoding='utf-8')
    api = (ROOT / 'gpu/vk/vk_api.h').read_text(encoding='utf-8')
    compile_lib = (ROOT / 'builder/crates/build-compile/src/lib.rs').read_text(encoding='utf-8')
    plan = (ROOT / 'builder/crates/build-compile/src/plan.rs').read_text(encoding='utf-8')
    devices = (ROOT / 'host/audio_output_devices.c').read_text(encoding='utf-8')
    # (#2434 f: the rows are system/audio's declarations, on the Audio tab, saved under their ids)
    for key in ('microphone', 'output_device', 'audio_output'):
        decl = setting(key)
        assert decl and decl['place']['tab'] == 'audio' and decl.get('store') == 'options', key
    devices_rs = (ROOT / 'game/crates/api/src/services/devices.rs').read_text(encoding='utf-8')
    # (the devices are listed as the menu opens and when the chosen one moves, never at every frame)
    assert devices_rs.count('self.refresh_outputs();') == 2, 'Device discovery must not poll on the frame path'
    # (the device's id and name lines are the game's, written from this PC's lists in the capabilities (service.rs
    # options_lines); the renderer reads the id from the game's snapshot, never writes a line)
    service = (ROOT / 'game/crates/api/src/settings/service.rs').read_text(encoding='utf-8')
    lines = service[service.index('fn options_lines('):]
    lines = lines[lines.index('Codec::Monitor | Codec::Device => {'):]
    lines = lines[:lines.index('\n        }\n')]
    assert 'device_keys(n.codec)' in lines and 'caps.output_ids(), caps.outputs()' in lines, 'the game writes the device lines'
    assert 'Codec::Device => Some(("audio_output_device_id", Some("audio_output_device_name"))),' in service
    assert 'output_forced()' in devices_rs and 's.output_device_id' in devices_rs
    assert '"audio_output_device_id"' not in menu and '"audio_output_device_name"' not in menu, 'the renderer writes no device line'
    assert '#include "options_path.h"' in devices and 'hos_options_file()' in devices
    assert 'hos_game_path_a' not in devices
    assert setting('audio_output')['options'] == ['Auto', 'Stereo', '5.1', 'Mono']
    assert 'audio_mono(pcm, FRAME, out_channels, HOS_SETTING(audio_output, 0) == 3);' in audio
    # (#2434: the game owns the Output device: system/audio declares it, its choices the host's outputs, saved as the
    # device's id and name lines; the renderer applies a change the game makes, once, when it differs)
    device = setting('output_device')
    assert device and device.get('codec') == 'device' and device.get('choicesFrom') == 'audioOutputs', device
    assert device.get('options') == ['Default'] and 'host' in device.get('abi', []), device
    store = (ROOT / 'game/crates/longshot-game/src/options_store.rs').read_text(encoding='utf-8')
    assert 'Codec::Device => Some(("audio_output_device_id", Some("audio_output_device_name"))),' in store
    assert 'if start || (output != self.output_want && !output_forced()) {' in devices_rs
    assert 'host::select_output(&self.output_want);' in devices_rs
    assert 'shader_stamp::stamp(&o.root.join("gpu/vk"))' in compile_lib and '-DLONGSHOT_SHADER_STAMP=' in plan
    assert 'DRV_QUERYFUNCTIONINSTANCEID' in devices and 'calloc(total ? total : 1' in devices
    assert 'waveOutOpen' not in devices and 'SDL_OpenAudio' not in devices
    mixer = audio[audio.index('static DWORD WINAPI renderer_main'):]
    assert mixer.index('output_route_update();') < mixer.index('render_frame(pcm, out_channels);')
    assert mixer.index('render_frame(pcm, out_channels);') < mixer.index('output_frame(pcm);')
    output_frame = audio[audio.index('static void output_frame('):audio.index('/* ---- parameter updates')]
    assert output_frame.index('const int mixed = out_channels;') < output_frame.index('output_open_default();')
    guard = output_frame.index('if (out_channels != mixed) return;')
    assert output_frame.index('output_move("Windows\' default output changed");') < guard < output_frame.index('= blocks[fill_block] + fill_frames')
    return menu


def check_host_callbacks(api, backend):
    """The callbacks in MkwVkHost's order, the two predating this feature first, and vk_host setting each to the host's"""
    def code(text):
        return re.sub(r'//[^\n]*', '', re.sub(r'/\*.*?\*/', '', text, flags=re.S))
    body = code(api.split('typedef struct MkwVkHost {', 1)[1].split('} MkwVkHost;', 1)[0])
    fields = [re.search(r'\(\*(\w+)\)', d).group(1) if '(*' in d else d.split()[-1]
              for d in body.split(';') if d.strip()]
    expected = {'take_text': 'host_take_text', 'options_path': 'hos_options_file', 'perf_info': 'hos_perf_info',
                'main_thread_times': 'host_main_thread_times', 'out_of_memory': 'host_out_of_memory',
                'perf_tracking': 'hos_perf_tracking'}
    start = fields.index('take_text')   # (later versions append their own after these)
    assert fields[start:start + len(expected)] == list(expected), 'Append monitor callbacks after out-of-memory without shifting earlier callbacks'
    for windows in (True, False):
        table = host_table(backend, windows)
        assert set(table) - {'version'} <= set(fields), 'vk_host sets a member MkwVkHost lacks'
        for field, value in expected.items():
            assert table.get(field) == value, 'Wrong host callback: ' + field
        if 'vulkan_loader_proc' in fields:
            assert table.get('vulkan_loader_proc') == ('host_vulkan_loader_proc' if windows else 'NULL')

PARSER = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "audio_output_devices.h"
#include "gpu/vk/vk_api.h"
_Static_assert(MKWVK_API_VERSION >= 26, "performance info needs a new ABI version");
_Static_assert(MKWVK_API_VERSION >= 30, "opt-in pose sampling extends the performance ABI");
_Static_assert(offsetof(MkwVkHost, options_path) == offsetof(MkwVkHost, take_text) + sizeof(((MkwVkHost *)0)->take_text),
               "keep the version-23 settings path after text input");
_Static_assert(offsetof(MkwVkHost, perf_info) == offsetof(MkwVkHost, options_path) + sizeof(((MkwVkHost *)0)->options_path),
               "performance info follows the settings path: the devices are the game's, none on MkwVkHost");
_Static_assert(offsetof(MkwVkHost, main_thread_times) == offsetof(MkwVkHost, perf_info) + sizeof(((MkwVkHost *)0)->perf_info),
               "append the main thread's times after performance info without shifting earlier callbacks");
_Static_assert(offsetof(MkwVkHost, out_of_memory) == offsetof(MkwVkHost, main_thread_times) + sizeof(((MkwVkHost *)0)->main_thread_times),
               "append the renderer's out-of-memory stop after the main thread's times without shifting earlier callbacks");
_Static_assert(offsetof(MkwVkHost, perf_tracking) == offsetof(MkwVkHost, out_of_memory) + sizeof(((MkwVkHost *)0)->out_of_memory),
               "the performance tracking follows the out-of-memory callback");
int main(void) {
    char id[HOS_OUTPUT_ID_CAP] = "old";
    assert(audio_output_copy_id(id, sizeof id, "opaque=id") && !strcmp(id, "opaque=id"));
    assert(!audio_output_copy_id(id, sizeof id, "bad\nsetting=1") && !strcmp(id, "opaque=id"));
    char big[HOS_OUTPUT_ID_CAP+1]; memset(big, 'x', sizeof big-1); big[sizeof big-1]=0;
    assert(!audio_output_copy_id(id, sizeof id, big));
    FILE *f=tmpfile(); assert(f);
    fputs("audio_output=2\nmicrophone=1\naudio_output_device_id=opaque=id\r\n",f);
    rewind(f); audio_output_read_id(f,id,sizeof id); fclose(f); assert(!strcmp(id,"opaque=id"));
    f=tmpfile(); assert(f); fputs("audio_output_device_id=",f);
    for(int i=0;i<9000;i++) fputc('x',f);
    fputs("\nmicrophone=1\n",f); rewind(f); audio_output_read_id(f,id,sizeof id); fclose(f); assert(!*id);
    f=tmpfile(); assert(f); fputs("audio_output_device_id=bad\tvalue\n",f);
    rewind(f); audio_output_read_id(f,id,sizeof id); fclose(f); assert(!*id);
    return 0;
}
'''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-only', action='store_true')
    parser.add_argument('--cc', default='clang')
    parser.add_argument('--cxx', default='clang++')
    args = parser.parse_args()
    source_contracts()
    if args.source_only:
        print('PASS: playback/menu source contracts only; native fixtures and runtime remain unverified')
        return
    with tempfile.TemporaryDirectory(prefix='output-devices-') as tmp:
        work = Path(tmp)
        def run(command):
            subprocess.run([str(x) for x in command], cwd=work, check=True)
        header = ROOT / 'host'
        src, exe = work/'parser.c', work/'parser.exe'
        src.write_text(PARSER, encoding='utf-8')
        run([args.cc,'-std=c11','-Wall','-Wextra','-Werror','-I',ROOT,'-I',header,src,'-o',exe])
        run([exe])
        if os.name=='nt':
            exe=work/'metadata.exe'
            run([args.cc,'-std=c11','-Wall','-Wextra','-Werror',ROOT/'tests/audio_output_devices_test.c','-lole32','-o',exe])
            run([exe])
    print('PASS: playback settings parser and applicable metadata fixtures')

if __name__=='__main__':
    main()

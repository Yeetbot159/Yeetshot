"""Check the microphone's input streams (host/nn_audio_in.c) as the game drives them: one device listed, streams opened on
the game's format and started (state 2), silence at their rate with the microphone off, one microphone opened for both
streams and its samples given to each, the newest kept past a stream's capacity, a microphone that stops sending or does
not open (silence, tries again after 3 s, then twice as long each time, said once), a named one by its id (of two with one
name, the one chosen), the default standing in for an unplugged one until it is back under another id, purge, stop and
close; and the menu's row keeping its choice by name. SDL, the menu and the clock are stand-ins. No GPU or game files.
python -I -B tests/test_audio_in.py [--cc gcc] [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tests'))
from area_settings import setting  # noqa: E402


HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; } Ctx;
#define HLE(sym) void imp_##sym(Ctx *c)
#define ARG(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define GP(a) ((void *)(uintptr_t)(a))
#define G64(a) (*(uint64_t *)GP(a))
#define G32(a) (*(uint32_t *)GP(a))
#define HOS_WRITTEN(p, n) ((void)0)
static inline void *hos_guest_range(uint64_t a, uint64_t n) { (void)n; return a ? GP(a) : (void *)0; }   /* (the test's addresses are host ones) */
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
'''
WINDOWS_H = r'''
#pragma once
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static inline void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static inline void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
static inline void AcquireSRWLockShared(SRWLOCK *l) { (void)l; }
static inline void ReleaseSRWLockShared(SRWLOCK *l) { (void)l; }
'''
FIXTURE = r'''
#include <stdarg.h>
#include <stdlib.h>
#include "nn_audio_in.c"

static int64_t clock_ns = 1000000000;
int64_t hos_now_ns(void) { return clock_ns; }
static int logged;
void hos_log(const char *fmt, ...) { (void)fmt; logged++; }
const char *hos_sdl_error(void) { return "no device"; }
/* SDL's microphones: "Test microphone", two "Twin" and a long name, as ids id_base.. ; the default (id 0) opens unless
   no_default */
static int listed = 1, no_default, opens, opened, closed, mic_bytes, next_sample, last_format, last_rate, last_channels;
static int expanded_list;
static uint32_t id_base = 7, last_id = 99;
#define LONG_NAME "Microphone Array (Intel\xc2\xae Smart Sound Technology for Digital Microphones)"
int hos_sdl_mic_list(uint32_t *ids, char (*names)[128], int max) {
    static const char *const all[4] = {"Test microphone", "Twin", "Twin", LONG_NAME};
    int n = 0;
    for (; n < listed && n < max && (expanded_list || n < 4); n++) {
        ids[n] = id_base + (uint32_t)n;
        if (expanded_list) {
            if (n == 23) strcpy(names[n], "Discord VAIO Output");
            else snprintf(names[n], 128, "Expanded microphone %d", n);
        } else strcpy(names[n], all[n]);
    }
    return n;
}
void *hos_sdl_mic_open(uint32_t id, int freq, int channels, uint16_t format) {
    opens++;
    if (id ? id < id_base || id >= id_base + (uint32_t)listed : no_default) return NULL;
    opened++, last_id = id, last_rate = freq, last_channels = channels, last_format = format;
    return &opened;
}
int hos_sdl_mic_available(void *mic) { return mic ? mic_bytes : 0; }
int hos_sdl_mic_read(void *mic, void *dst, int bytes) {
    (void)mic;
    if (bytes > mic_bytes) bytes = mic_bytes;
    for (int i = 0; i < bytes / 2; i++) ((int16_t *)dst)[i] = (int16_t)(next_sample++);
    mic_bytes -= bytes;
    return bytes;
}
void hos_sdl_mic_clear(void *mic) { (void)mic; mic_bytes = 0; }
void hos_sdl_mic_close(void *mic) { (void)mic; closed++; }

/* an HLE function called with its arguments in x0.. as the lifted code makes the call: the result in x0 */
static Ctx c;
static uint64_t call(void (*fn)(Ctx *), int n, ...) {
    va_list ap;
    va_start(ap, n);
    memset(&c, 0, sizeof c);
    for (int i = 0; i < n; i++) c.x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    fn(&c);
    return c.x[0];
}
#define NARGS(...) (int)(sizeof((uint64_t[]){__VA_ARGS__}) / sizeof(uint64_t))
#define CALL(fn, ...) call(fn, NARGS(__VA_ARGS__), __VA_ARGS__)
#define FAIL(n, ...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); return n; } while (0)
#define U(p) ((uint64_t)(uintptr_t)(p))
#define OPEN(s, name) CALL(imp__ZN2nn5audio15OpenInputStreamEPNS0_15InputStreamTypeEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEi, \
                           U(s), U(work), (uint64_t)sizeof work, U(name), U(format), (uint64_t)4800)
#define START(s) CALL(imp__ZN2nn5audio16StartInputStreamEPNS0_15InputStreamTypeE, U(s))
#define STATE(s) CALL(imp__ZN2nn5audio19GetInputStreamStateEPKNS0_15InputStreamTypeE, U(s))
#define FILLED(s) (int)CALL(imp__ZN2nn5audio30GetInputStreamFilledFrameCountEPKNS0_15InputStreamTypeE, U(s))
#define READ(s, buf, n) (int)CALL(imp__ZN2nn5audio15ReadInputStreamEPNS0_15InputStreamTypeEPvi, U(s), U(buf), (uint64_t)(n))
#define PURGE(s) CALL(imp__ZN2nn5audio16PurgeInputStreamEPNS0_15InputStreamTypeE, U(s))
#define MS(n) (clock_ns += (int64_t)(n) * 1000000)

int main(void) {
    int cases = 0;
    static uint8_t names[8][256], raw[256], work[0x4000];
    static uint64_t stream[0x360 / 8], other[0x360 / 8], never[0x360 / 8];
    static const uint32_t format[4] = {2, 1, 48000, 0};   /* {PcmInt16, 1 channel, 48000 Hz}: the game's */
    static int16_t buf[4800], buf2[4800];
    if (CALL(imp__ZN2nn5audio23ListVirtualInputDevicesEPNS0_15AudioDeviceNameEi, U(names), (uint64_t)8) != 1 ||
        strcmp((char *)names[0], "MainAudioIn"))
        FAIL(1, "the device list: one device");
    if (CALL(imp__ZN2nn5audio23ListVirtualInputDevicesEPNS0_15AudioDeviceNameEi, U(names), (uint64_t)0) != 0) FAIL(2, "a list of none");
    CALL(imp__ZN2nn5audio26GetTrueRawAudioInputDeviceEPNS0_15AudioDeviceNameE, U(raw));
    if (OPEN(stream, names[0]) != 0 || (stream[0] >> 32) != 0x4D494349u) FAIL(3, "the stream did not open");
    if (OPEN(other, raw) != 0 || stream[0] == other[0]) FAIL(4, "the raw stream did not open apart");
    if (STATE(stream) == 2 || FILLED(stream) != 0) FAIL(5, "an opened stream is not started, and has nothing");
    if (START(never) == 0 || STATE(never) == 2 || FILLED(never)) FAIL(6, "a stream never opened does not start");
    hos_mic_select(0, "", -1);   /* (the menu: Off) */
    if (START(stream) != 0 || STATE(stream) != 2) FAIL(7, "the started state is 2: the game's check");
    if (opens) FAIL(8, "the microphone opened while the menu has it off");
    cases += 8;

    /* off: silence at 48 kHz, at most the capacity */
    MS(10);
    if (FILLED(stream) != 480) FAIL(9, "10 ms of silence: %d frames, not 480", FILLED(stream));
    memset(buf, 0x55, sizeof buf);
    if (READ(stream, buf, 256) != 256 || buf[0] || buf[255] || FILLED(stream) != 224) FAIL(10, "silence read");
    MS(5000);
    if (FILLED(stream) != 4800) FAIL(11, "silence held to the capacity");
    START(other);
    MS(10);
    if (FILLED(other) != 480 || FILLED(stream) != 4800) FAIL(12, "the second stream: its own silence from its start");
    cases += 4;

    /* the default microphone: opened once for both streams, in their format, its samples given to each */
    PURGE(stream), PURGE(other);
    hos_mic_select(1, "", -1), mic_bytes = 1000;
    if (FILLED(stream) != 500 || FILLED(other) != 500 || opened != 1 || last_id != 0 || last_rate != 48000 ||
        last_channels != 1 || last_format != 0x8010)
        FAIL(13, "one microphone for both, 48 kHz mono S16: %d and %d frames, opened %d, id %u, %d Hz %d ch fmt %#x",
             FILLED(stream), FILLED(other), opened, last_id, last_rate, last_channels, last_format);
    if (READ(stream, buf, 256) != 256 || READ(other, buf2, 256) != 256 || buf[0] != 0 || buf[255] != 255 ||
        memcmp(buf, buf2, 512))
        FAIL(14, "both streams read the same samples");
    mic_bytes = 20000;   /* the game stopped reading: only the newest capacity's worth is kept */
    if (FILLED(stream) != 4800 || mic_bytes != 0) FAIL(15, "past the capacity: %d frames", FILLED(stream));
    if (READ(stream, buf, 10000) != 4800 || buf[0] != 5700 || buf[4799] != 10499) FAIL(16, "the newest kept: %d .. %d", buf[0], buf[4799]);
    cases += 4;

    /* it stops sending: 2 s of nothing, then silence; tried again after 3 s, then 6, 12: said once */
    MS(1000);
    if (FILLED(stream) != 0 || closed) FAIL(17, "a second of nothing is not yet a lost microphone");
    MS(1500);
    if (FILLED(stream) != 0 || closed != 1) FAIL(18, "2.5 s of nothing: closed (%d)", closed);
    MS(10);
    if (FILLED(stream) != 480) FAIL(19, "silence once it stopped sending: %d", FILLED(stream));
    no_default = 1;
    const int said = logged, tried = opens;
    MS(3000), (void)FILLED(stream);
    if (opens != tried + 1 || FILLED(stream) != 4800) FAIL(20, "a failed try after 3 s: still silence (%d)", opens - tried);
    MS(3000), (void)FILLED(stream);
    if (opens != tried + 1) FAIL(21, "the next wait is 6 s, not 3");
    MS(3000), (void)FILLED(stream);
    MS(11000), (void)FILLED(stream);
    if (opens != tried + 2) FAIL(22, "then 12 s: %d tries", opens - tried);
    MS(1000), (void)FILLED(stream);
    if (opens != tried + 3 || logged != said) FAIL(23, "then: tried again, and nothing more said (%d tries, %d lines)", opens - tried, logged - said);
    no_default = 0;
    MS(24000), (void)FILLED(stream);
    PURGE(stream), mic_bytes = 200;
    if (opened != 2 || FILLED(stream) != 100) FAIL(24, "the default back: %d opens, %d frames", opened, FILLED(stream));
    cases += 8;

    /* one that opens but never sends: closed and opened again, the waits growing, not every 5 s */
    const int quiet_from = opens;
    MS(2500), (void)FILLED(stream);   /* (it gave sound: the waits started over at 3 s) */
    MS(3000), (void)FILLED(stream);
    MS(2500), (void)FILLED(stream);
    MS(3000), (void)FILLED(stream);
    if (opens != quiet_from + 1) FAIL(25, "a quiet one: the second wait is 6 s (%d opens)", opens - quiet_from);
    MS(3000), (void)FILLED(stream);
    if (opens != quiet_from + 2) FAIL(26, "then opened again (%d)", opens - quiet_from);
    cases += 2;

    /* a named one, by the id SDL lists it under; of two with one name, the one chosen */
    hos_mic_count();
    if (strcmp(hos_mic_name(0), "Test microphone") || hos_mic_name(1)[0]) FAIL(27, "the menu's list");
    hos_mic_select(2, "Test microphone", 0);
    (void)FILLED(stream);
    if (last_id != 7) FAIL(28, "the named microphone: id %u", last_id);
    const int before = opens;
    hos_mic_select(2, "Test microphone", 0);
    (void)FILLED(stream);
    if (opens != before) FAIL(29, "the same choice again: not opened again");
    listed = 3, hos_mic_count();
    hos_mic_select(2, "Twin", 2);
    (void)FILLED(stream);
    if (last_id != 9) FAIL(30, "the second of two named alike: id %u", last_id);
    cases += 4;

    /* stalled (it stops sending): the default stands in at once, the chosen one tried again; plugged in again under another
       id, found in a list made at the retry */
    listed = 1, hos_mic_count(), hos_mic_select(2, "Test microphone", 0);
    (void)FILLED(stream);
    if (last_id != 7) FAIL(31, "the named one first (%u)", last_id);
    listed = 0, mic_bytes = 0;   /* (pulled out: the menu's list still has it, as 7) */
    MS(2500), (void)FILLED(stream);
    if (last_id != 0) FAIL(32, "the default stands in once it stops sending (id %u)", last_id);
    listed = 1, id_base = 20;   /* (plugged in again: another id; the menu's list still says 7) */
    MS(3000), (void)FILLED(stream);
    if (last_id != 20) FAIL(33, "back under its new id, found in a list made at the retry (%u)", last_id);
    hos_mic_count();
    const int reopened = opens;
    hos_mic_select(2, "Test microphone", 0);   /* (the menu, opened since: the same one, under its new id) */
    (void)FILLED(stream);
    if (opens != reopened) FAIL(41, "the menu's word of the id it has now: not opened again");
    cases += 4;

    /* pulled out and still sending zeros (SDL3 on Windows): no longer listed, so the default stands in within 5 s */
    listed = 0;
    for (int i = 0; i < 6; i++) mic_bytes = 9600, MS(1000), (void)FILLED(stream);
    if (last_id != 0) FAIL(42, "a pulled-out one sending zeros: the default stands in (%u)", last_id);
    listed = 1;
    MS(4000), (void)FILLED(stream);
    if (last_id != 20) FAIL(43, "and it is back on the next try (%u)", last_id);
    listed = 0, hos_mic_select(2, "Test microphone", -1);   /* (the menu sees it unplugged: looked for at once) */
    mic_bytes = 9600, (void)FILLED(stream);
    if (last_id != 0) FAIL(44, "the menu's word that it is unplugged: the default at once (%u)", last_id);
    cases += 3;

    /* a name past the ini's 60 bytes: the menu's kept name (cut) finds it, as does its whole name */
    listed = 4, id_base = 7, hos_mic_count();
    char kept[64] = {0};
    memcpy(kept, LONG_NAME, 60);   /* (the menu's kept name: its first 60 bytes) */
    hos_mic_select(2, kept, -1);
    MS(10), (void)FILLED(stream);
    if (last_id != 10) FAIL(45, "the long name by its first 60 bytes (%u)", last_id);
    hos_mic_select(2, LONG_NAME, 3);
    const int long_opens = opens;
    (void)FILLED(stream);
    if (opens != long_opens || last_id != 10) FAIL(46, "its whole name: the same one, not opened again");
    cases += 2;

    hos_mic_select(0, "", -1);
    const int closes = closed;
    (void)FILLED(stream);
    if (closed != closes + 1) FAIL(34, "off: closed");
    PURGE(stream);
    MS(10);
    if (FILLED(stream) != 480) FAIL(35, "off: silence from then");
    cases += 2;

    memset(buf, 0, sizeof buf);
    c.x[8] = U(buf);
    buf[4] = 77;
    imp__ZN2nn5audio24GetInputStreamStatisticsEPNS0_15InputStreamTypeEb(&c);
    if (buf[4]) FAIL(36, "the statistics: nothing lost");
    cases++;

    hos_mic_select(1, "", -1);
    (void)FILLED(stream);
    const int open_now = closed;
    CALL(imp__ZN2nn5audio15StopInputStreamEPNS0_15InputStreamTypeE, U(stream));
    if (STATE(stream) == 2 || FILLED(stream) != 0 || closed != open_now) FAIL(37, "one stopped: the other still has the microphone");
    CALL(imp__ZN2nn5audio15StopInputStreamEPNS0_15InputStreamTypeE, U(other));
    if (closed != open_now + 1) FAIL(38, "both stopped: the microphone closed");
    CALL(imp__ZN2nn5audio16CloseInputStreamEPNS0_15InputStreamTypeE, U(stream));
    if (stream[0] || READ(stream, buf, 16) != 0) FAIL(39, "closed: the handle gone");
    if (OPEN(stream, names[0]) != 0) FAIL(40, "a closed stream's slot is used again");
    cases += 4;

    /* a frame count from the game past 10 s is held to 10 s (its ring's byte offsets are ints: 0x20000001 stereo
       frames overflowed them) */
    CALL(imp__ZN2nn5audio16CloseInputStreamEPNS0_15InputStreamTypeE, U(stream));
    CALL(imp__ZN2nn5audio16CloseInputStreamEPNS0_15InputStreamTypeE, U(other));
    hos_mic_select(0, "", -1);
    static uint64_t big[0x360 / 8];
    static const uint32_t stereo[4] = {2, 2, 48000, 0};
    if (CALL(imp__ZN2nn5audio15OpenInputStreamEPNS0_15InputStreamTypeEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEi,
             U(big), U(work), (uint64_t)sizeof work, U(names[0]), U(stereo), (uint64_t)0x20000001) != 0)
        FAIL(41, "a stream of a huge frame count did not open");
    START(big);
    for (int k = 0; k < 12; k++) MS(1000), (void)FILLED(big);   /* (silence comes a second at most a poll) */
    if (FILLED(big) != 480000) FAIL(42, "a huge frame count: %d frames held, not 10 s", FILLED(big));
    cases += 2;
    /* More than sixteen recording endpoints: the real device at slot 24 must be found, including after its id changes. */
    expanded_list = 1, listed = 70;
    if (hos_mic_count() != 64 || strcmp(hos_mic_name(23), "Discord VAIO Output") ||
        strcmp(hos_mic_name(63), "Expanded microphone 63") || hos_mic_name(64)[0])
        FAIL(43, "the expanded list and its boundary");
    hos_mic_select(2, "Discord VAIO Output", 23);
    (void)FILLED(big);
    if (last_id != id_base + 23) FAIL(44, "the named microphone beyond sixteen: id %u", last_id);
    hos_mic_select(2, "Expanded microphone 63", 63);
    (void)FILLED(big);
    if (last_id != id_base + 63) FAIL(45, "the last microphone in the expanded list: id %u", last_id);
    hos_mic_select(2, "Expanded microphone 64", 64);
    (void)FILLED(big);
    if (last_id != 0) FAIL(46, "a name past the list boundary uses the default: id %u", last_id);
    hos_mic_select(2, "Discord VAIO Output", 23);
    (void)FILLED(big);
    listed = 0, MS(5100);
    (void)FILLED(big);
    if (last_id != 0) FAIL(47, "the unplugged high-index microphone uses the default: id %u", last_id);
    listed = 70, id_base += 100, MS(3100);
    (void)FILLED(big);
    if (last_id != id_base + 23) FAIL(48, "the high-index microphone reconnects under its new id: %u", last_id);
    hos_mic_select(1, "", -1);
    (void)FILLED(big);
    if (last_id != 0) FAIL(49, "Default stays independent of the expanded list: id %u", last_id);
    CALL(imp__ZN2nn5audio16CloseInputStreamEPNS0_15InputStreamTypeE, U(big));
    cases += 7;
    printf("PASS: %d input stream cases (device list, open, start, silence, a shared microphone, capacity, a lost one and its"
           " retries, a quiet one, named ones, a stand-in, stop, close)\n", cases);
    return 0;
}
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cc', default='gcc')
    p.add_argument('--cxx', default='g++')
    a = p.parse_args()
    source = (ROOT / 'host' / 'nn_audio_in.c').read_text(encoding='utf-8')
    sdl_h = (ROOT / 'host' / 'hos_sdl.h').read_text(encoding='utf-8')
    # (#2434 f: the row is system/audio's declaration; the game keeps the chosen one by its name and tells the host
    # (api services/devices.rs, whose own tests run the row's choice by name))
    mic = setting('microphone')
    check(mic is not None and mic.get('type') == 'choice' and mic.get('options', [])[:2] == ['Off', 'Default'],
          'the Insert menu has no Microphone row (Off, Default, then the microphones)')
    devices = (ROOT / 'game' / 'crates' / 'api' / 'src' / 'services' / 'devices.rs').read_text(encoding='utf-8')
    check('host::select_mic(' in devices and 'let mic = mic_key(&c_text(&s.microphone_id));' in devices,
          'the saved microphone is not read through mic_key and told to the host')
    with tempfile.TemporaryDirectory(prefix='audio-in-') as t:
        folder = Path(t)
        for name, text in (('hos.h', HOS_H), ('windows.h', WINDOWS_H), ('hos_sdl.h', sdl_h), ('nn_audio_in.c', source),
                           ('fixture.c', FIXTURE)):
            (folder / name).write_text(text, encoding='utf-8')
        exe = folder / 'fixture'
        subprocess.run([a.cc, '-std=gnu11', '-include', ENV_ON_H, '-Wall', '-Wextra', '-Werror', '-I', str(folder), str(folder / 'fixture.c'),
                        '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()

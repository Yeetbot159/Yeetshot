/* What the host gives the game: the one header of host/ (and gpu/) that the game side binds. game/crates/host-sys/src/
   ffi.rs is made from it (game/tools/ffi-gen: cargo run -p ffi-gen; docs/dev/reference/ffi.md), so every function and
   global the game's Rust calls is declared here, below the "ffi-gen" line, once, with its doc comment; the host's C
   that defines one includes this header, so the compiler holds the definition to it. The other side of the line is
   game/game.h, what the game gives the host (generated from the Rust). tests/test_game_boundary.py checks the includes:
   game/ reaches nothing else of host/ or gpu/, and host/ and gpu/ reach the game only through game/game.h.
   game/README.md says what belongs on which side.  The headers it re-exports, each the host's own: -
   the game folder's paths (hos_paths.h: first, as it brings windows.h on Windows and host/posix's on Linux); - guest
   memory and Ctx, the guest window, logging, the clock, the host's allocations and its chains (hos.h); - calling the
   game's own functions (game_call.h: game_call, game_call_more); - the RomFS and its file readers (romfs.h), the
   resource size tables (restbl.h); - the settings file's path (options_path.h); - the switches' one rule (env_on:
   gpu/vk/compat/longshot_env.h); - the widescreen picture's size (hos_wide_size.h), the sun shadows' size
   (shadow_res.h); - the input recording's clock and its menu choices (input_movie.h), the control bridge's watches
   (control.h); - the walks hot reload makes of the mods' folders (mod_watch.h: mod_watch_hash, mod_watch_file_sig).
   The hook sites' flags and slots and the frame's phases (game/phases.h) are the game's own (game/crates/game-sites); the replace
   sites' callee is the host's thread-local, which the lifted code writes (host/game_call.c). */
#ifndef LONGSHOT_GAME_HOST_H
#define LONGSHOT_GAME_HOST_H

#include "hos_paths.h"
#include "hos.h"
#include "game_call.h"
#include "romfs.h"
#include "restbl.h"
#include "options_path.h"
#include "hos_wide_size.h"
#include "shadow_res.h"
#include "input_movie.h"
#include "control.h"
#include "mod_watch.h"
#include "../gpu/vk/vk_api.h"
#ifndef LONGSHOT_ENV_H
#include "../gpu/vk/compat/longshot_env.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* ---- the host's own, which host/'s files share through this header and the game side does not bind */
extern volatile uint32_t hos_frame_seconds_bits;   /* the frame's seconds, a float's bits */
extern volatile uint64_t hos_step_probe;
extern volatile int hos_fps_timing;
extern volatile uint64_t hos_wide_scene;   /* (host/hos_main.c: the wide screen's scene size; hos_wide_out below) */
extern volatile float hos_wide_ratio, hos_wide_squeeze, hos_wide_margin;
#ifndef __cplusplus
extern _Thread_local int64_t hos_slept_ns[2];   /* the FPS counter's Breakdown: the guest's sleeps (host/hos_thread.c) */
#endif
int hos_camera_trace_enabled(void);
extern volatile uint64_t hos_hid_buttons;   /* (the player's at the last read, before the taps and toggles; hos_hid_given below) */
int64_t hos_input_movie_time(HosMovieTime *t, int64_t wall_ns);   /* a clock that keeps a recording's time */
HANDLE hos_fs_open_read(const char *path);
int hos_mem_mapped(uint64_t addr, uint64_t n);
uint64_t hos_guest_load(Ctx *c, uint64_t a, unsigned size);            /* 1, 2, 4 or 8 bytes, as recomp_load* */
void hos_guest_store(Ctx *c, uint64_t a, unsigned size, uint64_t v);   /* as recomp_store*: its pages marked */

/* ---- the mods' controller's state (host/pad_mods.c, host/pad_sdl.c). Buttons are the HID's bits (A 0, B 1, X 2, Y 3,
   LS 4, RS 5, L 6, R 7, ZL 8, ZR 9, Plus 10, Minus 11, Left 12, Up 13, Right 14, Down 15); sticks -32767 to 32767 an
   axis, y up. The game's reads (host/nn_hid.c npad_states, on whichever thread reads) take what is set below through
   the host's own hook (host/pad_mods.h) */
typedef struct HosPad { int32_t connected; uint32_t buttons; int32_t stick[4]; } HosPad;   /* left x, y, right x, y */

/* ---- the mods' network and local IPC's records (host/net_link.c, over host/net_engine.c's engine) */
enum { HOS_NET_FETCH = 0, HOS_NET_WEBSOCKET = 1, HOS_NET_IPC = 2 };
enum { HOS_NET_OK = 0, HOS_NET_E_REFUSED = 1, HOS_NET_E_ADDRESS = 2, HOS_NET_E_REDIRECT = 3, HOS_NET_E_FAILED = 4,
       HOS_NET_E_TIMEOUT = 5, HOS_NET_E_LIMIT = 6, HOS_NET_E_UNAVAILABLE = 7 };
enum { HOS_NET_EV_OPENED = 1, HOS_NET_EV_DATA = 2, HOS_NET_EV_CLOSED = 3 };
typedef struct HosNetEvent {
    int type;                  /* HOS_NET_EV_* */
    uint32_t conn;
    int result;                /* HOS_NET_OK or HOS_NET_E_* */
    int status;                /* (OPENED, a fetch) the HTTP status */
    int code;                  /* (CLOSED, a WebSocket) the close code, 1006 when not closed cleanly */
    int binary;                /* (DATA) a binary message (an IPC connection's bytes always are) */
    char *url, *headers, *protocol, *reason;   /* the host's, or NULL: headers "name: value\n", names lower case */
    uint8_t *data;             /* (DATA) the host's */
    size_t len;
} HosNetEvent;

/* ==== ffi-gen: game/crates/host-sys/src/ffi.rs binds every declaration from here to the end of the extern "C" block
   (game/tools/ffi-gen). A comment just above a declaration is its doc; a "---- " comment starts a section; #ifdef
   _WIN32 is cfg(windows). Each function or global once, its C as the host defines it. */

/* ---- guest memory (host/game_guest.c, host/hos_thread.c, host/hos_mem.c) */
/* The host address of the `n` guest bytes at `a`, null unless all of them lie in the guest window. */
void *hos_guest_bytes(uint64_t a, uint64_t n);
/* The guest window's end (host/game_guest.c): a guest address at or past it is outside the window. */
uint64_t hos_guest_end(void);
/* The host address of the aligned 4- or 8-byte guest word at `a`, null unless it is aligned and in the window. */
void *hos_guest_word(uint64_t a, unsigned size);
/* Every page of the `size` bytes at `a` marked as written, as the lifted code's stores mark theirs (`A64_MARK`), so
   the renderer's captures and the write watch see a write the game side made. */
void hos_guest_mark(uint64_t a, unsigned size);
/* The `n` guest bytes at `a` copied into `dst` without faulting: 1, or 0 when the range is not all in the window
   or (Windows) a page of it has no memory behind it now (`ReadProcessMemory` on the own process). */
int hos_mem_copy_out(uint64_t a, void *dst, uint64_t n);
/* Sleeps while the guest word at `a` holds `expected`, at most `ms` (`u32::MAX`: no limit): 1 woken or changed, 0
   the time ran out (or no wait on this system, or no word there). */
int hos_guest_wait32(uint64_t a, uint32_t expected, uint32_t ms);
/* Wakes one sleeper on the guest word at `a`, or all of them. */
void hos_guest_wake32(uint64_t a, int all);
/* `size` bytes of guest memory from the system region, aligned to `align`, zeroed, never freed; 0 when the region
   is full. */
uint64_t hos_sys_alloc(uint64_t size, uint64_t align);
/* The calling guest thread's nn::os TLS slot (`GetTlsValue`; host/hos_thread.c); 0 off a guest thread or past the
   slots. */
uint64_t hos_guest_tls_get(uint32_t slot);
/* Sets the calling guest thread's nn::os TLS slot (`SetTlsValue`); nothing off a guest thread or past the slots. */
void hos_guest_tls_set(uint32_t slot, uint64_t value);
/* Frees what the host allocated and handed the game side (`hos_romfs_read`'s, `hos_zs_read_romfs`'s buffers). */
void hos_free(void *p);
/* The claimed channel's ends handed to their one owner (host/builder_channel.c): 1 with `rd` and `wr` set, 0 none,
   -1 not a usable pair. */
int bc_take(long long *rd, long long *wr);

/* ---- calling guest code (host/game_call.c) */
/* 1 when this build has a game function at `fn_addr`. */
int game_has(uint64_t fn_addr);
/* Calls the game's function at `fn_addr` (`game_call.h`'s rules: a guest thread only, with its own context, up to 8
   arguments). 1 when it ran. */
int game_call(Ctx *c, uint64_t fn_addr, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret);
/* `game_call` with what `more` adds. */
int game_call_more(Ctx *c, uint64_t fn_addr, uint64_t sp, int nargs, const uint64_t *args, uint64_t *ret,
                   const GameCallMore *more);
/* Runs the game's function at `fn_addr` on `c` as the lifted call would: with the registers as they are, and left
   as it leaves them. The same refusals as `game_call`. 1 when it ran. */
int game_run(Ctx *c, uint64_t fn_addr);
/* The calling guest thread's context (or the fiber's it runs); null on a thread that is no guest thread
   (`host/hos_thread.c`). */
Ctx *hos_ctx(void);
/* The thread's `hos_site_callee` (a C thread-local, which Rust cannot name): what a replace site's hook stored
   before its callback. */
uint64_t hos_site_callee_get(void);
/* Sets the thread's `hos_site_callee`. */
void hos_site_callee_set(uint64_t callee);

/* ---- the lift's exact float helpers (a64.h, builder/rt/a64_fp.c) */
/* `addend + a * b` rounded once, single precision, as the lifted code computes it (FPCR's FZ and DN read from `c`,
   Arm's NaNs): bits in (the low 32 of each), bits out. Reads only `c`'s FPCR. */
uint64_t recomp_fpe_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t addend);
/* `a / b`, single precision, as `recomp_fpe_fma32`. */
uint64_t recomp_fpe_div32(Ctx *c, uint64_t a, uint64_t b);

/* ---- the named locations (host/game_call.c's weak stand-in, or the lift's table) */
/* The build's named locations: the names, null-terminated, and their addresses in `*at`, one each, both alive for
   the whole run; null (and `*at` null) for a build without the table. */
const char *const *hos_locations_resolved(const uint64_t **at);

/* ---- the host's features on the game's sites */
/* host/mouse_native.c: 1 while the native mouse camera is on (the menu's Mouse camera). */
int hos_mouse_cam_on(void);
/* host/mouse_native.c: 1 while the mouse's horizontal (`axis` 0) or vertical (1) motion is inverted. */
int hos_mouse_cam_invert(int axis);
/* host/mouse_native.c: the player camera is not the view now; the stick takes the mouse's next motion. */
void hos_mouse_cam_away(void);
/* host/mouse_native.c: the player camera is the view and ran now in `state`; 1 when it had not for 150 ms. */
int hos_mouse_cam_ran(int32_t state);
/* host/mouse_native.c: 1 while the game gives the camera free control (no menu, wheel, lock-on or aim). */
int hos_mouse_cam_free(void);
/* host/mouse_native.c: 1 while the player's own stick (the camera's keys, a pad) turns the camera. */
int hos_mouse_cam_held(void);
/* host/mouse_native.c: the mouse's motion since the last take, a test script's with it; 1 while captured, 0 and
   nothing taken while a mod's pointer capture holds it. */
int hos_mouse_cam_take(int32_t *dx, int32_t *dy);
/* host/mouse_native.c: 1 while the controller's read leaves the player camera's other nodes (the aim, the turned
   cameras, the locked-on aim, Z-targeting) the mouse: neither L nor R held, the item wheel not open. */
int hos_mouse_cam_nodes_free(void);
/* host/mouse_native.c: the aiming node took the mouse now (the controller's read keeps the motion for it). */
void hos_mouse_cam_aim_ran(void);
/* host/mouse_native.c: a turn function, the locked-on aim or Z-targeting ran now (likewise). */
void hos_mouse_cam_turn_ran(void);
/* host/mouse_native.c: the menu's Mouse aim sensitivity as a factor of the camera's (1 the same). */
double hos_mouse_cam_aim_scale(void);
/* host/mouse_native.c: 1 with HOS_MOUSE_DEBUG on. */
int hos_mouse_cam_debug(void);
/* host/nn_hid.c: the menu's Mouse sensitivity (1 the default). */
double hos_mouse_sensitivity(void);
/* host/rx_backend.c: the temporal upscalers' camera jitter for the projection at guest address `projection`, in
   clip space: 1 with it in `out` (two floats), 0 when none is added this frame. */
int hos_dlss_jitter_clip(uint64_t projection, float out[2]);
/* host/rx_backend.c: a PNG of the next frame shown, at the picture's own size, written to `path` (a mod's
   gfx.screenshot): its ticket (from 1), 0 when not taken (no renderer, or too many waiting). */
int64_t hos_mod_screenshot(const char *path);
/* host/rx_backend.c: a screenshot's state by its ticket: 0 waiting, 1 written, 2 not written (or not known). */
int hos_mod_screenshot_state(int64_t ticket);
/* host/nn_applet.c: the Output resolution's width (`height` 0) or height (1); 2560 x 1440 as the game ships. */
uint32_t hos_output_size(int height);
/* host/nn_applet.c: the render targets' GPU pool for this output, from the game's `game` bytes (with the sun
   shadows' room it grants, `hos_shadow_res_granted`). */
uint64_t hos_rt_pool_size(uint64_t game);

/* ---- the host's C site callbacks (a site's `Handler::C`): 1 when it made the call or took the branch, 0 not */
/* host/hos_zstd.c: `zstd.stream`'s decode on the host's libzstd (x0 its result when it did the call). */
int hos_zstd_stream(Ctx *c);
/* host/hos_zstd.c: `zstd.frames`' whole-buffer decode. */
int hos_zstd_frames(Ctx *c);

/* ---- waits, virtual cores and the scheduling trace (host/hos_thread.c, host/hos_chain.c: hos.h) */
/* 1 when this system has a wait on a word (WaitOnAddress); 0: [`hos_wait_on`] returns at once. */
int hos_wait_bound(void);
/* Waits while the host-memory word `*word` is `expected`, until a wake or `ms` milliseconds. */
void hos_wait_on(volatile uint32_t *word, uint32_t expected, uint32_t ms);
/* Wakes every waiter on the host-memory word `word`. */
void hos_wake_all(volatile uint32_t *word);
/* The calling guest thread gives its virtual core up for a block: 1 when it held one (then [`hos_vcore_back`]). */
int hos_vcore_away(void);
/* The calling guest thread takes a virtual core back after a block. */
void hos_vcore_back(void);
/* Whether `HOS_CHAIN` records (a `volatile int` the host writes: read relaxed): a diagnostic trace of the guest
   threads' blocks and wake-ups. */
extern volatile int hos_chain_on;
/* One event of that trace: `kind` (`HOS_CHAIN_*`), its key, the LR (0: the calling context's). */
void hos_chain_note(int kind, uint64_t key, uint64_t lr);
/* A guest sleep the host did not make itself, for the FPS counter's Breakdown. */
void hos_note_slept(int64_t ns);

/* ---- the A/B within a run (host/hos_ab.c) and the control bridge (host/control.c) */
/* The A/B's side now: -1 none (or its warm-up), 0 the switches' normal values, 1 the A/B's. */
extern int hos_ab_side_now;
/* A switch's value on `side`: `normal` unless the A/B names the switch and `side` is 1. `name` is looked up by its
   address, so it must be a string that lives as long as the run. */
int hos_ab_value_at(const char *name, int normal, int side);
/* 1 once the control bridge runs (a `volatile int`). */
extern volatile int hos_control_on;

/* ---- the log, the clocks, the build */
/* One line of the log at a level (`HOS_LOG_ERROR` 0 ... `HOS_LOG_TRACE` 4), printf-style. */
void hos_log_at(int level, const char *fmt, ...);
/* The host's monotonic clock in nanoseconds. */
int64_t hos_now_ns(void);
/* A stage of the start reached (`host/start_timeline.h`): `key` a static NUL-terminated string. */
void hos_start_mark(const char *key);
/* The calling thread's CPU time in nanoseconds (Windows: from its cycle count), the monotonic clock where the
   system answers neither. */
int64_t hos_thread_cpu_ns(void);
/* The calling thread's page faults that waited for the disk so far, -1 where they are not counted. */
int64_t hos_thread_major_faults(void);
/* The calling thread's user-mode CPU time in nanoseconds (Linux `ru_utime`), its whole CPU time where the system
   tells them not apart finely (Windows). */
int64_t hos_thread_user_ns(void);
/* The three above at once (one system call on Linux): `[user ns, CPU ns, major page faults or -1]`. */
void hos_thread_usage(int64_t out[3]);
/* The game's presents so far (a `volatile int64_t`): the log's frame number. */
extern volatile int64_t hos_present_count;
/* `"<release> (source <fingerprint>)"`. */
const char *hos_version(void);
/* host/version.c: the stamp of the builder that built the game (its channel's `hello` says it), "" with none. */
const char *hos_build_stamp(void);
/* host/zs.c: a host file read and decoded whole (with the game's zstd dictionaries), at most `limit` bytes decoded
   (malloc'd, freed with `hos_free`; `*n` its size); null when none, larger, or not zstd. */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit);
/* host/zs.c: the size a host `.zs` file decodes to, as its frame says (4 times its bytes when the frame does not
   say, its bytes when it is no frame); 0 when there is no such file. */
uint64_t hos_zs_content_size(const char *path);
/* host/zs.c: `n` bytes written as a zstd frame of raw blocks beside `path`, then moved over it: 1, or 0. */
int hos_zs_write(const char *path, const uint8_t *data, size_t n);
/* host/nn_fs.c: the save folder's host path into `out`, held until `hos_fs_save_end`: 1, or 0 before the game
   mounted it. */
int hos_fs_save_root(char *out, size_t cap);
/* host/nn_fs.c: lets go of what `hos_fs_save_root` held. */
void hos_fs_save_end(void);
/* host/nn_fs.c: the player's saves copied to `<saves>/save/.benchmark` before the benchmark takes Link round the map: 1,
   0 when they could not be, -1 while the game is in the middle of a save (ask again). Any thread; it writes files. */
int hos_saves_keep(void);
/* host/nn_fs.c: what changed in the saves since `hos_saves_keep` put back as it was, and the copy removed: 1 (`changed`
   the files and folders it put back), 0 when it could not be (the copy stays), -1 while the game is in the middle of a
   save. Any thread; it writes files. */
int hos_saves_put_back(int *changed);
/* host/hos_mem.c: the class of guest memory `[addr, addr + size)` is wholly in (1 the image, 2 the system region,
   3 the heap, 4 an address region), 0 when it is not wholly mapped. */
int hos_mem_region(uint64_t addr, uint64_t size);
/* host/nn_applet.c: the game's language as the player chose it (`"en-US"`, `"fr"` ...). */
const char *hos_game_language(void);
/* host/nn_applet.c: that, or the id of a game language a mod adds when the player chose one (`"en-US-x-retold"`). */
const char *hos_game_language_id(void);
/* host/nn_applet.c: hos_game_language once chosen, NULL before (the renderer's). */
const char *hos_game_language_chosen(void);
/* host/nn_video.c: every movie's totals this session, for the performance summary (five numbers). */
void hos_movie_stats(int64_t out[5]);
/* host/hos_main.c: the main screen's shape, width over height, 0 when none; set before the game's settings are
   first read and not changed after it. */
extern float hos_screen_ratio;
/* host/hos_main.c: the widescreen picture's size, `h << 32 | w`, set at the start; 0 for none (16:9) (a C
   `volatile uint64_t`). */
extern volatile uint64_t hos_wide_out;
/* host/nn_applet.c: the sun's shadow size past 3072 the render targets' pool was given room for at boot
   (host/shadow_res.h), 0 for none (a C `volatile uint32_t`). */
extern volatile uint32_t hos_shadow_res_granted;
/* Main's guest address (the lift's gen/image.c), 0 when the build has no main. */
extern uint64_t hos_main_base;
/* Main's size in bytes. */
extern uint64_t hos_main_size;
/* The end of main's code (its read-only data starts there). */
extern uint64_t hos_main_code_end;
/* The first character of main's NSO build id, in hex, NUL-ended (`char hos_main_build_id[]`). */
extern char hos_main_build_id[HOS_BUILD_ID_MAX];

/* ---- the game's folders and switches */
/* The game folder, UTF-8, with its separator at the end; empty when not known. */
const char *hos_game_folder(void);
/* host/game_host.c: `name` beside the game's log, where a player finds it (the game folder; on the Xbox the drive's Longshot
   folder), as UTF-8 to `out`: 1, 0 when there is none or it does not fit. */
int hos_report_path(const char *name, char *out, size_t cap);
/* The RomFS folder the game is served from (UTF-8), null for a .nup: set once before any game thread. */
extern const char *hos_romfs_dir;
/* The user folder (the saves' unless a launcher profile keeps them), UTF-8: set once before any game thread. */
extern const char *hos_user_dir;
/* The folder the saves (`save/<uid>/`, `save-work/`) are kept in: a mod's save profile's, else the launcher
   profile's `saves/`,
   else the user folder (host/save_dir.h). Chosen once before any game thread. */
const char *hos_saves_root(void);
/* (host/nn_fs.c) A mod's save profile's folder keeps the run's saves from now on, made and checked as a launcher
   profile's `saves/` is: `game_init`, before the guest's first instruction. One that cannot be used ends the start. */
void hos_saves_profile(const char *folder);
/* An environment switch's value, null when it is not set (`getenv`, as `env_on` reads it). */
const char *hos_switch(const char *name);
/* The player's settings file, `longshot_options.ini` (host/options_path.c), UTF-8: `""` when none was chosen.
   Chosen at the very start of main, before the game side starts. */
const char *hos_options_file(void);

/* ---- options (host/rx_backend.c, host/game_host.c) */
/* A host notice to the renderer (`rx_option_set`: vk_api.h HOS_OPT_*). */
void rx_option_set(int id, int value);

/* ---- the game's settings as a typed snapshot (host/rx_backend.c, version 71: settings_link.rs) */
/* The snapshot handed to the renderer (`now`, and `at_start` for the settings that apply at the next start): 1
   taken. */
int rx_settings_apply(const LsSettings *now, const LsSettings *at_start);
/* What this PC can run, as the renderer knows it: 1 filled, 0 not yet. */
int rx_capabilities(LsCapabilities *out);
/* The game's latest settings snapshot (longshot-game settings_now.rs), null before its first. */
const LsSettings *game_settings(void);
/* What the renderer does now: 1 filled. */
int rx_renderer_status(LsRendererStatus *out);
/* The game's action, typed (version 74): 1 done, 0 none, -2 refused. */
int rx_renderer_action(const LsRendererAction *action);
/* Save my pipeline list's facts, the list written out first: 1 filled. */
int rx_pipeline_list(LsPipelineList *out);
/* UTF-8 text put on the system's clipboard by the window's thread. */
void rx_clipboard_put(const char *utf8, size_t len);
/* The Output resolution's live preview, the game's op (version 76, `LS_PREVIEW_*`). */
int rx_output_preview(int op, uint32_t width, uint32_t height);
/* The start-up screen as the renderer has it now (version 78): 1 filled. */
int rx_startup_view(LsStartupView *out);
/* The frame statistics a mod reads (version 79), measured from now at `detail` (`LS_STATS_*`): 1 filled. */
int rx_frame_stats(LsFrameStats *out, int detail);
/* The frames presented after `since_ns` (the host's clock), oldest first, the last 4 s at most (version 87): their count, `out`
   filled up to `cap` of them (the newest). */
int rx_frame_samples(LsStatsColumn *out, int cap, int64_t since_ns);
/* The Insert menu is open. */
int rx_menu_open(void);
/* The window's display's refresh in mHz, 0 not known. */
int rx_display_refresh_mhz(void);
/* A mod's screen effects (version 74): their count, `out` filled up to `cap` of them. */
int rx_renderer_effects(const char *mod_id, LsEffectStatus *out, int cap);

/* ---- the devices the Insert menu's settings name and its buttons drive (the game side's, api services/devices.rs).
   Playback devices (host/audio_output_devices.c), microphones (host/nn_audio_in.c), monitors
   (host/fullscreen_monitor.c), NFC tags (host/nn_nfp.c), the controller's vibration (host/pad_sdl.c) and the window
   (host/game_host.c, display.c, posix/display_sdl.c). Any thread's. */
/* The playback devices listed now. */
int hos_audio_output_count(void);
/* Playback device `index`: its endpoint ID and name, NUL-ended; 1, 0 past the last. */
int hos_audio_output_info(int index, char *id, int id_capacity, char *name, int name_capacity);
/* The playback device chosen by its ID (`""` the system's default), taken by the audio thread. */
void hos_audio_output_select(const char *id);
/* The microphones, listed again by this call. */
int hos_mic_count(void);
/* Microphone `index`'s name as last listed (`""` past the last); the pointer's text lasts until the next call. */
const char *hos_mic_name(int index);
/* The microphone chosen: 0 off, 1 the default, 2 `name` (its place `index`, -1 while unplugged). */
void hos_mic_select(int mode, const char *name, int index);
/* The microphone test on or off at `gain` percent: its state, `levels` (2) its incoming and adjusted levels, 0 to
   1000. */
int hos_mic_test(int enabled, int gain, int *levels);
/* The monitors listed now. */
int hos_monitor_count(void);
/* Monitor `index`: its preference ID and name, NUL-ended, and its HOS_MONITOR_* flags; 1, 0 past the last. */
int hos_monitor_get(int index, char *id, int id_capacity, char *name, int name_capacity, int *flags);
/* The monitor the game's window is on, its size: 1, or 0 before the monitors are known (host/fullscreen_monitor.c). */
int hos_monitor_screen_size(int *width, int *height);
/* The main screen's size (Windows' primary; Linux: the window's monitor, else the desktop): 1, or 0 where not known. */
int hos_screen_primary(int *width, int *height);
/* Display mode `index` of the monitor the window is on (Windows; every refresh rate and depth is a mode of its own):
   1, or 0 past the last and where the modes are not known (Linux). */
int hos_screen_mode(int index, int *width, int *height);
/* The fullscreen monitor chosen by its ID (`""` the window's own screen), taken by the window's thread. */
void hos_monitor_select(const char *id);
/* The player's NFC tags, listed again by this call. */
int hos_nfc_count(void);
/* NFC tag `index`'s file name (`""` past the last); the pointer's text lasts until the next call. */
const char *hos_nfc_name(int index);
/* Tag `index` held to the reader, -1 taken away: 1, 0 not an NFC tag's dump. */
int hos_nfc_tap(int index);
/* A scan with a controller's reader asked for (`start` 1) and its state, host/nn_nfp.c SCAN_*. */
int hos_nfc_scan(int start);
/* The scanned tag's file name; the pointer's text lasts until the next call. */
const char *hos_nfc_scan_name(void);
/* A short rumble on the controller used last (Test vibration). */
void hos_sdl_rumble_test(void);
/* What plays the controller used last: its VIB_PAD_* times 16 plus its VIB_SAY_* (host/vibration.h). */
int hos_vibration_status(void);
/* 1 while a window of the game's process is in front. */
int hos_window_focused(void);
/* The window closed as by the player and the game started again by the builder (Restart now). */
void hos_window_restart(void);
/* The window closed as by the player (Quit); nothing with no window. */
void hos_window_quit(void);

/* The window told to let the mouse go (`free`: the Insert menu open, or a mod's window with the focus; `esc_opened`:
   the Esc that opened the menu had let a captured mouse go already) or to take it back. 0 with no window yet. */
int hos_window_menu_mouse(int free, int esc_opened);

/* ---- input (host/nn_hid.c, host/game_host.c) */
/* One press of `key` (a Windows virtual key) taken from the window's queue of presses, as the UI takes them: 0 none,
   MKW_VK_KEY_PRESS_OWN a press in the window, MKW_VK_KEY_PRESS_BRIDGE one the control bridge's key command sent (a
   test's keyboard, taken whatever has the desktop's focus). */
int hos_vk_take_key_press(int key);
/* The pads' and the controls' buttons now, by position (HOS_PAD_*). */
uint32_t hos_pad_raw(void);
/* 1 when the Keyboard row (Auto, On, Off) lets this key count. */
int hos_keyboard_counts(int vk);
/* The face of the prompts in use (HOS_PROMPT_*). */
int hos_prompts_face(void);
/* Presses for the game, as the input movie's text writes them (`"0:A/200"`). */
void hos_hid_tap(const char *presses);
/* 1 while the player's input is not the game's (the Insert menu is open, or another window is in front). */
int hos_input_taken(void);
/* 1 while the key of this Windows key code (1 to 255) is down for the game; 0 while the input is not the game's. */
int hos_key_down(int vk);
/* 1 while the key is down, the input the game's or not. */
int hos_key_held(int vk);
/* Every key's presses since the last take, all taken (bit `vk` of `out`; a tap between two reads too). */
void hos_key_take_presses(uint8_t out[32]);
/* The Debug tools' flight input, the axes as 16-bit fields (right, forward, up from bit 0). */
uint64_t hos_flight_input(void);
/* The free camera's input, its axes as 16-bit fields, and its height key in `*height`. */
uint64_t hos_free_camera_input(int *height);
/* 1 while the left stick as the game got it is pushed (the player steers Link). */
int hos_move_stick_held(void);
/* A stick from the host (left x, y, right x, y; +-32767) until `hold_ms` from now, the latest call's. */
void hos_hid_stick(int lx, int ly, int rx, int ry, int hold_ms);
/* A drag in screen pixels, as the camera's mouse turns a stick (the right one when `right`). */
void hos_hid_drag(int dx, int dy, int right);
/* Every held toggle let go. */
void hos_input_clear_toggles(void);
/* host/nn_hid.c: the word the game was last given (HidNpadButton bits: the player's, the taps, the toggles, the mods'
   controller and a recording in; a C `volatile uint64_t`). */
extern volatile uint64_t hos_hid_given;

/* ---- input recordings (host/input_movie.c) */
/* 1 while a recording is recorded or played. */
int hos_input_movie_active(void);
/* 1 while a recording is played (started, not over). */
int hos_input_movie_playing(void);
/* The Debug tools' action to take at Link's update, given the live one (0 none); `*dropped` 1 when a playback took
   the live one away. */
int hos_input_movie_action(int live, int *dropped);
/* The action the game took, recorded (0 none). */
void hos_input_movie_action_taken(int a);
/* Link's position after his update: 1 with `to` when he is to be put back there. */
int hos_input_movie_link(const float pos[3], float to[3]);
/* The game clock in 60ths while a recording runs, else -1 (hos.h). */
double hos_input_movie_clock(void);
/* Recording: a menu choice of the mouse's (kind 1 a focus change, `button`; 2 an item choice, `key`). */
void hos_input_movie_menu(int kind, uint64_t screen, uint64_t button, const char *key);
/* Playing: the next of the recording's menu choices for this screen at this frame (1, `*out`), else 0. */
int hos_input_movie_menu_take(uint64_t screen, MovieMenu *out);
/* Whether the choice taken was given (1) or not met (0). */
void hos_input_movie_menu_done(int met);
/* At each player camera update: -1 nothing recorded or played; 0 recording (`c.n` set); 1 playing (`c` the
   recording's). `block` the camera's 14 words from +0x178, `inputs` its inputs' 13 words (null when not there). */
int hos_input_movie_cam_begin(MovieCam *c, uint32_t *block, uint32_t *inputs);
/* The camera update's decisions, recorded (after a `hos_input_movie_cam_begin` that gave 0 or 1). */
void hos_input_movie_cam_end(const MovieCam *c);

/* ---- the RomFS the host indexes (host/romfs.c, host/zs.c) */
/* 1 once the host's RomFS index is read. */
int hos_romfs_ready(void);
/* 1 a file (`*size` its size), 2 a folder, 0 neither. */
int hos_romfs_stat(const char *rel, uint64_t *size);
/* A file read whole, at most `limit` bytes (malloc'd, freed with [`hos_free`]); null when none or larger. */
uint8_t *hos_romfs_read(const char *rel, size_t *n, size_t limit);
/* The entries of a folder, each given to `visit`: their count, or -1 when there is no such folder. */
int hos_romfs_list(const char *rel, HosRomfsVisit visit, void *arg);
/* Opens a file for reading in parts, null when none. */
HosRomfsFile *hos_romfs_open(const char *rel);
/* A file's size. */
uint64_t hos_romfs_file_size(const HosRomfsFile *f);
/* `n` bytes at `off` into `buf`: how many, or -1. */
int64_t hos_romfs_file_read(HosRomfsFile *f, uint64_t off, void *buf, uint64_t n);
/* Closes it. */
void hos_romfs_file_close(HosRomfsFile *f);
/* The first `n` bytes of a file (fewer when it is shorter) into `buf`: how many, or -1 when there is no such
   file; `*size` its size when `size` is not null. */
int64_t hos_romfs_head(const char *rel, void *buf, size_t n, uint64_t *size);
/* A `.zs` file of the RomFS read and decoded whole (with the game's dictionaries), at most `limit` bytes decoded
   (malloc'd, freed with [`hos_free`]; `*n` its size); null when none, larger, or not zstd. */
uint8_t *hos_zs_read_romfs(const char *rel, size_t *n, size_t limit);
/* The same, a frame that names no dictionary decoded with the game's dictionary `named` (null: none). */
uint8_t *hos_zs_read_romfs_named(const char *rel, size_t *n, size_t limit, const char *named);
/* zstd bytes decoded (host/zs.c), a frame that names no dictionary with the game's dictionary `named` (null:
   none): at most `limit` bytes (malloc'd, freed with [`hos_free`]; `*n` its size); null when not zstd, its
   dictionary unknown, or larger. */
uint8_t *hos_zs_decode_named(const uint8_t *z, size_t zn, size_t *n, size_t limit, const char *named);
/* The size a `.zs` file of the RomFS decodes to, as its frame says; 0 when there is none. */
uint64_t hos_zs_romfs_content_size(const char *rel);
/* A `.zs` file of the RomFS decoded as it streams: `piece(arg, p, n)` for each decoded piece in order, which
   returns 0 to stop. 1 when the whole frame came and every piece was taken; 0 when there is no such file, it is
   not a frame this reads, or `piece` stopped. */
int hos_zs_romfs_stream(const char *rel, int (*piece)(void *arg, const uint8_t *p, size_t n), void *arg);
/* Level 0 of a texture of the game's BNTX files made RGBA8 by the renderer's CPU decoder (host/rx_backend.c over
   gpu/vk/texture_decode.cpp's `mkwvk_texture_decode`): `format` the BRTI's, `width` x `height` pixels, the Switch
   2's block-linear layout with 2^`block_height_log2` GOBs a block, `size` bytes at `data`; `rgba` takes
   `width * height * 4` bytes. 1 done, 0 a format it does not take, -1 bad data, -2 no decoder yet (the renderer may
   still load), -3 none (it will not). */
int hos_texture_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t block_height_log2, const void *data,
                       uint64_t size, uint8_t *rgba);
/* `rel`'s spelling in the RomFS (a file or a folder), its letters in any case, into `out` (`cap` bytes): 1 with
   it; 0 when there is none. */
int hos_romfs_case(const char *rel, char *out, size_t cap);

/* ---- files (host/nn_fs.c, host/game_host.c) */
/* A file written whole or not at all (`<path>.hosnew` written, flushed and moved over `path`): 1, or 0. */
int hos_write_whole(const char *path, const void *data, size_t size);
/* A change of the trust file asked of the builder (a confined game cannot write it): 1 kept, 0
   refused or failed, -1 no builder. */
int hos_trust_set(const char *id, const char *key, const char *value);
/* host/control.h: a control bridge client the builder handed over (an fd or a handle), the bridge's: 1 taken. */
int hos_control_adopt(intptr_t h);
/* A host path's part under the RomFS folder (a pointer into `path`), null when it is not in it. */
const char *hos_fs_romfs_rel(const char *path);
/* The host path a game path (`content:/...`) is read from, with the mods', the overlay's and the mounted game
   files' precedence, into `out` (`cap` bytes): 1, or 0 for an unknown mount. */
int hos_fs_resolve_read(const char *guest, char *out, size_t cap);

/* ---- the button prompts (host/prompts.c) */
/* The button prompts' file for a RomFS path by its key (lower case, '/'), written into `out` (`cap` bytes, UTF-8,
   NUL-ended): 1 with one, 0 none. `mod_file`: a mod's file for the path (UTF-8), or null. */
int hos_prompts_romfs(const char *key, const char *mod_file, char *out, size_t cap);
/* The entry the button prompts' font needs in a size table whose entry for the game's font is `entry`: `entry`
   when that fits, 0 when no prompts' font is served. */
uint32_t hos_prompts_font_entry(uint32_t entry);

/* ---- the mouse in the game's own menus (host/display.c): Windows only, as the game's menus' mouse is (game-core's
   menus.rs has it under `_WIN32`; host/posix's display has none of it). */
#ifdef _WIN32
/* One of the game's menus is open this frame: the free mouse is its. */
void hos_mouse_game_menu(void);
/* Frames go on with none of the game's menus open. */
void hos_mouse_game_menu_gone(void);
/* The item carousel ran a frame (host/nn_hid.c): the mouse's motion steers nothing meanwhile. */
void hos_mouse_item_choice_shown(void);
/* The wheel's notches since the last call, for a screen that takes only the wheel. */
int hos_mouse_wheel_take(void);
/* The free mouse over the game's menus: 1 shown, 2 hidden (the wheel only), 0 not the game's (and nothing). */
int hos_mouse_game_pointer(int *x, int *y, int *w, int *h, uint32_t *pressed, int *wheel);
/* 1 while the left mouse button is held (hos.h). */
int hos_mouse_left_held(void);
#endif

/* ---- the renderer's state the core's callbacks on the rendering sites read and write (`host/nn_vi.c`, `game_host.h`):
   set from the Insert menu's rows at each present, read there; `volatile` C ints the game side reads and writes
   atomically. */
/* The scene buffer RGBA16F (`render.sceneFormat`): a mod asked for it and HDR is Native. */
extern volatile int hos_scene_rgba16f;
/* A mod asks for the RGBA16F scene (the hdr system mod's tone mapper): the game side writes it. */
extern volatile int hos_scene_rgba16f_wanted;
/* The fixed resolution path held by the host (`dynres.fixedPath`, `render.fixedScale*`). */
extern volatile int hos_fixed_resolution;
/* The dynamic path's frames so far (`dynres.dynamicFrame` counts them; the host holds the fixed path from 30). */
extern volatile int hos_dynres_runs;
/* The fixed path's scale, a float's bits (the Insert menu's Resolution; 1.0 as shipped). */
extern volatile uint32_t hos_fixed_scale_bits;
/* The 3D's resolution object (`f_831f3200`'s, whose +0xe5c is the 3D's scale), as `render.fixedScaleFlags` saw it. */
extern volatile uint64_t hos_res_module;

/* ---- the present's and the output preview's C site callbacks (`game_host.h`; host/nvn_native.c, which keeps their
   state, and host/hos_thread.c for the poll's sleep), which the core installs as the engine's
   callbacks on their sites. */
/* `present.eventPoll and present.eventPollLoop`, the game's present poll answered at once with the render thread, else
   the call made. */
int hos_site_present_event_poll(Ctx *c);
/* `frame.limiterWait`, the game's frame limiter's wait for the frame before: up to its upscale with HOS_FRAME_SKIP_TAIL, else the
   call made. */
int hos_site_frame_limiter_wait(Ctx *c);
/* `present.pollSleep`, the next sleep counted as the present poll's. */
int hos_site_present_poll_sleep(Ctx *c);
/* `present.queueWait`, the presentation thread's idle wait watched. */
int hos_site_present_queue_wait(Ctx *c);
/* `present.preAcquire`, the preview window published or swapped back. */
int hos_site_present_pre_acquire(Ctx *c);
/* `present.windowMade`, the call made, the window's owner recorded. */
int hos_site_present_window_made(Ctx *c);
/* `output.nativeRebuild`, the native output's rebuild deferred while a detached output is published
   (host/nvn_native.c). */
int hos_defer_native_output_rebuild(Ctx *c);

/* ---- the mods' controller (host/pad_mods.c, host/pad_sdl.c): the main thread's (the acquire phase), unless a line
   says otherwise. */
/* Reserves (1) or releases (0) the native item triggers while a custom item is selected. */
void hos_pad_item_use(int selected);
/* The pause menu's cursor is on the mods' button `slot` (1 up), on none of them (0), or there are none (-1): while on
   one, A is kept from the game and its presses counted. */
void hos_pad_menu_button(int slot);
/* How many presses of A button `slot` (1 up) has taken since the start (any thread). */
uint32_t hos_pad_menu_presses(int slot);
/* Records (1) or stops recording (0) the player's read at each read of the game's, before any mod. */
void hos_pad_watch(int on);
/* That read: 1 with `*out`, 0 none since watching began, -1 every copy torn (keep the last). */
int hos_pad_last(HosPad *out);
/* What the game reads from now on: `*pad` in place of the player's when `replace`, the `consume` buttons kept
   from it either way; `replace` 0 and `consume` 0 give the player's own back. Lapses 250 ms after it was set. */
void hos_pad_set(int replace, const HosPad *pad, uint32_t consume);
/* A button (its HID bit) held for the game until `until_ns` (`hos_now_ns`'s clock), the later of this and what
   it had. */
void hos_pad_press(int button, int64_t until_ns);
/* A button held for the game until exactly `until_ns` (0: let go). */
void hos_pad_press_set(int button, int64_t until_ns);
/* A mod takes the mouse's movement (1): the mouse look leaves it while held. */
void hos_pointer_hold(int on);
/* The mouse's movement since the last call, the sensitivity applied: 1 while the window captures the mouse. */
int hos_pointer_motion(double *dx, double *dy);
/* A mod's rumble, strength 0 to 1 for `ms` (0 ends it), over the game's own. */
void hos_rumble_mod(double strength, int ms);
/* (host/nn_hid.c, any thread) The motion the game is handed now: 1 with the acceleration (G) and the angular
   velocity (turns a second) in the Switch's frame, 0 while the game is handed a controller lying still. */
int hos_pad_motion(float accel[3], float gyro[3]);
/* (host/pad_sdl.c, any thread) Whether a controller with a gyroscope is connected, for the Motion controls row:
   2 one is, 1 the connected one has none, 0 no controller, -1 not known. */
int hos_sdl_gyro_status(void);
/* (host/prompts.c, any thread) The kind of controller the player plays with, `HOS_PROMPT_*`: 0 Switch, 1 Xbox,
   2 PlayStation 4, 3 PlayStation 5, 4 Steam Deck, 5 keyboard. */
int hos_pad_device(void);

/* ---- the run's switches, the quit and background threads, and the mods' network and local IPC (`host/game_host.h`:
   `host/game_host.c`, `host/hos_close.c`, `host/hos_thread.c`, `host/net_link.c`). */
/* An environment switch set for the rest of the run: the host's main thread at the start. 1 set, 0 refused. */
int hos_switch_set(const char *name, const char *value);
/* The game quits with `code`, on a thread of the host's (the close, then the exit); returns at once. Once. */
void hos_quit(int code);
/* The calling thread runs below the game's priority. */
void hos_thread_background(void);
/* Whether that kind (`HOS_NET_FETCH` 0, `HOS_NET_WEBSOCKET` 1, `HOS_NET_IPC` 2) can be had here: 1 or 0. */
int hos_net_available(int kind);
/* What mod `mod_` may reach (nothing: withdrawn): 1 sent, 0 no engine. The acquire phase, one call at a time. */
int hos_net_grant(uint32_t mod, const char *id, int any, int lan, const char *const *origins, int norigins,
                  const char *const *ipc, int nipc);
/* A connection opened: 1 sent (an opened event answers), 0 no engine. */
int hos_net_open(uint32_t mod, uint32_t conn, int kind, const char *url, const char *method, const char *headers,
                 const char *protocols, const uint8_t *body, size_t body_len, uint32_t timeout_ms);
/* A message or bytes sent, queued in order: 1, 0 no engine. */
int hos_net_send(uint32_t conn, int binary, const uint8_t *data, size_t n);
/* A connection closed (a closed event follows): 1, 0 no engine. */
int hos_net_close(uint32_t conn, int code, const char *reason);
/* The next event without waiting: 1 (`*ev` filled), 0 none, -1 the engine went. */
int hos_net_poll(HosNetEvent *ev);
/* An event's strings and bytes given back. */
void hos_net_event_free(HosNetEvent *ev);

/* ---- the walks hot reload makes of the mods' folders (`host/mod_watch.c`, re-exported by `game_host.h`). Paths are
   UTF-8, `/` or `\` between names. Any thread's. */
/* A folder's files as one number (each file's path, size and time of writing): not `.` names or `node_modules`;
   with `entry_top` not null, not `src` or `test` at the top unless it is `entry_top`. At most `limit` files. */
uint64_t mod_watch_hash(const char *dir, const char *entry_top, int limit);
/* A file's size and time of writing as one number, 0 when it is not there. */
uint64_t mod_watch_file_sig(const char *path);

#ifdef __cplusplus
}
#endif

#endif

/* nn::oe (applet), nn::account, nn::time, nn::pl, nn::err: what a game asks the system about itself.
   The answers describe a docked console in English (HOS_LANGUAGE / the settings' game_language: another language) with one user,
   "Player". */
#include "hos.h"
#include "hos_paths.h"
#include "hos_wide_size.h"
#include "shadow_res.h"
#include "options_path.h"
#include "../game/game.h"   /* (hos_mod_language: the game languages the mods add) */
#include "game_settings.h"   /* (the start's settings: the game language, the handheld profile) */
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>   /* (the exe's folder; the browser build: the Microsoft C runtime's time functions) */

static int64_t boot_ns;

/* ---- nn::oe ------------------------------------------------------------------------------------------------- */
HLE(_ZN2nn2oe10InitializeEv) { if (!boot_ns) boot_ns = hos_now_ns(); }
HLE(_ZN2nn2oe17FinishStartupLogoEv) { hos_log("oe: startup logo finished"); }
/* GetDesiredLanguage() -> settings::LanguageCode (char[8]) by value: the language the game shows. HOS_LANGUAGE; else the player's
   choice, game_language= in the settings (the game's setting as the run started, HOS_SETTING_START: system/interface's Game language, which the Insert
   menu and the launcher set for the profile, and longshot-builder seeds with the build's language when there is none, never
   over a choice: game/crates/longshot-game options_store.rs Codec::Language, build-driver folder.rs put_language); else a
   language.txt beside the exe that a build from before left and no build has moved into the settings yet (build-driver
   folder.rs settle_language): its first line that is not blank or a comment; else English (US). No build writes
   language.txt now, and the game writes none (the maintainer's call). The 16 languages in romfs/Mals. After SkyboundTotk PR 16
   by sardigital. */
static const struct { const char *code, *name; } languages[] = {
    {"en-US", "English (US)"},       {"en-GB", "English (UK)"},       {"fr", "French (France)"},     {"fr-CA", "French (Canada)"},
    {"de", "German"},                {"it", "Italian"},               {"es", "Spanish (Spain)"},     {"es-419", "Spanish (Latin America)"},
    {"pt-BR", "Portuguese (Brazil)"}, {"nl", "Dutch"},                {"pl", "Polish"},              {"ru", "Russian"},
    {"ja", "Japanese"},              {"ko", "Korean"},                {"zh-Hans", "Chinese (Simplified)"}, {"zh-Hant", "Chinese (Traditional)"},
};
static int ini_text(const char *key, char *out, size_t size);
/* The settings' Game language as the run started with it: one of the game's by its value (its place in languages plus one,
   longshot-game options_store.rs language_value); any other (a game language a mod adds, its value past the game's, or a
   code the game does not have, 0) by the game's line, as written when a mod on adds it or its code's first part is the
   game's (docs/modding/i18n.md#game-languages): whether one is chosen */
static int chosen_language(char *out, size_t size) {
    const int v = HOS_SETTING_START(game_language, 0);
    if (v >= 1 && v <= (int)(sizeof languages / sizeof *languages)) return snprintf(out, size, "%s", languages[v - 1].code), 1;
    char text[80], base[16];
    if (!ini_text("game_language", text, sizeof text)) return 0;
    text[strcspn(text, " \t\r\n")] = 0;
    for (size_t i = 0; i < sizeof languages / sizeof *languages; i++)   /* (no snapshot yet: the line's own code) */
        if (!_stricmp(text, languages[i].code)) return snprintf(out, size, "%s", languages[i].code), 1;
    if (text[0] && strlen(text) < size && hos_mod_language(text, base, sizeof base)) return snprintf(out, size, "%s", text), 1;
    if (text[0]) hos_log("oe: the settings' game_language \"%s\" is not a language the game has, nor one a mod on adds: passed over", text);
    return 0;
}
/* The language chosen when a mod adds it (its id, "en-US-x-retold"; the game is told its base, lang): "" otherwise */
static char language_id[40];
static char lang[8];   /* (the language the game is told, once it is chosen: language_lock) */
static SRWLOCK language_lock = SRWLOCK_INIT;
static const char *choose_language(void);
/* Chosen once, under a lock: the game's thread and the renderer's ask */
static const char *desired_language(void) {
    AcquireSRWLockExclusive(&language_lock);
    const char *l = choose_language();
    ReleaseSRWLockExclusive(&language_lock);
    return l;
}
static const char *choose_language(void) {
    if (lang[0]) return lang;
    char want[40] = "";
    const char *from = "the default";
    if (getenv("HOS_LANGUAGE")) {
        snprintf(want, sizeof want, "%s", getenv("HOS_LANGUAGE"));
        from = "HOS_LANGUAGE";
    } else if (chosen_language(want, sizeof want)) {
        from = "game_language in the settings";
    } else {
        char path[300] = "language.txt";
#if !defined(__EMSCRIPTEN__)   /* (linux too: host/posix) */
        DWORD n = hos_game_path_a(path, 260);
        while (n > 0 && path[n - 1] != 92 && path[n - 1] != 47) n--;
        snprintf(path + n, sizeof path - n, "%s", hos_organized_build() ? "config/language.txt" : "language.txt");
#endif
        FILE *f = fopen(path, "r");
        if (f) {
            char line[80];
            int whole = 1;   /* (the first line is longer than this: its second piece, "ave, and start...", was taken for the code) */
            while (fgets(line, sizeof line, f)) {
                const int starts = whole;
                whole = strchr(line, 10) != NULL;
                if (!starts) continue;
                const char *p = line;
                if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;   /* (a BOM: Notepad's UTF-8) */
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
                /* (only a code the game has: a stray line was taken before, and the game stayed in English, Longshot issue 75) */
                char code[32];
                snprintf(code, sizeof code, "%s", p);
                code[strcspn(code, " \t\r\n")] = 0;
                int known = 0;
                for (size_t i = 0; i < sizeof languages / sizeof *languages; i++)
                    if (!_stricmp(code, languages[i].code)) snprintf(code, sizeof code, "%s", languages[i].code), known = 1;
                if (!known) continue;
                snprintf(want, sizeof want, "%s", code);
                from = "language.txt";
                break;
            }
            fclose(f);
        }
    }
    want[strcspn(want, " \t\r\n")] = 0;
    snprintf(lang, sizeof lang, "en-US");
    int found = 0;
    for (size_t i = 0; want[0] && i < sizeof languages / sizeof *languages; i++)
        if (!_stricmp(want, languages[i].code)) snprintf(lang, sizeof lang, "%s", languages[i].code), found = 1;   /* (HOS_LANGUAGE=pt-br too, as language.txt) */
    /* (a code the game has not: a game language a mod on adds is played in its base, its id kept; one no mod on adds, in
       its code's first part when that is the game's (en-US-x-retold: en-US), else English (US). The setting stays as
       it is: the mod on again, the next start is in it again) */
    char base[16] = "";
    const int mod = want[0] && !found ? hos_mod_language(want, base, sizeof base) : 0;
    if (mod == 1) {
        snprintf(lang, sizeof lang, "%s", base);
        snprintf(language_id, sizeof language_id, "%s", want);
        hos_log("oe: language %s, a mod's, played in %s (%s)", language_id, lang, from);
    } else if (mod == 2) {
        snprintf(lang, sizeof lang, "%s", base);
        hos_log("oe: language \"%s\" (%s) is not one the game has, nor one a mod on adds: %s", want, from, lang);
    } else if (want[0] && !found) {
        hos_log("oe: language \"%s\" (%s) is not one the game has, nor one a mod on adds: English (US)", want, from);
    } else {
        hos_log("oe: language %s (%s)", lang, from);
    }
    return lang;
}
/* (longshot) the game's language for the game side (game/crates/longshot-game, content.read's own language) */
const char *hos_game_language(void) { return desired_language(); }
/* (longshot) that, for the renderer (MkwVkHost.game_language), once the game chose it, NULL before: an earlier choice,
   before the mods' game languages are known, would keep a mod's language from the game for the run */
const char *hos_game_language_chosen(void) {
    AcquireSRWLockShared(&language_lock);
    const char *l = lang[0] ? lang : NULL;
    ReleaseSRWLockShared(&language_lock);
    return l;
}
/* (longshot) the language chosen, a mod's game language's id when it is one (the game is told hos_game_language) */
const char *hos_game_language_id(void) {
    desired_language();
    return language_id[0] ? language_id : desired_language();
}
HLE(_ZN2nn2oe18GetDesiredLanguageEv) {
    uint64_t v = 0;
    memcpy(&v, desired_language(), strlen(desired_language()));
    RET(v);
}
/* The Handheld profile (system/graphics:handheld_profile; HOS_HANDHELD=1 sets it for a run): handheld (the 1080p screen: 1080p output and the game's handheld resolutions) instead of docked
   (MKW docked composes 3840 x 2160) */
/* (longshot) The Output resolution's line as the run has it (output_res=, the run's LONGSHOT_SET over the file's): whether
   there is one. A line, not the snapshot's size: "0x0", the game's own chosen, is no new install's none */
static int ini_text(const char *key, char *out, size_t size) {
    if (!size) return 0;
    return hos_options_line(key, out, size);   /* (the game's lines: host/options_path.h) */
}
static int handheld(void) {
    static int v = -1;
    if (v < 0) v = HOS_SETTING_START(handheld_profile, 0) != 0;   /* (HOS_HANDHELD=1 sets it for a run) */
    return v;
}
/* (longshot) The Insert menu's Output resolution (output_res=, the run's LONGSHOT_SET over it), docked only: a size, "<width>x<height>",
   each side a multiple of 8 (rounded down to one), at least 640 x 360, at most 7680 x 2160's pixels (a 32:9 monitor's native
   size; the render targets' pool, hos_rt_pool_size, stays at 900 MB above 3840 x 2160's pixels) and between 5:4 and 48:9 in
   shape (host/hos_main.c's screen shapes); anything
   else is the game's own size, said in the log. The menu offers 2048x1152 and the screen's display modes (game/crates/api/src/services/output.rs;
   where they are not known 1920x1080, 2560x1440, 3840x2160, 5120x1440 and 5120x2880), and any other size as its own choice. The numbers it saved before are read as their sizes: 0 the game's
   2048 x 1152, 1 2560 x 1440, 2 3840 x 2160, 3 1920 x 1080, 4 5120 x 1440, 5 5120 x 2880. The game's frame is its display size
   (2560 x 1440 as shipped; the output size sites, game/sites/sites.toml output.* and game/crates/game-core/src/output.rs, ask hos_output_size) times its graphics scale
   (GetCurrentGraphicsScale's tier: 0 x1, 1 x0.8, 2 x0.667). The tier is not the operation mode: the console's library maps
   the system's graphics scaling parameter (10, 20, 30) to it, and 0 is the full picture. 2048x1152 asks for tier 1, the game's
   own reduced size (what every run drew before, from x0 left at the call before's answer); each other size, and none chosen
   (hos_output_default), uses tier 0. */
int hos_output_parse(const char *text, uint32_t *w, uint32_t *h) {   /* (an explicit size: 1, and *w x *h; the game's own: 0) */
    static const uint32_t old[][2] = {{0, 0}, {2560, 1440}, {3840, 2160}, {1920, 1080}, {5120, 1440}, {5120, 2880}};
    unsigned a = 0, b = 0;
    *w = *h = 0;
    if (!text) return 0;
    if (sscanf(text, "%u%*[xX]%u", &a, &b) == 2) {
        a &= ~7u, b &= ~7u;
        if (!hos_output_size_valid(a, b)) {
            hos_log("oe: output_res=%s is not a size the game can use (640x360 to 7680x2160's pixels, 5:4 to 48:9): the game's own", text);
            return 0;
        }
        if (a == 2048 && b == 1152) return 0;   /* (the game's own) */
        *w = a, *h = b;
        return 1;
    }
    const int i = atoi(text);
    if (i < 1 || i >= (int)(sizeof old / sizeof *old)) {
        if (*text && strcmp(text, "0")) hos_log("oe: output_res=%s is not a size or one of the numbers saved before: the game's own", text);
        return 0;
    }
    *w = old[i][0], *h = old[i][1];
    return 1;
}
static uint32_t output_w, output_h;   /* (the explicit size; 0: the game's own) */
static int output_mode(void) {   /* (an explicit size: 1; the game's own: 0) */
    static int read;
    if (!read) {
        read = 1;
        char text[80] = "";
        const char *env_res = getenv("HOS_OUTPUT_RES");
        const int chosen = (env_res && *env_res) ? (snprintf(text, sizeof text, "%s", env_res), 1)
                                                 : ini_text("output_res", text, sizeof text);   /* (the run's value over the file's: LONGSHOT_SET) */
        if (!handheld() && chosen) hos_output_parse(text, &output_w, &output_h);
        /* (none chosen, a new install: the game's 2560 x 1440, or the screen's size where that has fewer pixels,
           hos_output_default; the menu's first start saves the same. A 2048 x 1152 screen: the game's own reduced size, as
           hos_output_parse reads what the menu saves for it. The window's thread made the window before the game's thread
           starts: the screen is known) */
        const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        const int fresh = !handheld() && !chosen;
        if (fresh) hos_output_default(sw > 0 ? (uint32_t)sw : 0, sh > 0 ? (uint32_t)sh : 0, &output_w, &output_h);
        if (output_w == 2048 && output_h == 1152) output_w = output_h = 0;
        if (output_w)
            hos_log("oe: output resolution %ux%u%s", output_w, output_h,
                    !fresh ? "" : output_w == 2560 && output_h == 1440 ? " (none chosen: the game's)"
                                                                       : " (none chosen: the screen's, smaller than the game's 2560x1440)");
        else hos_log("oe: output resolution 2048x1152 (the game's at graphics scale 1)");
    }
    return output_w != 0;
}
/* (an output size of its own is chosen: else the game's own, 2048 x 1152 at graphics scale 1) */
int hos_output_chosen(void) { return output_mode(); }
uint32_t hos_output_size(int height) {
    if (!output_mode()) return height ? 1440 : 2560;
    return height ? output_h : output_w;
}
/* (longshot) The render targets' GPU pool (the site output.rtPool, game/crates/game-core/src/output.rs), 0x13100000 bytes as shipped, for 2560 x 1440: a 3840x2160 3D at
   the 4K output ran out of it. Scaled with the output's pixels, or the widescreen picture's when it has more (host/hos_main.c:
   hos_wide_out, the output's height at the screen's shape: 7680 x 2160 for a 32:9 screen at the 4K output, twice the pixels the pool
   was scaled for, or the game crashes as Kokiri Forest loads, a null pointer or "texture handle ids -1");
   Castle Town's guard-house conversation/camera crashes with 305 MB at 2560 x 1440 and passes with 512 MB.
   Keep at least 512 MB by default; larger scaled pools and an explicit HOS_RT_POOL_MB=<MB> still win. An output with more pixels
   than 3840 x 2160 (a size of the player's own, up to 7680 x 2160's pixels: hos_output_parse) keeps its pool to 900 MB:
   5120 x 2880 scales to 1220 MB and 7680 x 2160 to about 1373 MB, and 1220 and 1000 MB both failed the game's own reservation
   at boot; at 900 MB 5120 x 2880 boots and plays with the 3D at the full size. 7680 x 2160 uses that same 900 MB. */
/* (issue 2274) The sun's shadow size past 3072 the pool has room for (game/mods/shadows, host/shadow_res.h): Highest's
   for the picture's shape (none at 16:9 and narrower, the game's 3072; 4512 at 21:9, 5120 at 32:9), or HOS_SHADOW_RES's; 0 none. Set with the pool's size. */
volatile uint32_t hos_shadow_res_granted;
uint64_t hos_rt_pool_size(uint64_t game) {
    const char *e = getenv("HOS_RT_POOL_MB");
    extern volatile uint64_t hos_wide_out;
    const uint64_t wide = hos_wide_out, wide_px = (wide >> 32) * (wide & 0xffffffffULL);
    uint64_t px = (uint64_t)hos_output_size(0) * hos_output_size(1);
    if (wide_px > px) px = wide_px;
    const uint64_t scaled = px > 2560 * 1440 ? (game * px / (2560 * 1440) + 0xfffff) & ~0xfffffULL : game;
    const uint64_t minimum = 512ULL << 20, most = 900ULL << 20;
    const int big = (uint64_t)hos_output_size(0) * hos_output_size(1) > 3840ULL * 2160;
    const uint64_t pool = e ? strtoull(e, NULL, 0) << 20 : scaled < minimum ? minimum : big && scaled > most ? most : scaled;
    /* (issue 2274) Room for the sun's larger shadow map: HOS_SHADOW_RES's size, or Highest's for the picture's shape; an
       explicit HOS_RT_POOL_MB is taken as it is, and the wide size only while the pool stays within the 900 MB most */
    const int forced = game_shadow_res_switch(getenv("HOS_SHADOW_RES"));
    uint32_t sun = forced > 0 ? (uint32_t)forced : forced < 0 ? 0 : game_shadow_res_wide((uint32_t)wide, (uint32_t)(wide >> 32));
    uint64_t extra = e || !sun ? 0 : hos_shadow_res_extra(sun);
    if (forced == 0 && (e || (extra && pool + extra > most))) sun = 0, extra = 0;
    hos_shadow_res_granted = sun > HOS_SHADOW_RES_GAME ? sun : 0;
    const uint64_t v = pool + extra;
    static int logged;
    if (!logged++ && extra)
        hos_log("applet: render target pool %llu MB (the game's %llu MB; %llu MB for the sun's %u shadows)", (unsigned long long)(v >> 20),
                (unsigned long long)(game >> 20), (unsigned long long)(extra >> 20), hos_shadow_res_granted);
    else if (logged == 1) hos_log("applet: render target pool %llu MB (the game's %llu MB)", (unsigned long long)(v >> 20), (unsigned long long)(game >> 20));
    return v;
}
HLE(_ZN2nn2oe16GetOperationModeEv) { RET(handheld() ? 0 : 1); }     /* OperationMode_Handheld / _Console (docked) */
HLE(_ZN2nn2oe18GetPerformanceModeEv) { RET(handheld() ? 0 : 1); }   /* PerformanceMode_Normal / _Boost (docked) */
HLE(_ZN2nn2oe20GetCurrentFocusStateEv) { RET(1); }    /* FocusState_InFocus */
HLE(_ZN2nn2oe25GetProgramTotalActiveTimeEv) { RET(hos_now_ns() - boot_ns); }
HLE(_ZN2nn2oe24GetExpectedVolumeBalanceEPfS1_) {
    float one = 1.0f;
    memcpy(GP(ARG(0)), &one, 4);
    memcpy(GP(ARG(1)), &one, 4);
}
HLE(_ZN2nn2oe24SetExpectedVolumeBalanceEff) {}
HLE(_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE) {}
HLE(_ZN2nn2oe20SetFocusHandlingModeENS0_17FocusHandlingModeE) {}
HLE(_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi) {}
HLE(_ZN2nn2oe42SetOperationModeChangedNotificationEnabledEb) {}
HLE(_ZN2nn2oe44SetPerformanceModeChangedNotificationEnabledEb) {}
HLE(_ZN2nn2oe28SetResumeNotificationEnabledEb) {}
HLE(_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb) {}
/* No system notifications ever arrive: TryPop says none, Pop waits forever (as it would on a quiet console). */
extern void nvn_output_preview_poll(Ctx *c);
HLE(_ZN2nn2oe25TryPopNotificationMessageEPj) {
    nvn_output_preview_poll(c);
    RET(0);
}
HLE(_ZN2nn2oe22PopNotificationMessageEv) { for (;;) hos_sleep_ns(1000000000LL); }

/* ---- nn::account: one user ------------------------------------------------------------------------------------ */
static const uint64_t user_uid[2] = {0x0000000000000001ULL, 0x5a3c9e1f0b7d2468ULL};
HLE(_ZN2nn7account10InitializeEv) {}
/* TryOpenPreselectedUser(UserHandle*) -> bool. A handle is three words; ours carries the uid. */
HLE(_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE) {
    G64(ARG(0)) = user_uid[0];
    G64(ARG(0) + 8) = user_uid[1];
    G64(ARG(0) + 16) = 1;
    RET(1);
}
HLE(_ZN2nn7account9CloseUserERKNS0_10UserHandleE) {}
/* GetUserId(Uid*, UserHandle const&) -> Result */
HLE(_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE) {
    G64(ARG(0)) = user_uid[0];
    G64(ARG(0) + 8) = user_uid[1];
    RET(0);
}
/* GetNickname(Nickname*, Uid const&) -> Result: Nickname is char[33] */
HLE(_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE) {
    memset(GP(ARG(0)), 0, 33);
    memcpy(GP(ARG(0)), "Player", 6);
    RET(0);
}
HLE(_ZN2nn7account16GetUserExistenceEPbRKNS0_3UidE) {
    *(uint8_t *)GP(ARG(0)) = G64(ARG(1)) == user_uid[0] && G64(ARG(1) + 8) == user_uid[1];
    RET(0);
}

/* ---- nn::time: the host clock --------------------------------------------------------------------------------- */
HLE(_ZN2nn4time10InitializeEv) { RET(0); }
HLE(_ZN2nn4time8FinalizeEv) { RET(0); }
HLE(_ZN2nn4time13IsInitializedEv) { RET(1); }
/* HOS_FIXED_TIME=<POSIX seconds>: the clock starts there at boot (runs that can be compared: what the title shows
   follows the time) */
static uint64_t now_posix(void) {
    static int64_t fixed = -1;
    if (fixed < 0) fixed = getenv("HOS_FIXED_TIME") ? _atoi64(getenv("HOS_FIXED_TIME")) : 0;
    return fixed ? (uint64_t)(fixed + hos_now_ns() / 1000000000LL) : (uint64_t)time(NULL);
}
HLE(_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE) { G64(ARG(0)) = now_posix(); RET(0); }
HLE(_ZN2nn4time26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE) { G64(ARG(0)) = now_posix(); RET(0); }
/* StandardSteadyClock::now() -> time_point (std::chrono, rep int64, period seconds): one register, x0.
   (longshot) It was a 24-byte SteadyClockTimePoint written through x8; the game reads x0 and leaves x8 unset (it was 0:
   the write faulted at guest 0). MKW does not import it. */
HLE(_ZN2nn4time19StandardSteadyClock3nowEv) { RET((uint64_t)(hos_now_ns() / 1000000000LL)); }

/* (longshot) nn::socket::detail::Poll(pollfd* fds, unsigned long n, int timeout_ms): offline, no descriptor is ever
   ready. The game's gRPC poll engine (nn.npln.GrpcDispatcher) calls it through a function pointer, past the socket
   imports the runtime stubs, and the SDK's own Poll aborted on the uninitialized socket layer. It waits out the
   timeout (an infinite one in 50 ms steps, which the poll loop takes as a spurious wake) and reports a timeout. */
static void socket_poll(Ctx *c) {
    const uint64_t fds = ARG(0), n = ARG(1);
    const int timeout = (int)ARG(2);
    const uint64_t m = n < 4096 ? n : 4096;
    if (fds && hos_guest_range(fds, 8 * m))   /* (longshot: the descriptors in guest memory) */
        for (uint64_t i = 0; i < m; i++) *(uint16_t *)GP(fds + 8 * i + 6) = 0;   /* revents */
    if (timeout != 0) {
        const int away = hos_vcore_away();
        hos_sleep_ns((int64_t)(timeout < 0 || timeout > 50 ? 50 : timeout) * 1000000);
        if (away) hos_vcore_back();
    }
    RET(0);
}
HLE(_ZN2nn6socket6detail4PollEP6pollfdmi) { socket_poll(c); }
HLE(_ZN2nn6socket6detail4PollEPNS0_6PollFdEmi) { socket_poll(c); }

/* (longshot) nn::account::EnsureNetworkServiceAccountIdTokenCacheAsync(AsyncContext*, UserHandle const&): offline,
   so no network service account. The generic stub's 0 said the task started, and the game's npln worker (main
   0x8214eac0) then waited on the AsyncContext nothing had set up. This failure (account module 124, description
   280) takes the game's error branch right after the call. */
HLE(_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE) {
    RET(124 | (280 << 9));
}

/* (longshot) nn::nsd::GetEnvironmentIdentifier(EnvironmentIdentifier* out): char[8]; retail units say "lp1".
   the game (main 0x8243f490) only checks for a "t-" test prefix. Left to the SDK it asks the nsd service over HIPC. */
HLE(_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE) {
    if (ARG(0)) { memset(GP(ARG(0)), 0, 8); memcpy(GP(ARG(0)), "lp1", 3); }
}

static void calendar(uint64_t out, uint64_t info, int64_t posix, int local) {
    time_t t = (time_t)posix;
    struct tm tmv = {0};   /* (longshot: a time the C library cannot convert left it as the stack had it) */
    if (local) localtime_s(&tmv, &t); else gmtime_s(&tmv, &t);
    /* CalendarTime { s16 year; s8 month, day, hour, minute, second; pad } */
    uint8_t ct[8] = {0};
    int16_t year = (int16_t)(tmv.tm_year + 1900);
    memcpy(ct, &year, 2);
    ct[2] = (uint8_t)(tmv.tm_mon + 1); ct[3] = (uint8_t)tmv.tm_mday; ct[4] = (uint8_t)tmv.tm_hour;
    ct[5] = (uint8_t)tmv.tm_min; ct[6] = (uint8_t)tmv.tm_sec;
    memcpy(GP(out), ct, 8);
    if (info) {   /* CalendarAdditionalInfo { s32 dayOfWeek, dayOfYear; char tz[8]; s32 isDst; s32 utcOffset } */
        memset(GP(info), 0, 0x18);
        G32(info) = (uint32_t)tmv.tm_wday;
        G32(info + 4) = (uint32_t)tmv.tm_yday;
        memcpy(GP(info + 8), "UTC", 3);
    }
}
/* ToCalendarTime(CalendarTime*, CalendarAdditionalInfo*, PosixTime const&) -> Result */
HLE(_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE) {
    calendar(ARG(0), ARG(1), (int64_t)G64(ARG(2)), 1);
    RET(0);
}
/* ToCalendarTimeInUtc(PosixTime const&) -> CalendarTime (8 bytes, in x0) */
HLE(_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE) {
    static _Thread_local uint64_t tmp;
    if (!tmp) tmp = hos_sys_alloc(8, 8);
    calendar(tmp, 0, (int64_t)G64(ARG(0)), 0);
    RET(G64(tmp));
}
/* ToPosixTimeFromUtc(CalendarTime const&) -> PosixTime */
HLE(_ZN2nn4time18ToPosixTimeFromUtcERKNS0_12CalendarTimeE) {
    uint8_t ct[8];
    memcpy(ct, GP(ARG(0)), 8);
    struct tm tmv = {0};
    int16_t year;
    memcpy(&year, ct, 2);
    tmv.tm_year = year - 1900; tmv.tm_mon = ct[2] - 1; tmv.tm_mday = ct[3];
    tmv.tm_hour = ct[4]; tmv.tm_min = ct[5]; tmv.tm_sec = ct[6];
    RET((uint64_t)_mkgmtime(&tmv));
}
/* ClockSnapshot: an opaque 0xD0-byte record; ours holds the POSIX time at +0 */
HLE(_ZN2nn4time13ClockSnapshotC1Ev) { memset(GP(ARG(0)), 0, 0xD0); }
HLE(_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_) {
    memset(GP(ARG(0)), 0, 0xD0);
    G64(ARG(0)) = now_posix();
    RET(0);
}
/* CalculateSpanBetween(TimeSpan*, ClockSnapshot const& a, ClockSnapshot const& b) -> Result */
HLE(_ZN2nn4time20CalculateSpanBetweenEPNS_8TimeSpanERKNS0_13ClockSnapshotES5_) {
    G64(ARG(0)) = (uint64_t)(((int64_t)G64(ARG(2)) - (int64_t)G64(ARG(1))) * 1000000000LL);
    RET(0);
}
HLE(_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_) { RET(0); }

/* ---- nn::pl: system shared fonts. We have none; report an empty one, loaded. ------------------------------------ */
static uint64_t empty_font;
HLE(_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE) { RET(1); }   /* SharedFontLoadState_Loaded */
HLE(_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE) {
    if (!empty_font) empty_font = hos_sys_alloc(0x1000, 0x1000);
    RET(empty_font);
}
HLE(_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE) { RET(0); }

/* ---- nn::err ------------------------------------------------------------------------------------------------- */
HLE(_ZN2nn3err9ShowErrorENS_6ResultE) { hos_log("err: the game shows error %#x (module %u, description %u)", (uint32_t)ARG(0),
                                                (uint32_t)ARG(0) & 0x1FF, ((uint32_t)ARG(0) >> 9) & 0x1FFF); }

/* ---- nn::prepo: play reports. The PlayReport builder (Add*, SetEventId) is the SDK's own code; saving one would
   send it to the prepo service. Reports are dropped. ---------------------------------------------------------- */
HLE(_ZN2nn5prepo10PlayReport4SaveEv) { RET(0); }
HLE(_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE) { RET(0); }
/* (longshot) PlayReport::Send(Uid const&), SDK 22's: kept nowhere, as Save. Left to the SDK it opened the prepo
   service through sm: and aborted on the empty reply (the game's PlayReporter thread, ~5 minutes into a game). */
HLE(_ZN2nn5prepo10PlayReport4SendERKNS_7account3UidE) { RET(0); }
/* (longshot) prepo::AsyncContext: the report "sent" at once. GetCompletionEvent(SystemEvent* out) gives an event
   already signaled (the SDK's own aborted on the context the empty IPC reply left), GetResult success. */
void hos_system_event_init(uint64_t key, int autoclear);   /* nn_os_sync.c */
void hos_system_event_signal(uint64_t key);
HLE(_ZN2nn5prepo12AsyncContext18GetCompletionEventEPNS_2os11SystemEventE) {
    if (ARG(1)) {
        hos_system_event_init(ARG(1), 0);
        hos_system_event_signal(ARG(1));
    }
    RET(0);
}
HLE(_ZN2nn5prepo12AsyncContext9GetResultEv) { RET(0); }
HLE(_ZN2nn5prepo12AsyncContextD1Ev) {}

/* ---- (mkw-recomp) MKW's account and oe calls TOTK never made: the one user, offline ------------------------- */
/* ListAllUsers(int* count, Uid* out, int max) -> Result */
HLE(_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi) {
    const int n = (int)ARG(2) > 0 ? 1 : 0;
    if (n && ARG(1)) {
        G64(ARG(1)) = user_uid[0];
        G64(ARG(1) + 8) = user_uid[1];
    }
    if (ARG(0)) G32(ARG(0)) = (uint32_t)n;
    RET(0);
}
/* OpenUser(UserHandle*, Uid const&) -> Result */
HLE(_ZN2nn7account8OpenUserEPNS0_10UserHandleERKNS0_3UidE) {
    G64(ARG(0)) = G64(ARG(1));
    G64(ARG(0) + 8) = G64(ARG(1) + 8);
    G64(ARG(0) + 16) = 0;
    RET(0);
}
/* the network service account: not available (the game stays offline) */
HLE(_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE) {
    *(uint8_t *)GP(ARG(0)) = 0;
    RET(0);
}
HLE(_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE) { RET(0x7C7C); }   /* (an account error) */
HLE(_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE) {
    G64(ARG(0)) = 0;
    RET(0x7C7C);
}
/* nn::oe::GetCurrentGraphicsScale() -> a tier in w0, which the game sizes its frame by (0 x1, 1 x0.8, 2 x0.667: hos_output_parse) */
HLE(_ZN2nn2oe23GetCurrentGraphicsScaleEv) {
    /* (longshot) HOS_GRAPHICS_SCALE=<f>: another scale, a test of whether the game sizes its picture by it (4K, issue 68) */
    static float scale = 0;
    static volatile LONG told;
    if (scale == 0) scale = getenv("HOS_GRAPHICS_SCALE") ? (float)atof(getenv("HOS_GRAPHICS_SCALE")) : 1.0f;
    if (scale <= 0) scale = 1.0f;
    if (InterlockedIncrement(&told) <= 3) hos_log("oe: GetCurrentGraphicsScale -> %.2f", scale);
    const float one = scale;
    uint32_t bits;
    memcpy(&bits, &one, 4);
    c->vreg[0][0] = bits, c->vreg[0][1] = 0;
    c->x[0] = output_mode() ? 0 : 1;   /* (the tier, w0: 0 for a size chosen or the default, 1 for 2048x1152 and the handheld profile) */
}
HLE(_ZN2nn2oe42SetGraphicsScaleChangedNotificationEnabledEb) {}
HLE(_ZN2nn2oe31EnterExitRequestHandlingSectionEv) {}
HLE(_ZN2nn2oe31LeaveExitRequestHandlingSectionEv) {}
HLE(_ZN2nn2oe15EnableRecordingEv) {}
HLE(_ZN2nn2oe16DisableRecordingEv) {}
HLE(_ZN2nn2oe16EnableScreenShotEv) {}
HLE(_ZN2nn2oe17DisableScreenShotEv) {}
/* GetDisplayVersion(DisplayVersion*): a 16-byte string */
HLE(_ZN2nn2oe17GetDisplayVersionEPNS0_14DisplayVersionE) {
    memset(GP(ARG(0)), 0, 16);
    memcpy(GP(ARG(0)), "1.8.0", 5);
}
/* nn::camera::sdk::CreateCameraContext(gsdrv::UniqueNativeHandle*) -> Result: no camera (GameChat's video), so the
   game does not open the camera service through a handle it never got */
HLE(_ZN2nn6camera3sdk19CreateCameraContextEPNS_5gsdrv18UniqueNativeHandleE) {
    /* the game aborts unless this succeeds: a session handle that hos_svc.c's SendSyncRequest answers generically */
    if (ARG(0)) G32(ARG(0)) = 0xC0FE0001u;
    RET(0);
}
/* StandardNetworkSystemClock::IsAccuracySufficient(): offline, so no (the lifted SDK version aborted, with no time
   service session) */
HLE(_ZN2nn4time26StandardNetworkSystemClock20IsAccuracySufficientEv) { RET(0); }

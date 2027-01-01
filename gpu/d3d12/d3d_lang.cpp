// (longshot) The languages on this back end: the lists of the Game language and Menu language rows, and the menu's language now, which
// the game side looks its texts up in. The lists and the rule (Auto: the language the game runs in) are the Vulkan back end's,
// gpu/vk/vk_lang.cpp, built in here too (build.py SHARED_VK).
//
// The letters of Chinese, Japanese and Korean: the game side draws them from Windows' own fonts (game/crates/ui/src/text.rs CJK_FONTS),
// which an app on a console may not be allowed to read. Without one a menu in that language would be boxes. So the language is given
// only once its letters are known to be there (language_letters): Windows' font, else the game's own for that script, from the player's
// files and in memory only, handed to the game side. With neither the menu stays in English, and the log says so.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../vk/vk_game_font.h"
#include "../vk/vk_lang.h"
#include "d3d_retry.h"
#include "d3d_settings.h"

namespace d3d {
void logf(const char* fmt, ...);
namespace i18n = mkwvk::i18n;
namespace {
/// A script the built-in fonts have no letter of
struct Script {
    const char* lang;      // (vk_lang.h lang_code)
    const char* system;    // (the game side's font for it, in Windows' folder)
    const char* game;      // (the game's by name, as vk_paint.cpp kScriptFonts; null for Japanese, whose own is a subset)
    const char* letters;   // (the 40 that the menu's texts in it use most: a font without one of them is not taken)
};
constexpr Script kScripts[] = {
    {"ja", "YuGothM.ttc", nullptr, ""},
    {"ko", "malgun.ttf", "AsiaKKRST-L", "다니이는에가로임지을의시게를하스드기모면습서트레합리정도그고은있입자용작수프러동"},
    {"zh-Hans", "msyh.ttc", "FZLTHB", "的游戏时在动和用生以模启面显自按可上会帧行更度示开为设置器有下率中画保标手不或一"},
    {"zh-Hant", "msjh.ttc", "DFPT_C8", "的遊動戲時在用和度啟畫以生示模面設可上會顯更按行選為器開定自格中新一有下效不或鍵"},
};
constexpr int kScriptCount = sizeof kScripts / sizeof kScripts[0];
constexpr size_t kMostFont = 24u << 20;   // (a game font larger than this is not taken: the game side keeps its bytes three times)
std::atomic<uint8_t> letters_of[kScriptCount];   // (0 not looked for yet, 1 there, 2 missing)

int script_of(const char* lang) {
    for (int i = 0; i < kScriptCount; i++)
        if (!strcmp(kScripts[i].lang, lang)) return i;
    return -1;
}
/// Whether the game side can read this font of Windows' (by the same path, and a font by its first bytes)
bool system_font(const char* file) {
    const char* w = getenv("WINDIR");
    FILE* f = fopen((std::string(w && *w ? w : "C:\\Windows") + "\\Fonts\\" + file).c_str(), "rb");
    if (!f) return false;
    unsigned char tag[4] = {};
    const bool read = fread(tag, 1, 4, f) == 4;
    fclose(f);
    return read && (!memcmp(tag, "ttcf", 4) || !memcmp(tag, "OTTO", 4) || !memcmp(tag, "\0\1\0\0", 4));
}
/// Whether a font draws all of these letters, and has a family name (the game side takes no font without one)
bool draws(const std::vector<unsigned char>& font, const char* letters) {
    stbtt_fontinfo info;
    const int at = font.size() < 12 ? -1 : stbtt_GetFontOffsetForIndex(font.data(), 0);
    if (at < 0 || !stbtt_InitFont(&info, font.data(), at)) return false;
    for (const unsigned char* p = (const unsigned char*)letters; *p; p += 3)   // (each of three bytes, as all of kScripts' are)
        if (!stbtt_FindGlyphIndex(&info, (p[0] & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F))) return false;
    const auto u16 = [&](size_t o) { return o + 2 <= font.size() ? font[o] << 8 | font[o + 1] : 0; };
    const size_t name = stbtt__find_table((unsigned char*)font.data(), (stbtt_uint32)at, "name");
    for (int i = 0, n = name ? u16(name + 2) : 0; i < n; i++)
        if (const int id = u16(name + 6 + 12 * (size_t)i + 6); (id == 1 || id == 16) && u16(name + 6 + 12 * (size_t)i + 8)) return true;
    return false;
}
}  // namespace

void language_letters(const GameFont& game_font, const GiveFont& give) {
    if (!mkwvk::settings_start_ready()) return;
    const int s = script_of(i18n::lang_code());
    if (s < 0 || letters_of[s].load(std::memory_order_relaxed)) return;
    const Script& script = kScripts[s];
    const char* from = nullptr;
    if (system_font(script.system)) from = script.system;
    else if (script.game) {
        const std::vector<unsigned char> font = game_font(script.game);
        if (!font.empty() && font.size() <= kMostFont && draws(font, script.letters) && memory_there(4 * font.size(), 0))
            give(font.data(), font.size()), from = script.game;
    }
    if (from) logf("d3d12: the menu's letters for %s: %s", script.lang, from);
    else logf("d3d12: no font with the letters of %s can be read here: the menu stays in English", script.lang);
    letters_of[s].store(from ? 1 : 2, std::memory_order_release);
}

void languages_caps(LsCapabilities* out) {
    out->n_menu_langs = out->n_game_langs = 0;   // (by their own names: the Menu language's after Auto)
    for (int i = 0; i < i18n::lang_count() && out->n_menu_langs < LS_CAPS_LANGS; i++)
        snprintf(out->menu_langs[out->n_menu_langs++], LS_CAPS_NAME_BYTES, "%s", i18n::lang_name(i));
    for (int i = 0; i < i18n::game_lang_count() && out->n_game_langs < LS_CAPS_LANGS; i++)
        snprintf(out->game_langs[out->n_game_langs++], LS_CAPS_NAME_BYTES, "%s", i18n::game_lang_name(i));
}

void language_status(LsRendererStatus* out) {
    // (not before the settings are here: Auto's answer is kept for the run, and with none it would be English)
    if (!mkwvk::settings_start_ready()) return;
    const char* lang = i18n::lang_code();
    const int s = script_of(lang);
    if (s >= 0 && letters_of[s].load(std::memory_order_acquire) != 1) lang = "en";
    snprintf(out->menu_lang, sizeof out->menu_lang, "%s", lang);
}

}  // namespace d3d

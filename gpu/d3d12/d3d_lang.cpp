// (longshot) The languages on this back end: the lists of the Game language and Menu language rows, and the menu's language now, which
// the game side looks its texts up in. The lists and the rule (Auto: the language the game runs in) are the Vulkan back end's,
// gpu/vk/vk_lang.cpp, built in here too (build.py SHARED_VK).
#include <cstdio>

#include "../vk/vk_lang.h"
#include "d3d_settings.h"

namespace d3d {
namespace i18n = mkwvk::i18n;

void languages_caps(LsCapabilities* out) {
    out->n_menu_langs = out->n_game_langs = 0;   // (by their own names: the Menu language's after Auto)
    for (int i = 0; i < i18n::lang_count() && out->n_menu_langs < LS_CAPS_LANGS; i++)
        snprintf(out->menu_langs[out->n_menu_langs++], LS_CAPS_NAME_BYTES, "%s", i18n::lang_name(i));
    for (int i = 0; i < i18n::game_lang_count() && out->n_game_langs < LS_CAPS_LANGS; i++)
        snprintf(out->game_langs[out->n_game_langs++], LS_CAPS_NAME_BYTES, "%s", i18n::game_lang_name(i));
}

void language_status(LsRendererStatus* out) {
    // (not before the settings are here: Auto's answer is kept for the run, and with none it would be English)
    if (mkwvk::settings_start_ready()) snprintf(out->menu_lang, sizeof out->menu_lang, "%s", i18n::lang_code());
}

}  // namespace d3d

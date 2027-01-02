// The launcher's own words in the player's language. English is what the code says; the others stand here beside it. What has no line here
// (the log's messages for a report, a tool's own words) stays English. Portable C++ (no WinRT), so a PC test checks it (xbox/app/test).
#pragma once
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace longshot_xbox {

/// The languages, in the order of Words::in, each by its own name. Latin letters alone: no other is known to be in the console's font.
struct LauncherLanguage {
    const char *code, *name;
};
inline constexpr std::array<LauncherLanguage, 7> kLauncherLanguages{{
    {"en", "English"}, {"de", "Deutsch"}, {"es", "Español"}, {"fr", "Français"}, {"it", "Italiano"}, {"pl", "Polski"}, {"pt", "Português (Brasil)"}}};

/// A text, and the same in each language. A `%` is what the code puts in there: a size, a folder, a version.
struct Words {
    const char* en;
    const char* in[6];
};

inline const std::vector<Words>& launcher_words();   // (launcher_words_table.h)

/// Which language: `choice` (launcher.ini's, "" for the console's own), and the console's languages ("de-AT"), the first wanted most.
inline int launcher_language(const std::string& choice, const std::vector<std::string>& console) {
    for (size_t i = 0; i < kLauncherLanguages.size(); ++i)
        if (choice == kLauncherLanguages[i].code) return int(i);
    for (const std::string& c : console)
        for (size_t i = 0; i < kLauncherLanguages.size(); ++i)
            if (c.substr(0, 2) == kLauncherLanguages[i].code && (c.size() == 2 || c[2] == '-')) return int(i);
    return 0;
}

/// A choice as the row shows it.
inline const char* launcher_language_name(const std::string& choice) {
    for (const LauncherLanguage& l : kLauncherLanguages)
        if (choice == l.code) return l.name;
    return "As the console";
}

/// What stands at the `%` of `form` in `text`; whether the text has that form.
inline bool fits_form(std::string_view text, std::string_view form, std::vector<std::string_view>& slots) {
    slots.clear();
    size_t cut = form.find('%');
    if (cut == form.npos) return text == form;
    if (text.substr(0, cut) != form.substr(0, cut)) return false;
    text.remove_prefix(cut), form.remove_prefix(cut + 1);
    for (;;) {
        cut = form.find('%');
        const std::string_view next = form.substr(0, cut);
        // (the last words end the text: a folder's name may hold them too)
        const size_t at = cut != form.npos ? text.find(next) : text.size() >= next.size() && text.ends_with(next) ? text.size() - next.size() : text.npos;
        if (at == text.npos) return false;
        slots.push_back(text.substr(0, at));
        if (cut == form.npos) return true;
        text.remove_prefix(at + next.size()), form.remove_prefix(cut + 1);
    }
}

/// `text` in the language (its place in kLauncherLanguages), or as it is. "<  Auto  >": a row's value between its arrows.
inline std::string in_language(int language, const std::string& text) {
    if (language <= 0 || language >= int(kLauncherLanguages.size()) || text.empty()) return text;
    static const auto sorted = [] {
        std::pair<std::unordered_map<std::string_view, const Words*>, std::vector<const Words*>> s;
        for (const Words& w : launcher_words())
            if (std::string_view(w.en).find('%') == std::string_view::npos) s.first.emplace(w.en, &w);
            else s.second.push_back(&w);
        return s;
    }();
    if (text.size() > 6 && text.rfind("<  ", 0) == 0 && text.ends_with("  >")) return "<  " + in_language(language, text.substr(3, text.size() - 6)) + "  >";
    if (const auto it = sorted.first.find(text); it != sorted.first.end()) return it->second->in[language - 1];
    std::vector<std::string_view> slots;
    for (const Words* w : sorted.second) {
        if (!fits_form(text, w->en, slots)) continue;
        std::string out;
        size_t slot = 0;
        for (const char* c = w->in[language - 1]; *c; ++c)
            if (*c == '%' && slot < slots.size()) out += slots[slot++];
            else out += *c;
        return out;
    }
    return text;
}

/// Capitals for a heading: ASCII's, and those of the languages above (Latin-1, and Latin Extended-A by its pairs).
inline std::string upper_words(std::string s) {
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = s[i], d = i + 1 < s.size() ? s[i + 1] : 0;
        if (c >= 'a' && c <= 'z') s[i] = char(c - 32);
        else if (c == 0xC3 && d >= 0xA0 && d <= 0xBE && d != 0xB7) s[++i] = char(d - 32);
        else if ((c == 0xC4 && (d == 0x85 || d == 0x87 || d == 0x99)) || (c == 0xC5 && (d == 0x9B || d == 0x93))) s[++i] = char(d - 1);   // (ą ć ę ś œ)
        else if (c == 0xC5 && (d == 0x82 || d == 0x84 || d == 0xBA || d == 0xBC)) s[++i] = char(d - 1);                                     // (ł ń ź ż)
        else if (c >= 0xC2 && c < 0xE0) ++i;
    }
    return s;
}

}  // namespace longshot_xbox

#include "launcher_words_table.h"

// What each version brought, in a few plain lines: the launcher's What's new tab, which needs no network. The newest first. A version's first
// line in xbox/RELEASE.md has its entry here (tests/test_launcher_words.py). Portable C++ (no WinRT).
#pragma once
#include <string>
#include <vector>

#include "whats_new_words.h"

namespace longshot_xbox {

struct Version {
    const char *number, *date, *headline;
    std::vector<const char*> brought;
};

inline const std::vector<Version>& whats_new() {
    static const std::vector<Version> all = {
        {"4.5.3", "January 2027", "Talking no longer closes the game, saves that would not open",
         {"The game should no longer close while you talk, above all to the princess in the castle. Press Update: the fix is in the game itself.",
          "Play asks first when another version built your game: press Update. Such a game could close as your save loads.",
          "Build and Update make the shaders and pipelines too, so Precompile has no row of its own. Recompile pipelines is on the Advanced tab.",
          "Warm up, under Play, is there only while your console has no pipelines saved. It makes what you have met in play first.",
          "Record gameplay, in the game's menu under Gameplay: a video with sound on your drive, in Longshot, videos. Press Update first.",
          "A step of the picture that was left out in five of every six pictures is drawn now, as on a PC.",
          "This tab is in the launcher's language too.",
          "Update on a nightly looks for the newest nightly. It always told of the newest stable version. A stable version still looks for the newest stable."}},
        {"4.5.2", "2 January 2027", "The launcher in your language, and this tab",
         {"The launcher speaks German, Spanish, French, Italian, Polish and Brazilian Portuguese: Advanced tab, Launcher language. At first it follows the console.",
          "This tab: what each version brought.",
          "Precompile makes the shaders of about one in ten shared pipelines that it used to skip, and no longer those the game never uses. Run it once more.",
          "Less work for each picture: the renderer asks Windows about memory less often, and makes fewer new shadow maps."}},
        {"4.5.1", "2 January 2027", "The build's last step, and a quicker Precompile",
         {"The linker, the last long step of Build and Update, should no longer stand still for good. If it does, the next one starts by itself after about two minutes.",
          "A file the linker could not open no longer makes YeetShot compile all 623 files again.",
          "Precompile goes on with the quick shaders while a slow one is made. It waited for each of them before."}},
        {"4.5.0", "2 January 2027", "White ground, black flashes, things that do not load",
         {"Too bright ground and pitch black shadows: the light images find room first, and a missing one counts as light, not as darkness.",
          "Invisible blocks and missing ground: the large shaders Precompile made are no longer thrown away when the memory is full.",
          "Textures that never loaded are shown blurred until there is room for them.",
          "An update should keep the shaders your console has made.",
          "The white haze over fog, sky and ground should be gone.",
          "For testing, off until you turn them on: Occlusion culling and Ground tiles."}},
        {"4.4.0", "1 January 2027", "Hyrule Field, shared pipelines, best settings",
         {"Less work in Hyrule Field on a Series S: a large block of memory is copied in parts, not for every draw.",
          "Large shaders no longer wait for ever, and a new one no longer stops the picture for 5 seconds when the memory is full.",
          "Share pipelines: send yours in issue 60, and Precompile makes them for everybody.",
          "Recommended: one button for the best settings.",
          "A fault fixed that could close the game while it reads a sign.",
          "Optimise ROMFS no longer makes wrong textures. Make a copy from before this version again."}},
        {"4.3.0", "31 December 2026", "A benchmark, fewer crashes, a build that finishes",
         {"A benchmark in the game's menu that plays by itself in five areas and puts your saves back.",
          "Trees have their leaves.",
          "A missing shadow map means no shadow, not darkness: fewer black flashes.",
          "No large shader is started when the memory is nearly full, which closed the game.",
          "Shaders have as much stack memory as on a PC: a cause of crashes without a word.",
          "Build says how far it is, and a slow USB drive gets its time.",
          "Precompile makes most of what the game draws with, not only 240 pipelines."}},
        {"4.2.0", "30 December 2026", "More made ready before you play",
         {"Small shaders no longer queue behind a stuck one, and the picture no longer waits without end.",
          "Precompile tests once whether your console can save pipelines.",
          "Loading an area takes up to 320 MB less on a Series S.",
          "A pop-up after a crash says why, as far as the logs show, and saves a report."}},
        {"4.1.0", "29 December 2026", "Precompile, a sharper picture, AMD FSR 3.1",
         {"Precompile: shaders and slow pipelines are made before you play.",
          "AMD FSR 3.1 and its frame generation can be chosen.",
          "The colours in play are right, and the sun's shadows have twice the detail.",
          "A shader that stops the graphics driver is left out at the next start: fewer black or frozen pictures."}},
        {"4.0", "19 to 29 December 2026", "The first versions",
         {"The game is built on the console itself, in place of a PC.",
          "Optimise ROMFS, the Update row, the overlay, the Game language row, V-Sync, Quit and Restart.",
          "Kokiri Forest, missing text and the lost graphics device: the first fixes from players' logs."}},
    };
    return all;
}

/// A version's lines as one text, in the language.
inline std::string brought_text(const Version& v, int language = 0) {
    std::string s;
    for (const char* line : v.brought) s += (s.empty() ? std::string() : std::string("\n\n")) + "\xE2\x80\xA2  " + news_in_language(language, line);
    return s;
}

}  // namespace longshot_xbox

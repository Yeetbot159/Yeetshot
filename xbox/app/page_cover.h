// When the menu gives its graphics back: under the game's picture nothing of it shows, and its device, picture, fonts and
// brushes are memory the game can use. No Windows here: xbox/app/test/test_app.cpp runs it.
#pragma once
#include <cstdint>

namespace longshot_xbox {

class PageCover {
public:
    enum class Do { nothing, let_go, take_back };
    // (milliseconds) covered: the game's picture is up. needed: the page has something to say, or no game runs
    Do step(uint64_t now, bool covered, bool needed) {
        if (covered != covered_) covered_ = covered, since_ = now;
        if (!gone_ && covered && now - since_ >= kLetGo) return gone_ = true, Do::let_go;
        // (a new size of the game's picture has it away for a moment: not made anew for that)
        if (gone_ && !covered && (needed || now - since_ >= kBack)) return gone_ = false, Do::take_back;
        return Do::nothing;
    }
    bool gone() const { return gone_; }

private:
    static constexpr uint64_t kLetGo = 3000, kBack = 2000;
    uint64_t since_ = 0;
    bool covered_ = false, gone_ = false;
};

}  // namespace longshot_xbox

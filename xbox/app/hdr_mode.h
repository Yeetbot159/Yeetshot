// The TV's HDR10 mode as the renderer asks for it (dcomp_shim.h HdrScreen): which of the TV's modes that is, and which of the
// console's answers counts. Portable, for tests/test_d3d12_hdr.py: platform.cpp asks the console.
#pragma once
#include <cmath>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

#include "dcomp_shim.h"

namespace longshot_xbox::hdr {

using dcomp::HdrScreen;

/// A mode of the TV (HdmiDisplayMode): bt2020 its colours Rec. 2020's, pq whether it takes the HDR10 curve (SMPTE ST 2084)
struct Mode {
    uint32_t width = 0, height = 0;
    double hz = 0;
    bool bt2020 = false, pq = false;
};

/// The HDR10 mode that is the one now in all else, its index; -1: the TV has none. The size and the refresh stay: another would
/// be another picture, and the game paces itself by it
inline int pick(const std::vector<Mode>& modes, const Mode& now) {
    for (size_t i = 0; i < modes.size(); i++) {
        const Mode& m = modes[i];
        if (m.bt2020 && m.pq && m.width == now.width && m.height == now.height && std::fabs(m.hz - now.hz) < 0.01) return int(i);
    }
    return -1;
}

/// What is wanted and what the screen shows. Any thread
class Screen {
public:
    /// The renderer's wish, at each of its presents. True: it is another one, and the window's thread is to ask the console
    bool want(bool on) {
        std::lock_guard lk(mu_);
        if (closing_ || on == wanted_) return false;
        wanted_ = on;
        return true;
    }
    bool wanted() const { std::lock_guard lk(mu_); return wanted_; }
    HdrScreen now() const { std::lock_guard lk(mu_); return now_; }
    /// The app ends: nothing is wanted any more, whatever the renderer's last frames say. True: the TV is to be given back
    bool close() {
        std::lock_guard lk(mu_);
        closing_ = true;
        return std::exchange(wanted_, false);
    }
    /// The console is asked now: an answer to what was asked before no longer counts. ended() takes the number
    int asked(HdrScreen meanwhile) { std::lock_guard lk(mu_); return now_ = meanwhile, ++last_; }
    /// False: it was an old answer
    bool ended(int number, HdrScreen s) {
        std::lock_guard lk(mu_);
        if (number != last_) return false;
        return now_ = s, true;
    }

private:
    mutable std::mutex mu_;
    bool wanted_ = false, closing_ = false;
    HdrScreen now_ = HdrScreen::none;
    int last_ = 0;
};

}  // namespace longshot_xbox::hdr

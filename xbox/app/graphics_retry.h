// (longshot) The launcher's page after the graphics driver stopped: its device is made anew, and where the driver refuses that one
// too (it was, once a second for half a minute, in issue 24's log) by Windows' software device, so that the page can still say
// what to do. No Windows here: xbox/app/test/test_app.cpp runs it.
#pragma once

#include <cstdint>

namespace longshot_xbox {

class GraphicsRetry {
public:
    /// Whether to make a device now (milliseconds): at once the first time, then after 1, 2, 4 ... 30 seconds
    bool due(uint64_t now) {
        if (tries_ && now - last_ < wait_) return false;
        // (one that stood for a minute: the next loss is a new one)
        if (tries_ && now - last_ > kStood && now - last_ > 2 * wait_) tries_ = 0;
        wait_ = tries_ ? wait_ * 2 : 1000;
        if (wait_ > 30000) wait_ = 30000;
        last_ = now, tries_++;
        return true;
    }
    int tries() const { return tries_; }
    /// The software device: from the third try in a row on
    bool software() const { return tries_ > 2; }
    /// Whether to say so in the log: the first, the first software one, then every tenth
    bool say() const { return tries_ == 1 || tries_ == 3 || tries_ % 10 == 0; }

private:
    static constexpr uint64_t kStood = 60000;
    uint64_t last_ = 0, wait_ = 0;
    int tries_ = 0;
};

}  // namespace longshot_xbox

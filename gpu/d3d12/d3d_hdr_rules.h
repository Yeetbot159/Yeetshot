// (longshot) HDR10 out on this back end (d3d_hdr.cpp): the HDR rows as its pass takes them, and when the picture is HDR10. No
// Direct3D in it: tests/test_d3d12_hdr.py runs it.
#pragma once
#include <algorithm>
#include <cstdint>

#include "../../game/game.h"   // (LsSettings)

namespace d3d {

/// What the display shows, as the app says it on the console (xbox/app/dcomp_shim.h HdrScreen, the same numbers)
enum class HdrScreen : int { none, offered, asked, on, refused };
/// Why the picture stays SDR with the HDR row on, as the menu's line under it knows them (gpu/vk/vk_internal.h HdrSdrWhy)
enum HdrWhy : uint8_t { kHdrFine = 0, kHdrOsOff = 2, kHdrNoDisplay = 4 };

/// hdr_encode.comp's push constants, for the part x, y, w, h of a picture of tw x th texels. The rows' values are kept to what the
/// rows offer
struct HdrPush {
    float uv[4], white, peak, knee, mode, contrast, exposure, pad[2];
};
inline HdrPush hdr_push(const LsSettings& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t tw, uint32_t th) {
    const float u = 1.0f / (float)std::max(1u, tw), v = 1.0f / (float)std::max(1u, th);
    return {{(float)x * u, (float)y * v, (float)(x + w) * u, (float)(y + h) * v},
            (float)std::clamp((int)s.hdr_paper_white, 80, 400), (float)std::clamp((int)s.hdr_peak_brightness, 400, 4000), 0.6f, 0.0f,
            (float)std::clamp((int)s.hdr_contrast, 50, 200) / 100.0f, 1.0f, {0.0f, 0.0f}};
}

/// The HDR row, present after present. What could not be made (broken()) is not tried again until the row was Off in between
class HdrRow {
public:
    /// wanted: the row is on and nothing else stands against it. ask(want) -> HdrScreen: the display, asked for HDR10 or to leave it.
    /// not_on: the menu's line for a display that could and does not. True: the picture goes out as HDR10
    template <class Ask>
    bool present(bool wanted, HdrWhy not_on, Ask&& ask) {
        if (!wanted) broken_ = false;
        const HdrScreen s = ask(wanted && !broken_);
        offered_ = s != HdrScreen::none;
        on_ = wanted && !broken_ && s == HdrScreen::on;
        why_ = !wanted || on_ || s == HdrScreen::asked ? kHdrFine : !broken_ && s == HdrScreen::offered ? not_on : kHdrNoDisplay;
        return on_;
    }
    void broken() { broken_ = true, on_ = false, why_ = kHdrNoDisplay; }
    bool offered() const { return offered_; }
    bool on() const { return on_; }
    HdrWhy why() const { return why_; }

private:
    bool broken_ = false, offered_ = false, on_ = false;
    HdrWhy why_ = kHdrFine;
};

}  // namespace d3d

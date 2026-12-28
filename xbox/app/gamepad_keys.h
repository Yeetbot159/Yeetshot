// The controller by the window's key events, for when Windows.Gaming.Input gives nothing. The console sends every button of the
// controller to the window as a key too (VirtualKey::GamepadA and so on): it is how the launcher is used. Portable, tested by
// test/test_app.cpp.
#pragma once

#include <atomic>
#include <cstdint>

#include "../../host/uwp/uwp_platform.h"

namespace longshot_xbox {

inline constexpr unsigned kGamepadKeyFirst = 0xC3, kGamepadKeyLast = 0xDA;   // (VK_GAMEPAD_A to VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT)
inline bool is_gamepad_key(unsigned vk) { return vk >= kGamepadKeyFirst && vk <= kGamepadKeyLast; }

// The presses the launcher's page takes: a direction held goes on through the rows, any other button held is one press ("A twice"
// stops a build). Its repeats are told by the window (was_down), and by themselves: another press with no release between them, the
// window's documents not saying a controller's are told. One long after the last is a new press: its release went elsewhere
class PageKeys {
public:
    bool takes(unsigned vk, bool was_down, uint64_t now) {
        const bool direction = (vk >= 0x25 && vk <= 0x28) || (vk >= 0xCB && vk <= 0xCE) || (vk >= 0xD3 && vk <= 0xD6);
        if (vk >= 256) return !was_down;
        const bool held = down_[vk] && now - at_[vk] < 1000;
        down_[vk] = true, at_[vk] = now;
        return direction || (!was_down && !held);
    }
    void released(unsigned vk) {
        if (vk < 256) down_[vk] = false;
    }

private:
    bool down_[256]{};
    uint64_t at_[256]{};
};

// The keys held (by virtual-key code, 1 while down) as a controller's reading: a stick is all the way or at rest
inline LongshotUwpGamepad gamepad_from_keys(const volatile uint8_t* keys) {
    static constexpr struct { uint8_t vk; uint16_t button; } map[] = {
        {0xC3, 0x1000}, {0xC4, 0x2000}, {0xC5, 0x4000}, {0xC6, 0x8000},   // A B X Y
        {0xC7, 0x0200}, {0xC8, 0x0100},                                   // right shoulder, left shoulder
        {0xCB, 0x0001}, {0xCC, 0x0002}, {0xCD, 0x0004}, {0xCE, 0x0008},   // the D-pad: up, down, left, right
        {0xCF, 0x0010}, {0xD0, 0x0020}, {0xD1, 0x0040}, {0xD2, 0x0080},   // Menu, View, the sticks pressed: left, right
    };
    LongshotUwpGamepad g{};
    g.connected = 1;
    for (const auto& m : map)
        if (keys[m.vk]) g.buttons |= m.button;
    if (keys[0xC9]) g.left_trigger = 255;
    if (keys[0xCA]) g.right_trigger = 255;
    auto axis = [&](unsigned less, unsigned more) { return int16_t(32767 * (int(keys[more] != 0) - int(keys[less] != 0))); };
    g.thumb_ly = axis(0xD4, 0xD3), g.thumb_lx = axis(0xD6, 0xD5);   // (left stick: up D3, down D4, right D5, left D6)
    g.thumb_ry = axis(0xD8, 0xD7), g.thumb_rx = axis(0xDA, 0xD9);
    return g;
}

// (a stick at rest is never quite 0)
inline bool gamepad_used(const LongshotUwpGamepad& g) {
    auto pushed = [](int v) { return v > 12000 || v < -12000; };
    return g.buttons || g.left_trigger > 64 || g.right_trigger > 64 || pushed(g.thumb_lx) || pushed(g.thumb_ly) || pushed(g.thumb_rx) ||
           pushed(g.thumb_ry);
}

// Which of the two the game gets. The reader's, from the first press it shows and for good: it has the sticks' whole range. Until
// then the keys count, once a button has come as one: in slot 0, whether the reader has a controller there or none.
class GamepadSource {
public:
    void key_down(unsigned vk) {
        if (is_gamepad_key(vk)) keys_seen_ = true;
    }
    // reading: the reader's of this slot, read whether it had one. 1 and the game's in it, or 0: no controller there
    int choose(uint32_t slot, int read, LongshotUwpGamepad& reading, const volatile uint8_t* keys) {
        if (read && gamepad_used(reading)) reader_works_ = true;
        if (!slot) by_keys_ = false;
        if (reader_works_ || slot || !keys_seen_) return read;
        const LongshotUwpGamepad k = gamepad_from_keys(keys);
        if (read && !gamepad_used(k)) return 1;
        if (gamepad_used(k)) keys_played_ = true;
        reading = k;
        by_keys_ = true;
        return 1;
    }
    // The keys gave slot 0 its last reading: the console's own XInput goes before them (modules.cpp) once it shows a press, for the
    // same reason. ok: it has a controller there, in reading
    bool system_wins(bool ok, const LongshotUwpGamepad& reading) {
        if (ok && gamepad_used(reading)) system_works_ = true;
        return ok && system_works_;
    }
    bool by_keys() const { return by_keys_; }
    bool reader_works() const { return reader_works_; }
    bool keys_played() const { return keys_played_; }

private:
    std::atomic<bool> keys_seen_{false}, reader_works_{false}, keys_played_{false}, by_keys_{false}, system_works_{false};
};

inline GamepadSource g_gamepads;   // (the app's: platform.cpp fills it, modules.cpp asks it)

}  // namespace longshot_xbox

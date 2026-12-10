// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

namespace deckglide::osk {

enum class ModMode : uint8_t {
    OFF      = 0,
    ONE_SHOT = 1,
    HELD     = 2,
    LOCKED   = 3,
};

// Unified sticky / dual-role tap-vs-hold modifier state machine.
// - Keycap tap: OFF -> ONE_SHOT -> LOCKED (if double-tapped <= 350ms) -> OFF.
// - Hardware button (e.g. L1 Shift or L5 Ctrl):
//     * Holding while typing 1+ keys acts as a momentary chord (stays HELD across all keys,
//       clears cleanly to OFF on button release).
//     * Quick tap+release (<= 260ms) with zero keys typed delegates to on_keycap_tap()
//       so L1 tap = one-shot Shift and L1 double-tap = Caps Lock.
struct ModLatch {
    static constexpr int64_t kDoubleTapMs = 350;
    static constexpr int64_t kTapHoldMs   = 260;

    ModMode mode       = ModMode::OFF;
    ModMode pre_hold   = ModMode::OFF;
    bool    hw_down    = false;
    bool    chord_used = false;
    int64_t last_tap_ms = -10000;
    int64_t press_ms    = 0;
    // Last tap swallowed to suppress auto-shift (mode stays OFF). Tracked
    // separately from last_tap_ms so a second such tap within kDoubleTapMs
    // can still mean LOCKED (double-tap Caps) even under auto-capitalise.
    // Deliberately NOT cleared by reset() (mirrors last_tap_ms): the L1
    // release path resets the latch after recording a suppressed tap.
    int64_t last_suppressed_tap_ms = -10000;

    bool suppressed_tap_recent(int64_t now_ms) const {
        const int64_t d = now_ms - last_suppressed_tap_ms;
        return d >= 0 && d <= kDoubleTapMs;
    }

    bool is_active() const { return mode != ModMode::OFF; }
    bool is_locked() const { return mode == ModMode::LOCKED; }
    bool is_held()   const { return mode == ModMode::HELD; }

    void reset() {
        mode = pre_hold = ModMode::OFF;
        hw_down = chord_used = false;
    }

    void on_keycap_tap(int64_t now_ms, bool allow_lock = true) {
        if (mode == ModMode::LOCKED) {
            mode = ModMode::OFF;
        } else if (mode == ModMode::ONE_SHOT) {
            if (allow_lock && (now_ms - last_tap_ms) >= 0 && (now_ms - last_tap_ms) <= kDoubleTapMs) {
                mode = ModMode::LOCKED;
            } else {
                mode = ModMode::OFF;
            }
        } else if (mode == ModMode::HELD) {
            if (allow_lock) mode = ModMode::LOCKED;
        } else {
            mode = ModMode::ONE_SHOT;
            last_tap_ms = now_ms;
        }
    }

    void on_hw_press(int64_t now_ms) {
        if (hw_down) return;
        hw_down = true;
        chord_used = false;
        press_ms = now_ms;
        pre_hold = mode;
        mode = ModMode::HELD;
    }

    void on_hw_release(int64_t now_ms, bool allow_lock = true) {
        if (!hw_down) return;
        hw_down = false;
        if (mode == ModMode::LOCKED && pre_hold != ModMode::LOCKED) {
            // Explicitly locked while held; preserve lock
            return;
        }
        if (chord_used) {
            mode = (pre_hold == ModMode::LOCKED) ? ModMode::LOCKED : ModMode::OFF;
            return;
        }
        if ((now_ms - press_ms) >= 0 && (now_ms - press_ms) <= kTapHoldMs) {
            mode = pre_hold;
            on_keycap_tap(now_ms, allow_lock);
        } else {
            mode = (pre_hold == ModMode::LOCKED) ? ModMode::LOCKED : ModMode::OFF;
        }
    }

    // Call whenever a non-modifier key is emitted.
    void on_key_emitted() {
        if (mode == ModMode::HELD) {
            chord_used = true;
        } else if (mode == ModMode::ONE_SHOT) {
            mode = ModMode::OFF;
        }
    }
};

// Reads kernel LED sysfs to detect whether an external keyboard has CapsLock latched ON,
// preventing inverted case when deckglide-osk emits KEY_LEFTSHIFT + letter.
inline bool read_system_capslock_led() {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/leds", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.find("capslock") == std::string::npos) continue;
        std::ifstream in(entry.path() / "brightness");
        int val = 0;
        if (in && (in >> val) && val > 0) return true;
    }
    return false;
}

} // namespace deckglide::osk

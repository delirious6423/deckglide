// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

namespace deckglide {

// Clean double-tap detector: fires on release of a second clean tap within window.
class DoubleTapDetector {
public:
    void reset() {
        down_ = false;
        clean_ = true;
        down_at_ = 0;
        needs_release_ = true;
        last_clean_release_.reset();
    }

    bool update(bool pressed, bool context_clean, int64_t now_ms, int64_t window_ms) {
        if (needs_release_) {
            // After a reset the physical state is unknown; ignore held state
            // until a real release is seen so no phantom tap is synthesised.
            if (!pressed) needs_release_ = false;
            else {
                down_ = true;
                clean_ = false;
                down_at_ = now_ms;
                needs_release_ = false;
            }
            return false;
        }
        if (pressed && !down_) {
            down_ = true;
            clean_ = context_clean;
            down_at_ = now_ms;
            return false;
        }
        if (pressed) {
            if (!context_clean) clean_ = false;
            return false;
        }
        if (!down_) return false;
        down_ = false;
        const int64_t dur = now_ms - down_at_;
        const bool was_clean = clean_ && context_clean && dur >= 0 && dur <= window_ms;
        clean_ = true;
        if (!was_clean) {
            last_clean_release_.reset();
            return false;
        }
        if (last_clean_release_ && now_ms - *last_clean_release_ <= window_ms &&
            now_ms >= *last_clean_release_) {
            last_clean_release_.reset();
            return true;
        }
        last_clean_release_ = now_ms;
        return false;
    }

private:
    bool down_ = false;
    bool clean_ = true;
    bool needs_release_ = false;
    int64_t down_at_ = 0;
    std::optional<int64_t> last_clean_release_;
};

// Clean both-bumpers hold detector: fires once after a continuous clean hold.
class HoldBothDetector {
public:
    void reset() {
        tracking_ = false;
        clean_ = true;
        fired_ = false;
        both_since_ = 0;
        needs_release_ = true;
    }

    // True only while a fire is still possible; a fired/dirtied hold no longer
    // needs per-frame wakeups (release frames always wake via digital change).
    bool active() const { return tracking_ && clean_ && !fired_; }

    bool update(bool l1_down, bool r1_down, bool context_clean, int64_t now_ms, int64_t hold_ms) {
        if (needs_release_) {
            if (!l1_down || !r1_down) needs_release_ = false;
            return false;
        }
        if (!l1_down || !r1_down) {
            tracking_ = false;
            clean_ = true;
            fired_ = false;
            return false;
        }
        if (!tracking_) {
            tracking_ = true;
            clean_ = context_clean;
            both_since_ = now_ms;
            fired_ = false;
            return false;
        }
        if (!context_clean) clean_ = false;
        if (!clean_ || fired_) return false;
        if (now_ms - both_since_ >= hold_ms) {
            fired_ = true;
            return true;
        }
        return false;
    }

private:
    bool tracking_ = false;
    bool clean_ = true;
    bool fired_ = false;
    bool needs_release_ = false;
    int64_t both_since_ = 0;
};

} // namespace deckglide

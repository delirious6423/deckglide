// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace deckglide::osk {

enum class RepeatEmit : uint8_t {
    NONE        = 0,
    CHAR_DELETE = 1,
    WORD_DELETE = 2,
};

struct RepeatStep {
    RepeatEmit emit      = RepeatEmit::NONE;
    uint16_t   haptic_us = 0;
};

// 3-Stage Ergonomic Backspace Repeat Curve:
// - Initial press: 1 char (650us LRA), 320ms delay
// - Stage 1 (steps 1..8):  char delete every 72ms (220us LRA) — surgical single-char control
// - Stage 2 (steps 9..22): char delete every 36ms (130us LRA) — fast line scrub without LRA buzz fatigue
// - Stage 3 (steps > 22):  WORD_DELETE (Ctrl+Backspace) every 95ms (300us LRA) — rapid path/sentence wipe
struct BackspaceRepeater {
    bool    holding      = false;
    bool    wait_release = false;
    int     steps        = 0;
    int64_t next_ms      = 0;

    void seed_initial(bool btn_down, int64_t now_ms) {
        holding = btn_down;
        wait_release = btn_down;
        steps = 0;
        next_ms = now_ms + 320;
    }

    RepeatStep update(bool btn_down, int64_t now_ms) {
        if (!btn_down) {
            holding = false;
            wait_release = false;
            steps = 0;
            return {};
        }
        if (wait_release) {
            return {};
        }
        if (!holding) {
            holding = true;
            steps = 0;
            next_ms = now_ms + 320;
            return {RepeatEmit::CHAR_DELETE, 650};
        }
        if (now_ms < next_ms) {
            return {};
        }
        ++steps;
        if (steps <= 8) {
            next_ms = now_ms + 72;
            return {RepeatEmit::CHAR_DELETE, 220};
        }
        if (steps <= 22) {
            next_ms = now_ms + 36;
            return {RepeatEmit::CHAR_DELETE, 130};
        }
        next_ms = now_ms + 95;
        return {RepeatEmit::WORD_DELETE, 300};
    }
};

} // namespace deckglide::osk

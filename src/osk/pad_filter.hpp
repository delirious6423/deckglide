// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deckglide::osk {

// Velocity-adaptive 1€-style EMA hover filter + 1:1 dual-trackpad coordinate projector.
// - Eliminates capacitive resting jitter (~18-35 raw units) so thumb cursors never chatter
//   across key borders, while tracking fast thumb sweeps nearly 1:1.
// - Projects vertical ny in [0, 1] across the full interactive surface [8 .. height-8],
//   making top SmartBar suggestion/action pills directly reachable from both trackpads.
struct PadHoverFilter {
    bool   initialized = false;
    double filt_x      = 0.0;
    double filt_y      = 0.0;

    void reset() {
        initialized = false;
        filt_x = filt_y = 0.0;
    }

    void update_raw(int16_t raw_x, int16_t raw_y) {
        const double rx = static_cast<double>(raw_x);
        const double ry = static_cast<double>(raw_y);
        if (!initialized) {
            filt_x = rx;
            filt_y = ry;
            initialized = true;
            return;
        }
        const double delta = std::hypot(rx - filt_x, ry - filt_y);
        const double alpha = std::clamp(delta / 900.0, 0.20, 0.88);
        filt_x += alpha * (rx - filt_x);
        filt_y += alpha * (ry - filt_y);
    }

    void project(bool is_left_pad, bool split_mode,
                 double pad_dpi, double pad_overlap,
                 int surface_h,
                 const PanelRect& left_panel, const PanelRect& right_panel,
                 double grid_x, double grid_w,
                 double& out_cx, double& out_cy, bool one_hand = false) const {
        const double span = 32767.0 / std::clamp(pad_dpi, 1.0, 3.0);
        const double nx = std::clamp((filt_x + span) / (2.0 * span), 0.0, 1.0);
        const double ny = std::clamp((-filt_y + span) / (2.0 * span), 0.0, 1.0);

        const double y_min = 8.0;
        const double y_max = std::max(y_min + 10.0, static_cast<double>(surface_h) - 8.0);
        out_cy = y_min + ny * (y_max - y_min);

        if (one_hand) {
            out_cx = grid_x + nx * grid_w;
        } else if (split_mode) {
            const PanelRect& p = is_left_pad ? left_panel : right_panel;
            out_cx = p.x + 10.0 + nx * std::max(1.0, p.w - 20.0);
        } else {
            const double ov = std::clamp(pad_overlap, 0.50, 0.75);
            if (is_left_pad) {
                out_cx = grid_x + nx * (grid_w * ov);
            } else {
                out_cx = grid_x + grid_w * (1.0 - ov) + nx * (grid_w * ov);
            }
        }
    }
};

} // namespace deckglide::osk

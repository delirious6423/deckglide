// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace deckglide {

struct PadTracker {
    using Clock = std::chrono::steady_clock;

    // Movement haptic thresholds (scaled pad units/frame at 250 Hz):
    // Hysteresis prevents zero-mean sensor noise from ratcheting up the accumulator.
    static constexpr double kMoveHapticStart = 0.25;
    static constexpr double kMoveHapticStop  = 0.08;
    static constexpr double kMoveHapticBleed = 0.80; // Decay factor per frame while below threshold
    static constexpr int64_t kMoveHapticMinIntervalMs = 40;

    // Press stability debounce (~12 ms at 250 Hz) & release hysteresis
    static constexpr int    kPressStableFrames   = 3;
    static constexpr double kReleaseHysteresis   = 0.50;

    bool   prev_touch = false;
    bool   prev_press = false;
    bool   soft_pressed = false;
    int    press_pending_frames = 0;
    bool   dragging = false;
    bool   has_press_change = false;
    uint16_t prev_force = 0;
    double press_sx = 0.0;
    double press_sy = 0.0;
    Clock::time_point press_change_time{};
    double prev_sx = 0.0;
    double prev_sy = 0.0;
    double dx = 0.0;
    double dy = 0.0;

    // Movement haptic state
    double haptic_accum = 0.0;
    bool   move_haptic_active = false;
    bool   has_move_haptic = false;
    Clock::time_point last_move_haptic{};

    // Circular scroll state
    bool   has_angle = false;
    double prev_angle = 0.0;
    double ang_vel = 0.0;

    void reset() {
        prev_touch = prev_press = soft_pressed = dragging = has_press_change = has_angle = false;
        move_haptic_active = has_move_haptic = false;
        press_pending_frames = 0;
        prev_force = 0;
        press_sx = press_sy = prev_sx = prev_sy = dx = dy = haptic_accum = prev_angle = ang_vel = 0.0;
    }

    // Hysteresis + 3-frame stability soft-press detector using the analog pressure sensor (0..32767).
    // Prevents a resting thumb hovering near the click threshold from chattering haptic pulses.
    bool update_press(bool hw_press, bool touch, uint16_t raw_force, double threshold, Clock::time_point now) {
        const bool before = soft_pressed;
        bool desired = soft_pressed;
        if (threshold <= 0.0) {
            desired = hw_press;
        } else {
            const double force = std::clamp(static_cast<double>(raw_force) / 32767.0, 0.0, 1.0);
            if (!touch) {
                desired = false;
            } else if (!soft_pressed) {
                if (hw_press || force >= threshold) desired = true;
            } else {
                if (!hw_press && force < threshold * kReleaseHysteresis) desired = false;
            }
        }

        if (desired == soft_pressed) {
            press_pending_frames = 0;
        } else {
            ++press_pending_frames;
            if (press_pending_frames >= kPressStableFrames) {
                soft_pressed = desired;
                press_pending_frames = 0;
            }
        }

        if (soft_pressed != before) {
            press_change_time = now;
            has_press_change = true;
            dragging = false;
            press_sx = prev_sx;
            press_sy = prev_sy;
        }
        return soft_pressed;
    }

    // Returns true if cursor movement should be frozen to prevent thumb-flattening drift
    // during press-down, click-hold (until intentional drag breakout), or lift-off.
    bool should_freeze_click(uint16_t raw_force, double threshold, double frame_speed, Clock::time_point now) {
        const bool force_ramping = raw_force > static_cast<uint32_t>(prev_force) + 80;
        prev_force = raw_force;

        // 1. While actively held down: freeze until thumb moves >= 8.0 units from press-down point
        if (soft_pressed) {
            if (!dragging) {
                if (std::hypot(prev_sx - press_sx, prev_sy - press_sy) >= 8.0) {
                    dragging = true;
                } else {
                    return true;
                }
            }
            return false;
        }

        // 2. Just released click: brief 110ms settle window so thumb lift-off doesn't flick cursor
        if (has_press_change) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - press_change_time).count();
            if (ms >= 0 && ms < 110 && frame_speed < 6.0) {
                return true;
            }
        }

        // 3. Pre-click ramp: thumb is actively pressing down past 45% of click threshold
        if (threshold > 0.0 && force_ramping) {
            const double force = std::clamp(static_cast<double>(raw_force) / 32767.0, 0.0, 1.0);
            if (force >= threshold * 0.45 && frame_speed < 6.0) {
                return true;
            }
        }
        return false;
    }

    void update_linear(bool touch, int16_t raw_x, int16_t raw_y, double sens, double decay, double jitter) {
        // Clamp normalized axes to [-1, 1] so int16_t min (-32768) does not wrap/exceed [-1, 1]
        // and edge saturation stays symmetric. Scaled span matches legacy (raw + 32767) / 128.
        constexpr double HALF_SPAN = 32767.0 / 128.0;
        const double nx = std::clamp(static_cast<double>(raw_x) / 32767.0, -1.0, 1.0);
        const double ny = std::clamp(static_cast<double>(raw_y) / 32767.0, -1.0, 1.0);
        const double sx = (nx + 1.0) * HALF_SPAN * sens;
        const double sy = (-ny + 1.0) * HALF_SPAN * sens;

        if (touch && prev_touch) {
            double ndx = ((sx - prev_sx) + dx) * 0.5;
            double ndy = ((sy - prev_sy) + dy) * 0.5;
            if (std::hypot(ndx, ndy) < jitter) {
                ndx = 0.0;
                ndy = 0.0;
            }
            dx = ndx;
            dy = ndy;
        } else if (touch && !prev_touch) {
            // Catch residual trackball inertia immediately on touch-down
            dx = 0.0;
            dy = 0.0;
        } else {
            const double keep = 1.0 - decay;
            dx *= keep;
            dy *= keep;
            if (std::abs(dx) < 0.01) dx = 0.0;
            if (std::abs(dy) < 0.01) dy = 0.0;
        }

        prev_touch = touch;
        prev_sx = sx;
        prev_sy = sy;
    }

    // Movement haptic pulse gate with speed hysteresis, idle bleed, and >= 40ms rate limit.
    // Returns true when a movement haptic pulse should fire on this frame.
    bool update_move_haptic(bool touch, double speed, double move_step, Clock::time_point now) {
        if (!touch || move_step <= 0.0) {
            move_haptic_active = false;
            haptic_accum = 0.0;
            return false;
        }

        if (!move_haptic_active) {
            if (speed >= kMoveHapticStart) {
                move_haptic_active = true;
            }
        } else if (speed < kMoveHapticStop) {
            move_haptic_active = false;
        }

        if (!move_haptic_active) {
            // Bleed accumulator when stationary/slow so occasional sensor noise spikes never
            // monotonically ratchet up to move_step.
            haptic_accum *= kMoveHapticBleed;
            if (haptic_accum < 0.01) haptic_accum = 0.0;
            return false;
        }

        haptic_accum += speed;
        if (haptic_accum < move_step) {
            return false;
        }

        if (has_move_haptic) {
            const auto elapsed_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_move_haptic).count();
            if (elapsed_ms < kMoveHapticMinIntervalMs) {
                // Cap accumulator while rate-limited so pulses don't burst afterwards
                haptic_accum = move_step;
                return false;
            }
        }

        haptic_accum = std::fmod(haptic_accum, move_step);
        last_move_haptic = now;
        has_move_haptic = true;
        return true;
    }

    // Returns angular scroll delta in radians (positive = clockwise).
    double update_circular(bool touch, int16_t raw_x, int16_t raw_y, double decay) {
        const double nx = std::clamp(static_cast<double>(raw_x) / 32767.0, -1.0, 1.0);
        const double ny = std::clamp(static_cast<double>(raw_y) / 32767.0, -1.0, 1.0);
        const double radius = std::hypot(nx, ny);

        if (touch && radius > 0.18) {
            const double angle = std::atan2(ny, nx);
            if (has_angle) {
                double diff = angle - prev_angle;
                constexpr double PI = 3.14159265358979323846;
                if (diff >  PI) diff -= 2.0 * PI;
                if (diff < -PI) diff += 2.0 * PI;
                ang_vel = ((-diff) + ang_vel) * 0.5;
            } else {
                ang_vel = 0.0;
                has_angle = true;
            }
            prev_angle = angle;
        } else {
            has_angle = false;
            ang_vel *= (1.0 - decay);
            if (std::abs(ang_vel) < 0.001) ang_vel = 0.0;
        }
        return ang_vel;
    }
};

} // namespace deckglide

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "keycodes.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

namespace deckglide {

// Virtual Mouse + Keyboard device with sub-pixel & hi-res scroll accumulation.
// Zero per-frame heap allocations (uses std::bitset<KEY_CNT> + flat rel array).
class UinputDesktop {
public:
    ~UinputDesktop() { close_device(); }

    bool open_device() {
        if (fd_ >= 0) return true;

        fd_ = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) return false;

        if (ioctl(fd_, UI_SET_EVBIT, EV_KEY) < 0 ||
            ioctl(fd_, UI_SET_EVBIT, EV_REL) < 0 ||
            ioctl(fd_, UI_SET_EVBIT, EV_SYN) < 0) {
            close_device();
            return false;
        }

        registered_keys_.clear();
        key_state_.reset();
        for (const auto& [_, code] : keycode_table()) {
            if (code < KEY_CNT) {
                ioctl(fd_, UI_SET_KEYBIT, code);
                registered_keys_.push_back(code);
            }
        }

        const uint16_t rels[] = {
            REL_X, REL_Y, REL_WHEEL, REL_HWHEEL, REL_WHEEL_HI_RES, REL_HWHEEL_HI_RES
        };
        rel_accum_.fill(0.0);
        for (uint16_t r : rels) {
            ioctl(fd_, UI_SET_RELBIT, r);
        }
        wheel_detent_v_ = 0;
        wheel_detent_h_ = 0;

        uinput_setup setup{};
        setup.id.bustype = BUS_VIRTUAL;
        setup.id.vendor  = 0x28de;
        setup.id.product = 0x1205;
        setup.id.version = 2;
        std::strncpy(setup.name, "DeckGlide Virtual Mouse & Keyboard", UINPUT_MAX_NAME_SIZE - 1);

        if (ioctl(fd_, UI_DEV_SETUP, &setup) < 0 ||
            ioctl(fd_, UI_DEV_CREATE) < 0) {
            close_device();
            return false;
        }
        return true;
    }

    void close_device() {
        if (fd_ < 0) return;
        release_all_keys();
        ioctl(fd_, UI_DEV_DESTROY);
        ::close(fd_);
        fd_ = -1;
        rel_accum_.fill(0.0);
        wheel_detent_v_ = 0;
        wheel_detent_h_ = 0;
    }

    // Test seam: attach an externally provided fd instead of opening /dev/uinput.
    bool attach_fd(int fd) {
        if (fd_ >= 0 || fd < 0) return false;
        fd_ = fd;
        key_state_.reset();
        snap_key_.reset();
        snap_valid_ = false;
        batch_n_ = 0;
        dirty_ = false;
        return true;
    }

    void release_all_keys() {
        if (fd_ < 0) return;
        if (batch_n_ == 0 && !snap_valid_) { snap_key_ = key_state_; snap_valid_ = true; }
        bool any = false;
        for (uint16_t code : registered_keys_) {
            if (key_state_.test(code)) {
                emit_raw(EV_KEY, code, 0);
                key_state_.reset(code);
                any = true;
            }
        }
        if (any) {
            dirty_ = true;
            sync();
        }
    }

    bool is_open() const { return fd_ >= 0; }
    double estimated_cursor_y() const { return est_cursor_y_; }
    void set_estimated_cursor_y(double y) { est_cursor_y_ = std::clamp(y, 0.0, 800.0); }
    bool should_auto_dock_top(bool exclusive_zone, int opacity_mode) const {
        return (!exclusive_zone || opacity_mode > 0) && est_cursor_y_ > 500.0;
    }
    const std::vector<uint16_t>& registered_keys() const { return registered_keys_; }

    void set_key(uint16_t code, bool pressed) {
        if (fd_ < 0 || code == 0 || code >= KEY_CNT) return;
        if (key_state_.test(code) == pressed) return;
        if (batch_n_ == 0 && !snap_valid_) { snap_key_ = key_state_; snap_valid_ = true; }
        key_state_.set(code, pressed);
        emit_raw(EV_KEY, code, pressed ? 1 : 0);
        dirty_ = true;
    }

    void tap_key(uint16_t code) {
        set_key(code, true);
        sync();
        set_key(code, false);
        if (!sync()) release_all_keys(); // never leave a one-shot key held on failure
    }

    void add_rel(uint16_t code, double delta) {
        if (fd_ < 0 || code >= REL_CNT || !std::isfinite(delta) || delta == 0.0) return;
        double& acc = rel_accum_[code];
        acc = std::clamp(acc + delta, -10000.0, 10000.0);
        int32_t whole = static_cast<int32_t>(std::trunc(acc));
        if (whole != 0) {
            acc -= static_cast<double>(whole);
            if (code == REL_Y) {
                est_cursor_y_ = std::clamp(est_cursor_y_ + static_cast<double>(whole), 0.0, 800.0);
            }
            emit_raw(EV_REL, code, whole);
            dirty_ = true;
        }
    }

    // Emits pixel-smooth REL_WHEEL_HI_RES (120 units = 1 detent) alongside legacy REL_WHEEL.
    // Returns number of discrete detents crossed (for haptic ticks).
    int add_scroll(double detents, bool horizontal = false) {
        if (fd_ < 0 || !std::isfinite(detents) || detents == 0.0) return 0;
        const uint16_t hi_code = horizontal ? REL_HWHEEL_HI_RES : REL_WHEEL_HI_RES;
        const uint16_t lo_code = horizontal ? REL_HWHEEL : REL_WHEEL;
        int32_t& detent_acc = horizontal ? wheel_detent_h_ : wheel_detent_v_;

        double& acc = rel_accum_[hi_code];
        acc = std::clamp(acc + detents * 120.0, -12000.0, 12000.0);
        int32_t hi = static_cast<int32_t>(std::trunc(acc));
        if (hi == 0) return 0;

        acc -= static_cast<double>(hi);
        emit_raw(EV_REL, hi_code, hi);
        dirty_ = true;

        detent_acc += hi;
        int lo = detent_acc / 120;
        if (lo != 0) {
            detent_acc -= lo * 120;
            emit_raw(EV_REL, lo_code, lo);
        }
        return std::abs(lo);
    }

    bool sync() {
        if (fd_ < 0) { batch_n_ = 0; dirty_ = false; snap_valid_ = false; return false; }
        if (!dirty_ && batch_n_ == 0) return true;
        if (batch_n_ >= batch_.size() && !flush_batch()) return false;
        input_event syn{};
        syn.type = EV_SYN; syn.code = SYN_REPORT; syn.value = 0;
        batch_[batch_n_++] = syn;
        return flush_batch();
    }

private:
    // Batched emit: accumulate events, one write per sync(). On an incomplete
    // write we cannot roll back reliably (a prefix may already be queued in the
    // kernel), so the device is destroyed/closed and reopened by the caller's
    // retry loop; level state resets so the next frame re-emits everything.
    bool flush_batch() {
        if (fd_ < 0 || batch_n_ == 0) { batch_n_ = 0; dirty_ = false; snap_valid_ = false; return fd_ >= 0; }
        ssize_t n = ::write(fd_, batch_.data(), batch_n_ * sizeof(input_event));
        const bool ok = n == static_cast<ssize_t>(batch_n_ * sizeof(input_event));
        batch_n_ = 0;
        dirty_ = false;
        snap_valid_ = false;
        if (!ok) {
            if (!logged_write_fail_) {
                logged_write_fail_ = true;
                std::cerr << "[deckglide] uinput write failed — closing device for reopen\n";
            }
            key_state_.reset();
            ::ioctl(fd_, UI_DEV_DESTROY);
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        return true;
    }

    void emit_raw(uint16_t type, uint16_t code, int32_t value) {
        if (fd_ < 0) return;
        if (batch_n_ == 0 && !snap_valid_) { snap_key_ = key_state_; snap_valid_ = true; }
        if (batch_n_ >= batch_.size()) { if (!sync()) return; }
        input_event ev{};
        ev.type  = type;
        ev.code  = code;
        ev.value = value;
        batch_[batch_n_++] = ev;
        dirty_ = true;
    }

    int fd_ = -1;
    bool dirty_ = false;
    bool logged_write_fail_ = false;
    std::array<input_event, 256> batch_{};
    size_t batch_n_ = 0;
    std::bitset<KEY_CNT> key_state_{};
    std::bitset<KEY_CNT> snap_key_{};
    bool snap_valid_ = false;
    std::vector<uint16_t> registered_keys_;
    std::array<double, REL_CNT> rel_accum_{};
    int32_t wheel_detent_v_ = 0;
    int32_t wheel_detent_h_ = 0;
    double est_cursor_y_ = 400.0;
};

// Lightweight virtual Xbox-style gamepad created on demand when toggling Gamepad Mode.
class UinputGamepad {
public:
    ~UinputGamepad() { close_device(); }

    bool open_device() {
        if (fd_ >= 0) return true;
        fd_ = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) return false;

        ioctl(fd_, UI_SET_EVBIT, EV_KEY);
        ioctl(fd_, UI_SET_EVBIT, EV_ABS);
        ioctl(fd_, UI_SET_EVBIT, EV_SYN);

        static constexpr uint16_t kBtns[] = {
            BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
            BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE,
            BTN_THUMBL, BTN_THUMBR
        };
        btn_state_.reset();
        for (uint16_t b : kBtns) {
            ioctl(fd_, UI_SET_KEYBIT, b);
        }

        abs_state_.fill(0);
        auto setup_abs = [&](uint16_t code, int32_t min, int32_t max, int32_t flat) {
            ioctl(fd_, UI_SET_ABSBIT, code);
            uinput_abs_setup abs{};
            abs.code = code;
            abs.absinfo.minimum = min;
            abs.absinfo.maximum = max;
            abs.absinfo.flat    = flat;
            ioctl(fd_, UI_ABS_SETUP, &abs);
        };
        setup_abs(ABS_X,     -32767, 32767, 128);
        setup_abs(ABS_Y,     -32767, 32767, 128);
        setup_abs(ABS_RX,    -32767, 32767, 128);
        setup_abs(ABS_RY,    -32767, 32767, 128);
        setup_abs(ABS_Z,          0, 32767, 0);
        setup_abs(ABS_RZ,         0, 32767, 0);
        setup_abs(ABS_HAT0X,     -1,     1, 0);
        setup_abs(ABS_HAT0Y,     -1,     1, 0);

        uinput_setup setup{};
        setup.id.bustype = BUS_USB;
        setup.id.vendor  = 0x045e;
        setup.id.product = 0x028e;
        setup.id.version = 0x0110;
        std::strncpy(setup.name, "DeckGlide Virtual Gamepad", UINPUT_MAX_NAME_SIZE - 1);

        if (ioctl(fd_, UI_DEV_SETUP, &setup) < 0 || ioctl(fd_, UI_DEV_CREATE) < 0) {
            close_device();
            return false;
        }
        return true;
    }

    void close_device() {
        if (fd_ < 0) return;
        release_all();
        ioctl(fd_, UI_DEV_DESTROY);
        ::close(fd_);
        fd_ = -1;
    }

    void release_all() {
        if (fd_ < 0) return;
        static constexpr uint16_t kBtns[] = {
            BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
            BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE,
            BTN_THUMBL, BTN_THUMBR
        };
        for (uint16_t b : kBtns) set_btn(b, false);
        static constexpr uint16_t kAxes[] = {
            ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y
        };
        for (uint16_t a : kAxes) set_abs(a, 0);
        sync();
    }

    bool is_open() const { return fd_ >= 0; }

    void set_btn(uint16_t code, bool pressed) {
        if (fd_ < 0 || code >= KEY_CNT) return;
        if (btn_state_.test(code) == pressed) return;
        if (batch_n_ == 0 && !snap_valid_) { snap_btn_ = btn_state_; snap_abs_ = abs_state_; snap_valid_ = true; }
        btn_state_.set(code, pressed);
        emit_raw(EV_KEY, code, pressed ? 1 : 0);
        dirty_ = true;
    }

    void set_abs(uint16_t code, int32_t value) {
        if (fd_ < 0 || code >= ABS_CNT) return;
        if (abs_state_[code] == value) return;
        if (batch_n_ == 0 && !snap_valid_) { snap_btn_ = btn_state_; snap_abs_ = abs_state_; snap_valid_ = true; }
        abs_state_[code] = value;
        emit_raw(EV_ABS, code, value);
        dirty_ = true;
    }

    bool sync() {
        if (fd_ < 0) { batch_n_ = 0; dirty_ = false; snap_valid_ = false; return false; }
        if (!dirty_ && batch_n_ == 0) return true;
        if (batch_n_ >= batch_.size() && !flush_batch()) return false;
        input_event syn{};
        syn.type = EV_SYN; syn.code = SYN_REPORT; syn.value = 0;
        batch_[batch_n_++] = syn;
        return flush_batch();
    }

private:
    // Incomplete write = desync (prefix may be queued in kernel): destroy/close
    // and let the retry loop reopen; state resets so levels re-emit next frame.
    bool flush_batch() {
        if (fd_ < 0 || batch_n_ == 0) { batch_n_ = 0; dirty_ = false; snap_valid_ = false; return fd_ >= 0; }
        ssize_t n = ::write(fd_, batch_.data(), batch_n_ * sizeof(input_event));
        const bool ok = n == static_cast<ssize_t>(batch_n_ * sizeof(input_event));
        batch_n_ = 0;
        dirty_ = false;
        snap_valid_ = false;
        if (!ok) {
            if (!logged_write_fail_) {
                logged_write_fail_ = true;
                std::cerr << "[deckglide] gamepad uinput write failed — closing device for reopen\n";
            }
            btn_state_.reset();
            abs_state_.fill(0);
            ::ioctl(fd_, UI_DEV_DESTROY);
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        return true;
    }

    void emit_raw(uint16_t type, uint16_t code, int32_t value) {
        if (fd_ < 0) return;
        if (batch_n_ == 0 && !snap_valid_) { snap_btn_ = btn_state_; snap_abs_ = abs_state_; snap_valid_ = true; }
        if (batch_n_ >= batch_.size()) { if (!sync()) return; }
        input_event ev{};
        ev.type  = type;
        ev.code  = code;
        ev.value = value;
        batch_[batch_n_++] = ev;
        dirty_ = true;
    }

    int fd_ = -1;
    bool dirty_ = false;
    bool logged_write_fail_ = false;
    std::array<input_event, 64> batch_{};
    size_t batch_n_ = 0;
    std::bitset<KEY_CNT> btn_state_{};
    std::bitset<KEY_CNT> snap_btn_{};
    bool snap_valid_ = false;
    std::array<int32_t, ABS_CNT> abs_state_{};
    std::array<int32_t, ABS_CNT> snap_abs_{};
};

} // namespace deckglide

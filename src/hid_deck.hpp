// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <linux/hidraw.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

namespace deckglide {

struct DeckState {
    // Digital buttons
    bool r2 = false, l2 = false, r1 = false, l1 = false;
    bool y = false, b = false, x = false, a = false;
    bool dpad_up = false, dpad_right = false, dpad_left = false, dpad_down = false;
    bool options = false, steam = false, menu = false, quick_access = false;
    bool l3 = false, r3 = false;
    bool l4 = false, r4 = false, l5 = false, r5 = false;
    bool lpad_press = false, rpad_press = false;
    bool lpad_touch = false, rpad_touch = false;

    // Raw signed 16-bit axes & unsigned triggers/pressure sensors
    int16_t  lpad_x = 0, lpad_y = 0;
    int16_t  rpad_x = 0, rpad_y = 0;
    uint16_t l_trigg = 0, r_trigg = 0;
    uint16_t lpad_force = 0, rpad_force = 0;
    int16_t  lstick_x = 0, lstick_y = 0;
    int16_t  rstick_x = 0, rstick_y = 0;
};

class HidDeck {
public:
    ~HidDeck() { close_device(false); }

    bool open_device() {
        if (fd_ >= 0) return true;
        std::string dev = find_deck_hidraw();
        if (dev.empty()) return false;

        fd_ = ::open(dev.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) return false;

        feature_err_logged_ = false;
        has_last_state_ = false;
        last_analog_quiet_ = false;
        set_lizard_mode(false);
        return true;
    }

    void close_device(bool restore_lizard) {
        if (fd_ < 0) return;
        if (restore_lizard) {
            set_lizard_mode(true);
        }
        ::close(fd_);
        fd_ = -1;
    }

    bool is_open() const { return fd_ >= 0; }
    void invalidate_cache() { has_last_state_ = false; last_analog_quiet_ = false; }

    // Lightweight 1-packet keepalive (firmware only re-enables keyboard mappings every few seconds;
    // full 3-packet set_lizard_mode(false) is called on open and suspend/resume).
    void keep_lizard_disabled() {
        if (fd_ < 0) return;
        std::array<uint8_t, 64> pkt{};
        pkt[0] = 0x81; // Clear keyboard mappings
        send_feature_report(pkt);
    }

    void set_lizard_mode(bool enabled) {
        if (fd_ < 0) return;
        std::array<uint8_t, 64> pkt{};
        if (!enabled) {
            pkt[0] = 0x81; // Clear keyboard mappings
            send_feature_report(pkt);
            write_register(0x08, 0x07); // Disable right-pad mouse emulation
            write_register(0x18, 0x00); // Disable right-pad margin
            write_register(0x30, 0x00); // Disable unused IMU/gyro sensor sampling
        } else {
            pkt[0] = 0x85; // Restore default keyboard mappings
            send_feature_report(pkt);
            pkt[0] = 0x8e; // Restore default mouse emulation
            send_feature_report(pkt);
            write_register(0x18, 0x01); // Restore right-pad margin
        }
    }

    // Trigger a discrete haptic pulse on the trackpad LRA (pad: 0 = Right, 1 = Left).
    void pulse_haptic(uint8_t pad, uint16_t duration_us, uint16_t interval_us = 0, uint16_t count = 1) {
        if (fd_ < 0 || duration_us == 0) return;
        std::array<uint8_t, 64> pkt{};
        pkt[0] = 0x8f; // ID_TRIGGER_HAPTIC_PULSE
        pkt[1] = 0x07; // Payload length
        pkt[2] = pad;
        pkt[3] = static_cast<uint8_t>(duration_us & 0xff);
        pkt[4] = static_cast<uint8_t>((duration_us >> 8) & 0xff);
        pkt[5] = static_cast<uint8_t>(interval_us & 0xff);
        pkt[6] = static_cast<uint8_t>((interval_us >> 8) & 0xff);
        pkt[7] = static_cast<uint8_t>(count & 0xff);
        pkt[8] = static_cast<uint8_t>((count >> 8) & 0xff);
        send_feature_report(pkt);
    }

    // Waits up to timeout_ms for a 64-byte Steam Deck input report (and optionally wakes on extra fds).
    // Sets payload_changed=false when bytes 8..63 match the previous frame (idle fast-path).
    // Returns 1 on new report, 0 on timeout/EINTR/EAGAIN/extra_fd, -1 on real error/disconnect.
    int poll_state(DeckState& out, int timeout_ms, bool& payload_changed,
                   int extra_fd = -1, bool* extra_ready = nullptr,
                   int extra_fd2 = -1, bool* extra_ready2 = nullptr,
                   bool allow_idle_skip = true) {
        if (extra_ready) *extra_ready = false;
        if (extra_ready2) *extra_ready2 = false;
        payload_changed = true;
        if (fd_ < 0) return -1;

        pollfd pfds[3]{};
        pfds[0].fd = fd_;
        pfds[0].events = POLLIN;
        int nfds = 1;
        int idx1 = -1;
        int idx2 = -1;
        if (extra_fd >= 0) {
            idx1 = nfds++;
            pfds[idx1].fd = extra_fd;
            pfds[idx1].events = POLLIN;
        }
        if (extra_fd2 >= 0) {
            idx2 = nfds++;
            pfds[idx2].fd = extra_fd2;
            pfds[idx2].events = POLLIN;
        }

        int pr = ::poll(pfds, nfds, timeout_ms);
        if (pr < 0) {
            return (errno == EINTR) ? 0 : -1;
        }
        if (pr == 0) return 0;

        if (idx1 >= 0 && (pfds[idx1].revents & POLLIN) && extra_ready) {
            *extra_ready = true;
        }
        if (idx2 >= 0 && (pfds[idx2].revents & (POLLIN | POLLHUP | POLLERR)) && extra_ready2) {
            *extra_ready2 = true;
        }

        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return -1;
        }
        if (!(pfds[0].revents & POLLIN)) {
            return 0;
        }

        std::array<uint8_t, 64> buf{};
        ssize_t n = ::read(fd_, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (n < 64) return 0;

        // Verify Steam Deck input report header (version 1.0, report type 0x09)
        if (buf[0] != 0x01 || buf[2] != 0x09) return 0;

        // Drain backlogged analog frames if digital buttons match so trackpad hover stays zero-lag
        for (int drain = 0; drain < 8; ++drain) {
            if (has_last_state_ && std::memcmp(&buf[8], last_digital_.data(), 7) != 0) {
                break; // Preserve distinct digital button edge on its own frame
            }
            std::array<uint8_t, 64> next_buf{};
            ssize_t nn = ::read(fd_, next_buf.data(), next_buf.size());
            if (nn != 64 || next_buf[0] != 0x01 || next_buf[2] != 0x09) break;
            buf = next_buf;
        }

        auto rd16 = [&](size_t off) -> int16_t {
            int16_t v = 0;
            std::memcpy(&v, &buf[off], sizeof(v));
            return v;
        };
        auto rdu16 = [&](size_t off) -> uint16_t {
            uint16_t v = 0;
            std::memcpy(&v, &buf[off], sizeof(v));
            return v;
        };

        // Fast idle check: ignore live IMU bytes (24..43) and sub-deadzone ADC noise.
        // Only skip decoding when BOTH the previous AND current frames are analog-quiet
        // and digital buttons/touches are unchanged (guarantees stick/trigger releases are never dropped).
        const bool digital_same = has_last_state_ && (std::memcmp(&buf[8], last_digital_.data(), 7) == 0);
        const bool any_touch = ((buf[10] & ((1 << 3) | (1 << 4))) != 0);
        constexpr int16_t  kStickQuiet = 256;   // ~0.8%
        constexpr uint16_t kTriggQuiet = 128;   // ~0.4%
        const uint16_t lt = rdu16(44), rt = rdu16(46);
        const int16_t  lx = rd16(48),  ly = rd16(50), rx = rd16(52), ry = rd16(54);
        const bool analog_quiet = (lt < kTriggQuiet && rt < kTriggQuiet &&
                                   std::abs(lx) < kStickQuiet && std::abs(ly) < kStickQuiet &&
                                   std::abs(rx) < kStickQuiet && std::abs(ry) < kStickQuiet);

        if (allow_idle_skip && digital_same && !any_touch && last_analog_quiet_ && analog_quiet) {
            payload_changed = false;
            return 1;
        }
        std::memcpy(last_digital_.data(), &buf[8], 7);
        has_last_state_ = true;
        last_analog_quiet_ = analog_quiet;
        payload_changed = true;

        const uint8_t b0 = buf[8];
        const uint8_t b1 = buf[9];
        const uint8_t b2 = buf[10];
        const uint8_t b3 = buf[11];
        const uint8_t b5 = buf[13];
        const uint8_t b6 = buf[14];

        out.r2           = (b0 & (1 << 0)) != 0;
        out.l2           = (b0 & (1 << 1)) != 0;
        out.r1           = (b0 & (1 << 2)) != 0;
        out.l1           = (b0 & (1 << 3)) != 0;
        out.y            = (b0 & (1 << 4)) != 0;
        out.b            = (b0 & (1 << 5)) != 0;
        out.x            = (b0 & (1 << 6)) != 0;
        out.a            = (b0 & (1 << 7)) != 0;

        out.dpad_up      = (b1 & (1 << 0)) != 0;
        out.dpad_right   = (b1 & (1 << 1)) != 0;
        out.dpad_left    = (b1 & (1 << 2)) != 0;
        out.dpad_down    = (b1 & (1 << 3)) != 0;
        out.options      = (b1 & (1 << 4)) != 0;
        out.steam        = (b1 & (1 << 5)) != 0;
        out.menu         = (b1 & (1 << 6)) != 0;
        out.l5           = (b1 & (1 << 7)) != 0;

        out.r5           = (b2 & (1 << 0)) != 0;
        out.lpad_press   = (b2 & (1 << 1)) != 0;
        out.rpad_press   = (b2 & (1 << 2)) != 0;
        out.lpad_touch   = (b2 & (1 << 3)) != 0;
        out.rpad_touch   = (b2 & (1 << 4)) != 0;
        out.l3           = (b2 & (1 << 6)) != 0;

        out.r3           = (b3 & (1 << 2)) != 0;
        out.l4           = (b5 & (1 << 1)) != 0;
        out.r4           = (b5 & (1 << 2)) != 0;
        out.quick_access = (b6 & (1 << 2)) != 0;

        out.lpad_x     = rd16(16);
        out.lpad_y     = rd16(18);
        out.rpad_x     = rd16(20);
        out.rpad_y     = rd16(22);
        out.l_trigg    = rdu16(44);
        out.r_trigg    = rdu16(46);
        out.lstick_x   = rd16(48);
        out.lstick_y   = rd16(50);
        out.rstick_x   = rd16(52);
        out.rstick_y   = rd16(54);
        out.lpad_force = rdu16(56);
        out.rpad_force = rdu16(58);

        return 1;
    }

private:
    static std::string find_deck_hidraw() {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator("/sys/class/hidraw", ec)) {
            const std::string node = entry.path().filename().string();
            std::ifstream uevent(entry.path() / "device" / "uevent");
            if (!uevent) continue;

            bool match_id = false;
            bool match_if2 = false;
            std::string line;
            while (std::getline(uevent, line)) {
                if (line.find("HID_ID=0003:000028DE:00001205") != std::string::npos) {
                    match_id = true;
                }
                if (line.find("HID_PHYS=") == 0 && line.size() >= 7 &&
                    line.compare(line.size() - 7, 7, "/input2") == 0) {
                    match_if2 = true;
                }
            }
            if (match_id && match_if2) {
                return "/dev/" + node;
            }
        }
        return {};
    }

    void write_register(uint8_t reg, uint16_t val) {
        std::array<uint8_t, 64> pkt{};
        pkt[0] = 0x87; // Write register
        pkt[1] = 0x03; // Length
        pkt[2] = reg;
        pkt[3] = static_cast<uint8_t>(val & 0xff);
        pkt[4] = static_cast<uint8_t>((val >> 8) & 0xff);
        send_feature_report(pkt);
    }

    // Sends a 64-byte Steam Deck HID feature report (prepends Report ID 0x00 -> 65 bytes).
    bool send_feature_report(const std::array<uint8_t, 64>& pkt) {
        std::array<uint8_t, 65> buf{};
        buf[0] = 0x00;
        std::memcpy(&buf[1], pkt.data(), pkt.size());

        int rc = 0;
        do {
            rc = ::ioctl(fd_, HIDIOCSFEATURE(buf.size()), buf.data());
        } while (rc < 0 && errno == EINTR);

        if (rc < 0 && !feature_err_logged_) {
            feature_err_logged_ = true;
            std::cerr << "[deckglide] HIDIOCSFEATURE failed (cmd=0x" << std::hex
                      << static_cast<int>(pkt[0]) << std::dec
                      << ", errno=" << errno << ": " << std::strerror(errno) << ")\n";
        }
        return rc >= 0;
    }

    int fd_ = -1;
    bool feature_err_logged_ = false;
    bool has_last_state_ = false;
    bool last_analog_quiet_ = false;
    std::array<uint8_t, 7> last_digital_{};
};

} // namespace deckglide

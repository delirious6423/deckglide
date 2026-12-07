// SPDX-License-Identifier: Apache-2.0
#include "config.hpp"
#include "hid_deck.hpp"
#include "osk_ipc.hpp"
#include "steam_watch.hpp"
#include "uinput_device.hpp"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <sys/inotify.h>
#include <thread>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;

std::atomic<bool> g_running{true};
std::atomic<bool> g_reload{false};
static_assert(std::atomic<bool>::is_always_lock_free);

void on_signal(int sig) {
    if (sig == SIGHUP) {
        g_reload = true;
    } else {
        g_running = false;
    }
}

void install_signals() {
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // Allow poll() to wake promptly on SIGINT/SIGTERM/SIGHUP
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGHUP,  &sa, nullptr);

    struct sigaction chld{};
    chld.sa_handler = SIG_IGN;
    sigemptyset(&chld.sa_mask);
    chld.sa_flags = SA_NOCLDWAIT;
    sigaction(SIGCHLD, &chld, nullptr);
}

// Monotonic clock that INCLUDES system suspend time (CLOCK_BOOTTIME).
int64_t boottime_ms() {
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
    }
    return 0;
}

// Fire-and-forget shell command with signal dispositions reset to defaults in child.
void spawn_command(const std::string& cmd) {
    if (cmd.empty()) return;
    pid_t pid = ::fork();
    if (pid == 0) {
        ::setsid();
        std::signal(SIGINT,  SIG_DFL);
        std::signal(SIGTERM, SIG_DFL);
        std::signal(SIGHUP,  SIG_DFL);
        std::signal(SIGCHLD, SIG_DFL);
        ::execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
}

struct PadTracker {
    bool   prev_touch = false;
    bool   prev_press = false;
    bool   soft_pressed = false;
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
    double haptic_accum = 0.0;

    // Circular scroll state
    bool   has_angle = false;
    double prev_angle = 0.0;
    double ang_vel = 0.0;

    void reset() {
        prev_touch = prev_press = soft_pressed = dragging = has_press_change = has_angle = false;
        prev_force = 0;
        press_sx = press_sy = prev_sx = prev_sy = dx = dy = haptic_accum = prev_angle = ang_vel = 0.0;
    }

    // Hysteresis soft-press detector using the analog pressure sensor (0..32767).
    bool update_press(bool hw_press, bool touch, uint16_t raw_force, double threshold, Clock::time_point now) {
        const bool before = soft_pressed;
        if (threshold <= 0.0) {
            soft_pressed = hw_press;
        } else {
            const double force = static_cast<double>(raw_force) / 32767.0;
            if (!touch) {
                soft_pressed = false;
            } else if (!soft_pressed) {
                if (hw_press || force >= threshold) soft_pressed = true;
            } else {
                if (!hw_press && force < threshold * 0.65) soft_pressed = false;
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
            const double force = static_cast<double>(raw_force) / 32767.0;
            if (force >= threshold * 0.45 && frame_speed < 6.0) {
                return true;
            }
        }
        return false;
    }

    void update_linear(bool touch, int16_t raw_x, int16_t raw_y, double sens, double decay, double jitter) {
        constexpr double SCALE = 1.0 / 128.0;
        const double sx = (static_cast<double>(raw_x) + 32767.0) * SCALE * sens;
        const double sy = (static_cast<double>(raw_y) * -1.0 + 32767.0) * SCALE * sens;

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

    // Returns angular scroll delta in radians (positive = clockwise).
    double update_circular(bool touch, int16_t raw_x, int16_t raw_y, double decay) {
        const double nx = static_cast<double>(raw_x) / 32767.0;
        const double ny = static_cast<double>(raw_y) / 32767.0;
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

struct TriggerTracker {
    bool pulled = false;

    void reset() { pulled = false; }

    bool update(bool hw_digital, uint16_t raw_val, double threshold) {
        if (threshold <= 0.0) {
            pulled = hw_digital;
            return pulled;
        }
        const double v = static_cast<double>(raw_val) / 32767.0;
        if (!pulled) {
            if (hw_digital || v >= threshold) pulled = true;
        } else {
            if (!hw_digital && v < threshold * 0.65) pulled = false;
        }
        return pulled;
    }
};

double apply_deadzone(int16_t raw, double dz) {
    double v = std::clamp(static_cast<double>(raw) / 32767.0, -1.0, 1.0);
    if (std::abs(v) < dz) return 0.0;
    double sign = (v < 0.0) ? -1.0 : 1.0;
    return sign * ((std::abs(v) - dz) / (1.0 - dz));
}

// Watches config directory via non-blocking inotify for zero-overhead hot reload.
class ConfigWatcher {
public:
    explicit ConfigWatcher(const std::filesystem::path& cfg_path)
        : filename_(cfg_path.empty() ? "" : cfg_path.filename().string()) {
        if (cfg_path.empty()) return;
        fd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (fd_ >= 0) {
            std::error_code ec;
            std::filesystem::create_directories(cfg_path.parent_path(), ec);
            ::inotify_add_watch(fd_, cfg_path.parent_path().c_str(),
                                IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
        }
    }

    ~ConfigWatcher() {
        if (fd_ >= 0) ::close(fd_);
    }

    bool poll_changed() {
        if (fd_ < 0) return false;
        alignas(inotify_event) char buf[1024];
        bool changed = false;
        for (;;) {
            ssize_t len = ::read(fd_, buf, sizeof(buf));
            if (len <= 0) break;
            for (char* p = buf; p < buf + len; ) {
                auto* ev = reinterpret_cast<inotify_event*>(p);
                if (ev->len > 0 && filename_ == ev->name) {
                    changed = true;
                }
                p += sizeof(inotify_event) + ev->len;
            }
        }
        return changed;
    }

private:
    int fd_ = -1;
    std::string filename_;
};

// Tracks rising-edge triggers + per-button debounce timestamps for OSK / shell command bindings.
struct EdgeBtn {
    bool prev = false;
    Clock::time_point last_fire{};
};

struct EdgeState {
    EdgeBtn dpad_up, dpad_down, dpad_left, dpad_right;
    EdgeBtn a, b, x, y;
    EdgeBtn l1, r1, l2, r2;
    EdgeBtn l3, r3, l4, r4, l5, r5;
    EdgeBtn options, quick_access;
    EdgeBtn lpad_press, rpad_press;

    void reset() { *this = EdgeState{}; }

    void sync_from(const deckglide::DeckState& st, bool l2_p, bool r2_p, bool lpad_p, bool rpad_p) {
        dpad_up.prev = st.dpad_up; dpad_down.prev = st.dpad_down;
        dpad_left.prev = st.dpad_left; dpad_right.prev = st.dpad_right;
        a.prev = st.a; b.prev = st.b; x.prev = st.x; y.prev = st.y;
        l1.prev = st.l1; r1.prev = st.r1; l2.prev = l2_p; r2.prev = r2_p;
        l3.prev = st.l3; r3.prev = st.r3; l4.prev = st.l4; r4.prev = st.r4;
        l5.prev = st.l5; r5.prev = st.r5;
        options.prev = st.options; quick_access.prev = st.quick_access;
        lpad_press.prev = lpad_p; rpad_press.prev = rpad_p;
    }
};

void handle_button(const deckglide::Config& cfg, const deckglide::ActionBinding& act,
                   bool pressed, EdgeBtn& edge, std::bitset<KEY_CNT>& frame_keys,
                   bool& osk_maybe_open, Clock::time_point now) {
    constexpr auto kCmdDebounce = std::chrono::milliseconds(250);
    switch (act.kind) {
        case deckglide::ActionBinding::Kind::KEY:
            if (pressed && act.code < KEY_CNT) frame_keys.set(act.code);
            break;
        case deckglide::ActionBinding::Kind::OSK:
            if (pressed && !edge.prev && (now - edge.last_fire) >= kCmdDebounce) {
                std::string cmd = cfg.effective_osk_command();
                if (!cmd.empty()) {
                    spawn_command(cmd);
                    osk_maybe_open = true;
                    edge.last_fire = now;
                }
            }
            break;
        case deckglide::ActionBinding::Kind::CMD:
            if (pressed && !edge.prev && (now - edge.last_fire) >= kCmdDebounce) {
                spawn_command(act.cmd);
                edge.last_fire = now;
            }
            break;
        case deckglide::ActionBinding::Kind::NONE:
            break;
    }
    edge.prev = pressed;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            std::cout << "deckglide 0.3.1 (Apache-2.0 License) — Lightweight Desktop Mode controller replacement for Steam Deck\n"
                      << "Config: " << deckglide::default_config_path() << "\n";
            return 0;
        }
        if (arg == "-v" || arg == "--version") {
            std::cout << "deckglide 0.3.1\n";
            return 0;
        }
    }

    install_signals();

    const auto cfg_path = deckglide::default_config_path();
    deckglide::Config cfg = deckglide::load_config(cfg_path);
    ConfigWatcher watcher(cfg_path);

    std::cout << "[deckglide] v0.3.1 started (config: " << cfg_path
              << ", scroll=" << cfg.lpad_scroll_mode
              << ", osk=" << cfg.osk_backend
              << ", auto_pause_steam=" << (cfg.auto_pause_steam ? "true" : "false")
              << ")\n" << std::flush;

    deckglide::HidDeck hid;
    deckglide::UinputDesktop desktop_dev;
    deckglide::UinputGamepad gamepad_dev;
    deckglide::SteamWatcher steam_watcher;
    deckglide::OskServer osk_server;
    if (!osk_server.start()) {
        std::cerr << "[deckglide] warning: failed to start OSK IPC socket\n";
    }
    bool was_osk_connected = false;
    bool suppress_a_after_osk = false;
    bool suppress_b_after_osk = false;
    deckglide::DeckState st{};
    PadTracker lpad, rpad;
    TriggerTracker ltrig, rtrig;
    EdgeState edges{};

    bool gamepad_mode = false;
    bool paused_for_steam = false;
    bool osk_maybe_open = false;

    // Chord & hold trackers
    bool steam_held = false;
    bool steam_chord_used = false;
    bool chord_x_prev = false, chord_r1_prev = false;
    bool chord_bright_up_prev = false, chord_bright_dn_prev = false;
    bool chord_b_holding = false, chord_b_fired = false;
    Clock::time_point chord_b_start{};
    Clock::time_point chord_bright_last{};

    bool menu_holding = false, menu_toggled = false;
    Clock::time_point menu_start{};

    auto last_periodic    = Clock::time_point{};
    auto last_steam_check = Clock::time_point{};
    auto last_lizard_keep = Clock::now();
    int64_t last_boot_ms  = boottime_ms();

    auto reset_all_inputs = [&]() {
        hid.invalidate_cache();
        desktop_dev.release_all_keys();
        gamepad_dev.release_all();
        lpad.reset();
        rpad.reset();
        ltrig.reset();
        rtrig.reset();
        edges.reset();
        steam_held = steam_chord_used = false;
        chord_x_prev = chord_r1_prev = chord_bright_up_prev = chord_bright_dn_prev = false;
        chord_b_holding = chord_b_fired = false;
        menu_holding = menu_toggled = false;
    };

    while (g_running) {
        const auto now = Clock::now();

        // Periodic 500ms housekeeping: suspend/resume check & config hot-reload
        const bool periodic_due = (now - last_periodic) >= std::chrono::milliseconds(500);
        if (periodic_due) {
            last_periodic = now;
            const int64_t boot_now = boottime_ms();
            if (boot_now - last_boot_ms >= 3000) {
                std::cout << "[deckglide] system resume detected — re-initializing controller state\n" << std::flush;
                if (hid.is_open()) {
                    hid.set_lizard_mode(false);
                    last_lizard_keep = now;
                }
                reset_all_inputs();
            }
            last_boot_ms = boot_now;
        }

        if (g_reload.exchange(false) || (periodic_due && watcher.poll_changed())) {
            cfg = deckglide::load_config(cfg_path);
            if (!cfg.auto_pause_steam && paused_for_steam) {
                paused_for_steam = false;
            }
            reset_all_inputs();
            std::cout << "[deckglide] reloaded config (scroll=" << cfg.lpad_scroll_mode
                      << ", rpad_sens=" << cfg.rpad_sensitivity
                      << ", lpad_sens=" << cfg.lpad_scroll_sens << ")\n" << std::flush;
        }

        // Check Steam running state every 2 seconds (with PID caching)
        if (cfg.auto_pause_steam && (now - last_steam_check) >= std::chrono::seconds(2)) {
            last_steam_check = now;
            const bool steam_up = steam_watcher.is_running();
            if (steam_up && !paused_for_steam) {
                std::cout << "[deckglide] Steam detected — pausing and yielding controller\n" << std::flush;
                if (osk_server.is_connected()) {
                    osk_server.close_client();
                    spawn_command(cfg.effective_osk_close_command());
                }
                reset_all_inputs();
                desktop_dev.close_device();
                gamepad_dev.close_device();
                hid.close_device(false);
                paused_for_steam = true;
            } else if (!steam_up && paused_for_steam) {
                std::cout << "[deckglide] Steam exited — resuming controls\n" << std::flush;
                paused_for_steam = false;
                osk_maybe_open = false;
                spawn_command(cfg.effective_osk_close_command());
                std::this_thread::sleep_for(std::chrono::milliseconds(800));
                last_boot_ms = boottime_ms();
            }
        }

        if (paused_for_steam) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }

        // Ensure HID & uinput devices are open
        if (!hid.is_open()) {
            if (!hid.open_device()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            last_lizard_keep = Clock::now();
            std::cout << "[deckglide] acquired Steam Deck controller\n" << std::flush;
        }
        if (!desktop_dev.is_open()) {
            if (!desktop_dev.open_device()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
        }
        if (gamepad_mode && !gamepad_dev.is_open()) {
            if (!gamepad_dev.open_device()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
        }

        if ((now - last_lizard_keep) >= std::chrono::seconds(2)) {
            hid.keep_lizard_disabled();
            last_lizard_keep = now;
        }

        bool payload_changed = true;
        bool osk_accept_ready = false;
        int rc = hid.poll_state(st, 50, payload_changed, osk_server.listen_fd(), &osk_accept_ready);
        if (osk_accept_ready && osk_server.poll_accept()) {
            desktop_dev.release_all_keys();
            if (gamepad_mode) gamepad_dev.release_all();
            was_osk_connected = true;
            std::cout << "[deckglide] OSK overlay connected\n" << std::flush;
        }
        if (rc < 0) {
            reset_all_inputs();
            hid.close_device(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        if (rc == 0) continue;

        // Idle fast-path: skip all math & key-loop work when the 250Hz HID frame is identical
        // and no inertia, stick motion, holds, or OSK session are active.
        if (!payload_changed && !osk_server.is_connected() && !was_osk_connected &&
            !steam_held && !menu_holding && !rpad.soft_pressed && !lpad.soft_pressed &&
            rpad.dx == 0.0 && rpad.dy == 0.0 && lpad.dx == 0.0 && lpad.dy == 0.0 && lpad.ang_vel == 0.0 &&
            apply_deadzone(st.rstick_x, cfg.stick_deadzone) == 0.0 &&
            apply_deadzone(st.rstick_y, cfg.stick_deadzone) == 0.0) {
            continue;
        }

        const bool l2_pulled = ltrig.update(st.l2, st.l_trigg, cfg.trigger_click_threshold);
        const bool r2_pulled = rtrig.update(st.r2, st.r_trigg, cfg.trigger_click_threshold);

        // ---------------- NATIVE DECKGLIDE OSK MODE ----------------
        if (osk_server.is_connected()) {
            const bool rpad_osk_press = rpad.update_press(st.rpad_press, st.rpad_touch, st.rpad_force, cfg.rpad_click_force, now);
            const bool lpad_osk_press = lpad.update_press(st.lpad_press, st.lpad_touch, st.lpad_force, cfg.lpad_click_force, now);
            if (cfg.haptics_enabled) {
                if (!rpad_osk_press && rpad.prev_press)
                    hid.pulse_haptic(0, static_cast<uint16_t>(cfg.haptics_click_us / 2));
                if (!lpad_osk_press && lpad.prev_press)
                    hid.pulse_haptic(1, static_cast<uint16_t>(cfg.haptics_click_us / 2));
            }
            rpad.prev_press = rpad_osk_press;
            lpad.prev_press = lpad_osk_press;

            deckglide::OskInputFrame frm{};
            if (st.a)           frm.buttons |= deckglide::OSK_BTN_A;
            if (st.b)           frm.buttons |= deckglide::OSK_BTN_B;
            if (st.x)           frm.buttons |= deckglide::OSK_BTN_X;
            if (st.y)           frm.buttons |= deckglide::OSK_BTN_Y;
            if (st.l1)          frm.buttons |= deckglide::OSK_BTN_L1;
            if (st.r1)          frm.buttons |= deckglide::OSK_BTN_R1;
            if (l2_pulled)      frm.buttons |= deckglide::OSK_BTN_L2;
            if (r2_pulled)      frm.buttons |= deckglide::OSK_BTN_R2;
            if (st.dpad_up)     frm.buttons |= deckglide::OSK_BTN_DPAD_UP;
            if (st.dpad_down)   frm.buttons |= deckglide::OSK_BTN_DPAD_DOWN;
            if (st.dpad_left)   frm.buttons |= deckglide::OSK_BTN_DPAD_LEFT;
            if (st.dpad_right)  frm.buttons |= deckglide::OSK_BTN_DPAD_RIGHT;
            if (st.menu)        frm.buttons |= deckglide::OSK_BTN_MENU;
            if (st.options)     frm.buttons |= deckglide::OSK_BTN_OPTIONS;
            if (st.steam)       frm.buttons |= deckglide::OSK_BTN_STEAM;
            if (st.lpad_touch)  frm.buttons |= deckglide::OSK_BTN_LPAD_TOUCH;
            if (st.rpad_touch)  frm.buttons |= deckglide::OSK_BTN_RPAD_TOUCH;
            if (lpad_osk_press) frm.buttons |= deckglide::OSK_BTN_LPAD_PRESS;
            if (rpad_osk_press) frm.buttons |= deckglide::OSK_BTN_RPAD_PRESS;
            frm.lpad_x   = st.lpad_x;
            frm.lpad_y   = st.lpad_y;
            frm.rpad_x   = st.rpad_x;
            frm.rpad_y   = st.rpad_y;
            frm.lstick_x   = st.lstick_x;
            frm.lstick_y   = st.lstick_y;
            frm.lpad_force = st.lpad_force;
            frm.rpad_force = st.rpad_force;
            osk_server.send_frame(frm);

            deckglide::OskCommand cmd{};
            while (osk_server.recv_cmd(cmd)) {
                if (cmd.type == deckglide::OskCmdType::KEY_TAP) {
                    const bool shifted = (cmd.flags & 1u) != 0;
                    if (shifted) {
                        desktop_dev.set_key(KEY_LEFTSHIFT, true);
                        desktop_dev.sync();
                    }
                    desktop_dev.tap_key(cmd.code);
                    if (shifted) {
                        desktop_dev.set_key(KEY_LEFTSHIFT, false);
                        desktop_dev.sync();
                    }
                } else if (cmd.type == deckglide::OskCmdType::HAPTIC && cfg.haptics_enabled) {
                    const uint16_t dur = (cmd.value == 0)
                        ? static_cast<uint16_t>(cfg.haptics_click_us)
                        : std::min<uint16_t>(cmd.value, 5000);
                    hid.pulse_haptic(static_cast<uint8_t>(cmd.code & 1u), dur);
                } else if (cmd.type == deckglide::OskCmdType::CLOSE) {
                    osk_server.close_client();
                }
            }
            continue;
        } else if (was_osk_connected) {
            was_osk_connected = false;
            osk_maybe_open = false;
            suppress_a_after_osk = st.a; // Prevent held A on Close from leaking KEY_ENTER
            suppress_b_after_osk = st.b; // Prevent held B from leaking KEY_ESC and blurring text box
            if (st.steam) {
                steam_held = true;
                steam_chord_used = true;
                chord_x_prev = st.x; // Prevent Steam+X close from immediately re-spawning OSK
            }
            edges.sync_from(st, l2_pulled, r2_pulled, lpad.soft_pressed, rpad.soft_pressed);
            lpad.reset();
            rpad.reset();
            std::cout << "[deckglide] OSK overlay closed — resuming normal controls\n" << std::flush;
        }
        if (suppress_a_after_osk && !st.a) suppress_a_after_osk = false;
        if (suppress_b_after_osk && !st.b) suppress_b_after_osk = false;

        // Hold Menu for mode_hold_ms to toggle Desktop <-> Gamepad mode; tap on release if short
        if (st.menu && !st.steam) {
            if (!menu_holding) {
                menu_holding = true;
                menu_toggled = false;
                menu_start = now;
            } else if (!menu_toggled &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(now - menu_start).count() >= cfg.mode_hold_ms) {
                menu_toggled = true;
                gamepad_mode = !gamepad_mode;
                reset_all_inputs();
                menu_holding = true;
                menu_toggled = true;
                if (gamepad_mode) {
                    gamepad_dev.open_device();
                    std::cout << "[deckglide] switched to GAMEPAD mode\n" << std::flush;
                } else {
                    gamepad_dev.close_device();
                    std::cout << "[deckglide] switched to DESKTOP mode\n" << std::flush;
                }
                if (cfg.haptics_enabled) {
                    hid.pulse_haptic(0, 350, 50000, 2);
                    hid.pulse_haptic(1, 350, 50000, 2);
                }
                continue;
            }
        } else if (menu_holding) {
            if (!menu_toggled && !st.steam) {
                // Short press of Menu -> fire its tap action on release
                if (gamepad_mode) {
                    gamepad_dev.set_btn(BTN_START, true);
                    gamepad_dev.sync();
                    gamepad_dev.set_btn(BTN_START, false);
                    gamepad_dev.sync();
                } else {
                    if (cfg.bind.menu.kind == deckglide::ActionBinding::Kind::KEY)
                        desktop_dev.tap_key(cfg.bind.menu.code);
                    else if (cfg.bind.menu.kind == deckglide::ActionBinding::Kind::OSK)
                        spawn_command(cfg.effective_osk_command());
                    else if (cfg.bind.menu.kind == deckglide::ActionBinding::Kind::CMD)
                        spawn_command(cfg.bind.menu.cmd);
                }
            }
            menu_holding = false;
            menu_toggled = false;
        }

        // ---------------- STEAM CHORD LAYER (ACTIVE IN BOTH MODES) ----------------
        if (st.steam) {
            if (!steam_held) {
                steam_held = true;
                steam_chord_used = false;
                desktop_dev.release_all_keys();
                if (gamepad_mode) gamepad_dev.release_all();
            }

            // Steam + X -> Toggle On-Screen Keyboard
            if (st.x && !chord_x_prev) {
                steam_chord_used = true;
                std::string cmd = cfg.effective_osk_command();
                if (!cmd.empty()) {
                    spawn_command(cmd);
                    osk_maybe_open = true;
                }
            }
            chord_x_prev = st.x;

            // Steam + R1 -> Screenshot
            if (st.r1 && !chord_r1_prev) {
                steam_chord_used = true;
                desktop_dev.tap_key(KEY_SYSRQ);
            }
            chord_r1_prev = st.r1;

            // Steam + B (hold 800ms) -> Alt+F4
            if (st.b) {
                if (!chord_b_holding) {
                    chord_b_holding = true;
                    chord_b_fired = false;
                    chord_b_start = now;
                } else if (!chord_b_fired &&
                           std::chrono::duration_cast<std::chrono::milliseconds>(now - chord_b_start).count() >= 800) {
                    chord_b_fired = true;
                    steam_chord_used = true;
                    desktop_dev.set_key(KEY_LEFTALT, true);
                    desktop_dev.set_key(KEY_F4, true);
                    desktop_dev.sync();
                    desktop_dev.set_key(KEY_F4, false);
                    desktop_dev.set_key(KEY_LEFTALT, false);
                    desktop_dev.sync();
                    if (cfg.haptics_enabled) hid.pulse_haptic(0, 350);
                }
            } else {
                chord_b_holding = false;
                chord_b_fired = false;
            }

            // Steam + Dpad/LStick Up/Down -> Screen Brightness (repeats every 150ms)
            double lsy_c = apply_deadzone(st.lstick_y, 0.4);
            bool bup = st.dpad_up || lsy_c > 0.0;
            bool bdn = st.dpad_down || lsy_c < 0.0;
            if ((bup || bdn) &&
                ((!chord_bright_up_prev && !chord_bright_dn_prev) ||
                 (now - chord_bright_last) >= std::chrono::milliseconds(150))) {
                steam_chord_used = true;
                chord_bright_last = now;
                desktop_dev.tap_key(bup ? KEY_BRIGHTNESSUP : KEY_BRIGHTNESSDOWN);
            }
            chord_bright_up_prev = bup;
            chord_bright_dn_prev = bdn;

            // Steam + Right Trackpad:
            //   In Gamepad Mode -> Force temporary mouse cursor + R2/L2 clicks
            //   In Desktop Mode -> Zoom (Ctrl + Scroll)
            if (gamepad_mode) {
                rpad.update_linear(st.rpad_touch, st.rpad_x, st.rpad_y,
                                   cfg.rpad_sensitivity, cfg.rpad_decay, cfg.rpad_jitter);
                if (std::hypot(rpad.dx, rpad.dy) > 0.01) {
                    steam_chord_used = true;
                    desktop_dev.add_rel(REL_X, rpad.dx);
                    desktop_dev.add_rel(REL_Y, rpad.dy);
                }
                if (r2_pulled || st.rpad_press || l2_pulled) steam_chord_used = true;
                desktop_dev.set_key(BTN_LEFT,  r2_pulled || st.rpad_press);
                desktop_dev.set_key(BTN_RIGHT, l2_pulled);
                desktop_dev.sync();
            } else {
                rpad.update_linear(st.rpad_touch, st.rpad_x, st.rpad_y, 1.0, cfg.lpad_decay, 0.0);
                if (std::abs(rpad.dy) > 0.02) {
                    steam_chord_used = true;
                    desktop_dev.set_key(KEY_LEFTCTRL, true);
                    desktop_dev.add_scroll(-rpad.dy * cfg.lpad_scroll_sens, false);
                    desktop_dev.sync();
                } else {
                    desktop_dev.set_key(KEY_LEFTCTRL, false);
                    desktop_dev.sync();
                }
            }
            continue;
        } else if (steam_held) {
            desktop_dev.set_key(KEY_LEFTCTRL, false);
            desktop_dev.set_key(BTN_LEFT, false);
            desktop_dev.set_key(BTN_RIGHT, false);
            desktop_dev.sync();
            if (!steam_chord_used && !gamepad_mode) {
                desktop_dev.tap_key(KEY_LEFTMETA);
            }
            // Sync edges and reset pad scale tracking on chord exit
            edges.sync_from(st, l2_pulled, r2_pulled, lpad.soft_pressed, rpad.soft_pressed);
            rpad.prev_touch = false;
            rpad.dx = rpad.dy = 0.0;
            steam_held = false;
            chord_x_prev = chord_r1_prev = chord_bright_up_prev = chord_bright_dn_prev = false;
            chord_b_holding = chord_b_fired = false;
        }

        // ---------------- GAMEPAD MODE ----------------
        if (gamepad_mode) {
            auto clamp_stick = [](int32_t v) { return std::clamp(v, -32767, 32767); };
            auto clamp_trigg = [](int32_t v) { return std::clamp(v, 0, 32767); };

            gamepad_dev.set_btn(BTN_SOUTH,  st.a);
            gamepad_dev.set_btn(BTN_EAST,   st.b);
            gamepad_dev.set_btn(BTN_WEST,   st.x);
            gamepad_dev.set_btn(BTN_NORTH,  st.y);
            gamepad_dev.set_btn(BTN_TL,     st.l1);
            gamepad_dev.set_btn(BTN_TR,     st.r1);
            gamepad_dev.set_btn(BTN_SELECT, st.options);
            gamepad_dev.set_btn(BTN_MODE,   false);
            gamepad_dev.set_btn(BTN_THUMBL, st.l3);
            gamepad_dev.set_btn(BTN_THUMBR, st.r3);

            gamepad_dev.set_abs(ABS_X,  clamp_stick(static_cast<int32_t>(st.lstick_x)));
            gamepad_dev.set_abs(ABS_Y,  clamp_stick(-static_cast<int32_t>(st.lstick_y)));
            gamepad_dev.set_abs(ABS_RX, clamp_stick(static_cast<int32_t>(st.rstick_x)));
            gamepad_dev.set_abs(ABS_RY, clamp_stick(-static_cast<int32_t>(st.rstick_y)));
            gamepad_dev.set_abs(ABS_Z,  clamp_trigg(static_cast<int32_t>(st.l_trigg)));
            gamepad_dev.set_abs(ABS_RZ, clamp_trigg(static_cast<int32_t>(st.r_trigg)));

            int32_t hatx = (st.dpad_right ? 1 : 0) - (st.dpad_left ? 1 : 0);
            int32_t haty = (st.dpad_down  ? 1 : 0) - (st.dpad_up   ? 1 : 0);
            gamepad_dev.set_abs(ABS_HAT0X, hatx);
            gamepad_dev.set_abs(ABS_HAT0Y, haty);
            gamepad_dev.sync();
            continue;
        }

        // ---------------- DESKTOP MODE ----------------
        const bool rpad_clicked = rpad.update_press(st.rpad_press, st.rpad_touch, st.rpad_force, cfg.rpad_click_force, now);
        const bool lpad_clicked = lpad.update_press(st.lpad_press, st.lpad_touch, st.lpad_force, cfg.lpad_click_force, now);

        rpad.update_linear(st.rpad_touch, st.rpad_x, st.rpad_y,
                           cfg.rpad_sensitivity, cfg.rpad_decay, cfg.rpad_jitter);

        double r_speed = std::hypot(rpad.dx, rpad.dy);
        const bool rpad_click_bound = (cfg.bind.rpad_press.kind != deckglide::ActionBinding::Kind::NONE);
        if (rpad_click_bound && rpad.should_freeze_click(st.rpad_force, cfg.rpad_click_force, r_speed, now)) {
            rpad.dx = 0.0;
            rpad.dy = 0.0;
            r_speed = 0.0;
        } else {
            double accel_mult = (r_speed > 0.0 && cfg.rpad_accel != 1.0)
                ? std::pow(std::max(r_speed, 0.25), cfg.rpad_accel - 1.0)
                : 1.0;
            desktop_dev.add_rel(REL_X, rpad.dx * accel_mult);
            desktop_dev.add_rel(REL_Y, rpad.dy * accel_mult);
        }

        const double scroll_sign = cfg.natural_scroll ? 1.0 : -1.0;
        int scroll_ticks = 0;
        if (cfg.lpad_scroll_mode == "circular") {
            double dtheta = lpad.update_circular(st.lpad_touch, st.lpad_x, st.lpad_y, cfg.lpad_decay);
            scroll_ticks = desktop_dev.add_scroll(dtheta * cfg.lpad_circular_sens * scroll_sign, false);
        } else {
            lpad.update_linear(st.lpad_touch, st.lpad_x, st.lpad_y, 1.0, cfg.lpad_decay, 0.0);
            scroll_ticks += desktop_dev.add_scroll(lpad.dy * cfg.lpad_scroll_sens * scroll_sign, false);
            scroll_ticks += desktop_dev.add_scroll(lpad.dx * cfg.lpad_scroll_sens, true);
        }

        // Trackpad haptics (crisp press click + gentle release tick + movement/scroll ticks)
        if (cfg.haptics_enabled) {
            if (rpad_clicked && !rpad.prev_press)
                hid.pulse_haptic(0, static_cast<uint16_t>(cfg.haptics_click_us));
            else if (!rpad_clicked && rpad.prev_press)
                hid.pulse_haptic(0, static_cast<uint16_t>(cfg.haptics_click_us / 2));

            if (lpad_clicked && !lpad.prev_press)
                hid.pulse_haptic(1, static_cast<uint16_t>(cfg.haptics_click_us));
            else if (!lpad_clicked && lpad.prev_press)
                hid.pulse_haptic(1, static_cast<uint16_t>(cfg.haptics_click_us / 2));

            if (r_speed > 0.05) {
                rpad.haptic_accum += r_speed;
                if (rpad.haptic_accum >= cfg.haptics_move_step) {
                    rpad.haptic_accum = std::fmod(rpad.haptic_accum, cfg.haptics_move_step);
                    hid.pulse_haptic(0, static_cast<uint16_t>(cfg.haptics_move_us));
                }
            } else if (!st.rpad_touch) {
                rpad.haptic_accum = 0.0;
            }

            if (scroll_ticks > 0) {
                hid.pulse_haptic(1, static_cast<uint16_t>(cfg.haptics_scroll_us));
            }
        }
        rpad.prev_press = rpad_clicked;
        lpad.prev_press = lpad_clicked;

        // Right Stick -> Secondary smooth mouse pointer
        double rsx = apply_deadzone(st.rstick_x, cfg.stick_deadzone);
        double rsy = apply_deadzone(st.rstick_y, cfg.stick_deadzone);
        if (rsx != 0.0) desktop_dev.add_rel(REL_X,  rsx * cfg.rstick_speed);
        if (rsy != 0.0) desktop_dev.add_rel(REL_Y, -rsy * cfg.rstick_speed);

        // Zero-allocation per-frame key state bitset
        std::bitset<KEY_CNT> frame_keys{};
        double lsx = apply_deadzone(st.lstick_x, 0.35);
        double lsy = apply_deadzone(st.lstick_y, 0.35);
        if (lsy >  0.0) frame_keys.set(KEY_UP);
        if (lsy <  0.0) frame_keys.set(KEY_DOWN);
        if (lsx <  0.0) frame_keys.set(KEY_LEFT);
        if (lsx >  0.0) frame_keys.set(KEY_RIGHT);

        // Pressing B dismisses external OSK if toggled open
        const bool b_active = st.b && !suppress_b_after_osk;
        if (b_active && !edges.b.prev && osk_maybe_open) {
            spawn_command(cfg.effective_osk_close_command());
            osk_maybe_open = false;
        }

        handle_button(cfg, cfg.bind.dpad_up,      st.dpad_up,      edges.dpad_up,      frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.dpad_down,    st.dpad_down,    edges.dpad_down,    frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.dpad_left,    st.dpad_left,    edges.dpad_left,    frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.dpad_right,   st.dpad_right,   edges.dpad_right,   frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.a,            st.a && !suppress_a_after_osk, edges.a, frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.b,            b_active,        edges.b,            frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.x,            st.x,            edges.x,            frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.y,            st.y,            edges.y,            frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l1,           st.l1,           edges.l1,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r1,           st.r1,           edges.r1,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l2,           l2_pulled,       edges.l2,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r2,           r2_pulled,       edges.r2,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l3,           st.l3,           edges.l3,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r3,           st.r3,           edges.r3,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l4,           st.l4,           edges.l4,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r4,           st.r4,           edges.r4,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l5,           st.l5,           edges.l5,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r5,           st.r5,           edges.r5,           frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.options,      st.options,      edges.options,      frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.quick_access, st.quick_access, edges.quick_access, frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.lpad_press,   lpad_clicked,    edges.lpad_press,   frame_keys, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.rpad_press,   rpad_clicked,    edges.rpad_press,   frame_keys, osk_maybe_open, now);

        for (uint16_t code : desktop_dev.registered_keys()) {
            desktop_dev.set_key(code, frame_keys.test(code));
        }

        desktop_dev.sync();
    }

    std::cout << "[deckglide] shutting down\n" << std::flush;
    desktop_dev.close_device();
    gamepad_dev.close_device();
    hid.close_device(!deckglide::is_steam_running());
    return 0;
}

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "dbus_client.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace deckglide {

// User-won detection: true only if brightness *changed from its value at daemon
// startup* during the grace/pause window. Comparing against the saved value is
// wrong at cold boot, where the panel starts at a firmware default != saved.
inline bool brightness_user_won(const std::optional<long long>& initial,
                                const std::optional<long long>& current) {
    return initial && current && *current != *initial;
}

// Startup brightness restore pacing: attempt immediately on the first try
// (tries == 0) once not paused/gated for Steam, regardless of CLOCK_MONOTONIC
// uptime on cold boot. Subsequent retries after a failure back off quickly.
inline long long startup_brightness_retry_delay_ms(int tries) {
    if (tries <= 0) return 0;
    if (tries == 1) return 2000;
    if (tries == 2) return 5000;
    if (tries == 3) return 15000;
    return 30000;
}

inline bool startup_brightness_restore_due(bool startup_restore_done,
                                           bool paused_or_gated,
                                           int tries,
                                           long long now_ms,
                                           long long last_try_ms,
                                           int max_tries = 12) {
    if (startup_restore_done || paused_or_gated || tries >= max_tries)
        return false;
    if (tries <= 0) return true;
    return (now_ms - last_try_ms) >= startup_brightness_retry_delay_ms(tries);
}

// Settle gate for Steam/Gaming Mode entry. Steam reapplies its own stored
// brightness shortly after the real Steam UI (steamwebhelper) starts; from
// sysfs alone that automatic apply is indistinguishable from a deliberate
// Quick Access brightness change, and adopting it overwrites the memorised
// Desktop value (observed: literal 231940/600000, a Steam-side quantum, being
// restored over the Desktop setting on every return from Game Mode).
//
// While the gate is active (Steam paused/coexisting):
// - If `ui_ready` is false (e.g. only gamescope-session or Steam's self-updater
//   is running), adoption remains blocked and the 12s countdown waits until
//   `update_ui_ready(true, now_ms)` observes steamwebhelper. That prevents a
//   slow Steam update (>12s) from expiring the settle gate before Steam ever
//   touches the backlight.
// - Once `ui_ready` becomes true (including after a Steam restart/re-exec),
//   the 12s countdown starts (or restarts) and any prior baseline is cleared.
// - At settle end the then-current panel value is seeded as the baseline
//   (without saving it), so only later deliberate changes count as user-won.
// Times are caller-supplied monotonic ms.
class BrightnessSettleGate {
public:
    static constexpr long long kSettleMs = 12000;

    void enter_pause(long long now_ms, bool ui_ready = true) {
        active_ = true;
        ui_ready_ = ui_ready;
        ui_ready_ms_ = ui_ready ? now_ms : 0;
        baseline_.reset();
    }
    void exit_pause() {
        active_ = false;
        ui_ready_ = false;
        ui_ready_ms_ = 0;
        baseline_.reset();
    }
    // Update whether Steam's UI (steamwebhelper) is alive while paused.
    // On false -> true, starts/restarts the settle window and clears baseline_.
    // Returns true only on the transition that armed the countdown.
    bool update_ui_ready(bool ui_ready, long long now_ms) {
        if (!active_) return false;
        const bool became_ready = ui_ready && !ui_ready_;
        ui_ready_ = ui_ready;
        if (became_ready) {
            ui_ready_ms_ = now_ms;
            baseline_.reset();
            return true;
        }
        return false;
    }
    bool active() const { return active_; }
    bool ui_ready() const { return ui_ready_; }
    bool elapsed(long long now_ms) const {
        if (!active_) return true;
        if (!ui_ready_) return false;
        return now_ms - ui_ready_ms_ >= kSettleMs;
    }
    // Seed the post-settle baseline from the current panel value. Returns
    // true only on the call that actually seeds (settle just ended).
    bool seed_baseline(long long now_ms, const std::optional<long long>& current) {
        if (!active_ || !ui_ready_ || baseline_ || !current ||
            now_ms - ui_ready_ms_ < kSettleMs)
            return false;
        baseline_ = current;
        return true;
    }
    // Replace the seeded baseline (used after the saved value has been
    // applied to the panel at settle end, so later changes are measured
    // against the applied value, not Steam's entry value).
    void reseed_baseline(const std::optional<long long>& current) {
        if (active_) baseline_ = current;
    }
    // May a change to `current` be adopted (saved) right now? Outside a pause
    // always; inside, only after settle and only vs the seeded baseline, so
    // Steam's own entry value never counts as a user change.
    bool adoptable(long long now_ms, const std::optional<long long>& current) const {
        if (!active_) return true;
        if (!ui_ready_ || now_ms - ui_ready_ms_ < kSettleMs) return false;
        return brightness_user_won(baseline_, current);
    }

private:
    bool active_ = false;
    bool ui_ready_ = false;
    long long ui_ready_ms_ = 0;
    std::optional<long long> baseline_;
};

inline std::filesystem::path default_brightness_state_path() {
    const char* xdg = std::getenv("XDG_STATE_HOME");
    if (xdg && *xdg) return std::filesystem::path(xdg) / "deckglide" / "brightness";
    const char* home = std::getenv("HOME");
    if (home && *home) return std::filesystem::path(home) / ".local" / "state" / "deckglide" / "brightness";
    return {};
}

class BacklightTracker {
public:
    struct Saved { long long raw = 0; long long max = 0; };
    struct RestoreInfo { std::string device; long long raw = 0; long long max = 0; int percent = 0; };
    struct RestoreOutcome {
        enum class Status { Restored, NoSaved, Failed } status = Status::Failed;
        std::optional<RestoreInfo> info;
        bool completed() const { return status != Status::Failed; }
    };

    explicit BacklightTracker(std::filesystem::path base_path = "/sys/class/backlight",
                              std::filesystem::path state_file = {})
        : base_path_(std::move(base_path)),
          state_path_(state_file.empty() ? default_brightness_state_path() : std::move(state_file)) {
        discover();
    }

    ~BacklightTracker() { close_cur_fd(); }
    BacklightTracker(const BacklightTracker&) = delete;
    BacklightTracker& operator=(const BacklightTracker&) = delete;
    BacklightTracker(BacklightTracker&& o) noexcept
        : base_path_(std::move(o.base_path_)),
          state_path_(std::move(o.state_path_)),
          device_name_(std::move(o.device_name_)),
          cur_fd_(o.cur_fd_),
          cached_max_(o.cached_max_),
          logged_hw_fail_(o.logged_hw_fail_),
          logged_state_fail_(o.logged_state_fail_) {
        o.cur_fd_ = -1;
    }

    const std::filesystem::path& state_path() const { return state_path_; }
    const std::string& device_name() const { return device_name_; }

    std::optional<long long> read_current() const {
        if (device_name_.empty()) return std::nullopt;
        if (cur_fd_ < 0) {
            cur_fd_ = ::open((device_path() / "brightness").c_str(), O_RDONLY | O_CLOEXEC);
            if (cur_fd_ < 0) return std::nullopt;
        }
        auto val = pread_long(cur_fd_);
        if (!val) {
            close_cur_fd();
            // Retry once with a fresh open (handles device reset/hotplug).
            cur_fd_ = ::open((device_path() / "brightness").c_str(), O_RDONLY | O_CLOEXEC);
            if (cur_fd_ < 0) return std::nullopt;
            val = pread_long(cur_fd_);
            if (!val) close_cur_fd();
        }
        return val;
    }
    std::optional<long long> read_max() const {
        if (device_name_.empty()) return std::nullopt;
        if (base_path_ == "/sys/class/backlight" && cached_max_) return cached_max_;
        auto val = read_long(device_path() / "max_brightness");
        if (val && *val > 0 && base_path_ == "/sys/class/backlight") cached_max_ = val;
        return val;
    }

    std::optional<Saved> load_saved() const {
        if (state_path_.empty()) return std::nullopt;
        int fd = ::open(state_path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return std::nullopt;
        char buf[64];
        ssize_t n = 0;
        do { n = ::read(fd, buf, sizeof(buf) - 1); } while (n < 0 && errno == EINTR);
        ::close(fd);
        if (n <= 0) return std::nullopt;
        buf[n] = '\0';
        char* end1 = nullptr;
        errno = 0;
        long long raw = std::strtoll(buf, &end1, 10);
        if (end1 == buf || errno == ERANGE) return std::nullopt;
        char* end2 = nullptr;
        errno = 0;
        long long mx = std::strtoll(end1, &end2, 10);
        if (end2 == end1 || errno == ERANGE) return std::nullopt;
        // Bound like read_long: absurd values would overflow the scaling cast in restore_outcome.
        if (raw < 0 || mx <= 0 || raw > 100000000LL || mx > 100000000LL)
            return std::nullopt;
        return Saved{raw, mx};
    }

    bool poll_and_save() {
        auto cur = read_current();
        auto mx = read_max();
        if (!cur || !mx || *mx <= 0) {
            discover();
            cur = read_current();
            mx = read_max();
        }
        if (!cur || !mx || *mx <= 0) return false;
        if (auto saved = load_saved(); saved && saved->raw == *cur && saved->max == *mx)
            return false;
        return write_state(*cur, *mx);
    }

    RestoreOutcome restore_outcome() {
        RestoreOutcome out;
        if (device_name_.empty() || !read_max()) discover();
        auto cur_max = read_max();
        if (!cur_max || *cur_max <= 0) return out;
        auto saved = load_saved();
        if (!saved) {
            out.status = RestoreOutcome::Status::NoSaved;
            return out;
        }
        long long target = saved->raw;
        if (saved->max > 0 && saved->max != *cur_max) {
            const double scaled =
                static_cast<double>(saved->raw) * static_cast<double>(*cur_max) /
                    static_cast<double>(saved->max) +
                0.5;
            const double clamped = std::clamp(scaled, 0.0, static_cast<double>(*cur_max));
            target = static_cast<long long>(clamped);
        }
        const long long lo = std::max<long long>(1, *cur_max / 100);
        target = std::clamp(target, lo, *cur_max);
        if (!write_brightness(target)) return out;
        RestoreInfo info;
        info.device = device_name_;
        info.raw = target;
        info.max = *cur_max;
        info.percent = static_cast<int>((target * 100 + *cur_max / 2) / *cur_max);
        out.status = RestoreOutcome::Status::Restored;
        out.info = info;
        return out;
    }

    std::optional<RestoreInfo> restore() { return restore_outcome().info; }

private:
    std::filesystem::path device_path() const { return base_path_ / device_name_; }

    void close_cur_fd() const {
        if (cur_fd_ >= 0) {
            ::close(cur_fd_);
            cur_fd_ = -1;
        }
    }

    static std::optional<long long> parse_long_buf(const char* buf) {
        char* end = nullptr;
        errno = 0;
        long long v = std::strtoll(buf, &end, 10);
        if (end == buf || errno == ERANGE || v < 0 || v > 100000000LL) return std::nullopt;
        return v;
    }

    static std::optional<long long> pread_long(int fd) {
        char buf[32];
        ssize_t n = 0;
        do { n = ::pread(fd, buf, sizeof(buf) - 1, 0); } while (n < 0 && errno == EINTR);
        if (n <= 0) return std::nullopt;
        buf[n] = '\0';
        return parse_long_buf(buf);
    }

    static std::optional<long long> read_long(const std::filesystem::path& p) {
        int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return std::nullopt;
        char buf[32];
        ssize_t n = 0;
        do { n = ::read(fd, buf, sizeof(buf) - 1); } while (n < 0 && errno == EINTR);
        ::close(fd);
        if (n <= 0) return std::nullopt;
        buf[n] = '\0';
        return parse_long_buf(buf);
    }

    void discover() {
        close_cur_fd();
        cached_max_.reset();
        try {
            std::error_code ec;
            std::vector<std::string> names;
            for (const auto& e : std::filesystem::directory_iterator(base_path_, ec))
                names.push_back(e.path().filename().string());
            std::sort(names.begin(), names.end());
            auto usable = [&](const std::string& n) {
                auto b = read_long(base_path_ / n / "brightness");
                auto m = read_long(base_path_ / n / "max_brightness");
                return b.has_value() && m.has_value() && *m > 0;
            };
            if (std::find(names.begin(), names.end(), "amdgpu_bl0") != names.end() &&
                usable("amdgpu_bl0")) {
                device_name_ = "amdgpu_bl0";
                return;
            }
            for (const auto& n : names) {
                if (usable(n)) { device_name_ = n; return; }
            }
        } catch (...) {
        }
        device_name_.clear();
    }

    bool write_brightness(long long value) {
        // Prefer KDE ScreenBrightness so PowerDevil's cached property (taskbar
        // widget) stays in sync; direct sysfs writes bypass it and leave the
        // widget showing a stale percentage.
        if (try_screen_brightness(value)) return true;
        {
            std::ofstream out(device_path() / "brightness");
            if (out) {
                out << value << "\n";
                out.flush();
                if (out) return true;
            }
        }
        // After a cold boot the sysfs file is 644 root (SteamOS resets it; it only
        // becomes deck-writable after Steam's privileged helper runs). Fall back
        // to that same polkit helper (allow-any, no prompt) which also chgrp/chmods.
        if (try_priv_write(value)) return true;
        log_hw_fail();
        return false;
    }

    bool try_screen_brightness(long long value) {
        if (base_path_ != "/sys/class/backlight" || device_name_.empty()) return false;
        // Skip KDE ScreenBrightness quickly outside KDE (e.g. Game Mode) so we
        // don't burn a subprocess or 500ms sysfs poll before falling back.
        const char* xdg_desk = std::getenv("XDG_CURRENT_DESKTOP");
        if (xdg_desk && *xdg_desk && std::string(xdg_desk).find("KDE") == std::string::npos)
            return false;
        auto mx = read_max();
        if (!mx || *mx <= 0) return false;
        const long long pct = (value * 10000 + *mx / 2) / *mx;
        const auto drc = shared_dbus_client().set_screen_brightness(static_cast<int32_t>(pct));
        if (drc == DbusClient::BrightnessResult::Failed) {
            return false; // D-Bus reachable but PowerDevil/ScreenBrightness absent or errored
        }
        if (drc == DbusClient::BrightnessResult::Unavailable) {
            const std::string cmd =
                "timeout 3 busctl --user call org.kde.ScreenBrightness "
                "/org/kde/ScreenBrightness/display0 org.kde.ScreenBrightness.Display "
                "SetBrightness iu " +
                std::to_string(pct) + " 0 2>/dev/null";
            FILE* pipe = ::popen(cmd.c_str(), "r");
            if (!pipe) return false;
            char buf[256];
            while (std::fgets(buf, sizeof(buf), pipe)) {
            }
            (void)::pclose(pipe);
        }
        const long long tol = std::max<long long>(1, *mx / 200);
        for (int i = 0; i < 10; ++i) {
            auto now = read_current();
            if (now && std::llabs(*now - value) <= tol) return true;
            ::usleep(50 * 1000);
        }
        return false;
    }

    bool try_priv_write(long long value) {
        if (base_path_ != "/sys/class/backlight" || device_name_.empty()) return false;
        for (char ch : device_name_) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.';
            if (!ok) return false;
        }
        const std::string cmd = "timeout 5 pkexec --disable-internal-agent /usr/bin/steamos-polkit-helpers/steamos-priv-write " +
                                (device_path() / "brightness").string() + " " +
                                std::to_string(value) + " 2>/dev/null";
        FILE* pipe = ::popen(cmd.c_str(), "r");
        if (!pipe) return false;
        // Drain stdout until EOF: closing the read end early gives the helper
        // SIGPIPE on its first printf (set -e/pipefail kills it before committing).
        char buf[256];
        while (std::fgets(buf, sizeof(buf), pipe)) {
        }
        (void)::pclose(pipe);
        // Verify by reading back (pclose status is unreliable under SA_NOCLDWAIT).
        auto now = read_long(device_path() / "brightness");
        return now && *now == value;
    }

    bool write_state(long long raw, long long mx) {
        if (state_path_.empty()) return false;
        std::error_code ec;
        std::filesystem::create_directories(state_path_.parent_path(), ec);
        auto tmp = state_path_;
        tmp += ".tmp";
        {
            std::ofstream out(tmp);
            if (!out) { log_state_fail(); return false; }
            out << raw << " " << mx << "\n";
            out.flush();
            if (!out) { log_state_fail(); return false; }
        }
        std::filesystem::rename(tmp, state_path_, ec);
        if (ec) { log_state_fail(); return false; }
        return true;
    }

    void log_hw_fail() {
        if (!logged_hw_fail_) {
            logged_hw_fail_ = true;
            std::cerr << "[deckglide] backlight hardware write failed\n";
        }
    }

    void log_state_fail() {
        if (!logged_state_fail_) {
            logged_state_fail_ = true;
            std::cerr << "[deckglide] backlight state save failed (continuing)\n";
        }
    }

    std::filesystem::path base_path_;
    std::filesystem::path state_path_;
    std::string device_name_;
    mutable int cur_fd_ = -1;
    mutable std::optional<long long> cached_max_;
    bool logged_hw_fail_ = false;
    bool logged_state_fail_ = false;
};

} // namespace deckglide

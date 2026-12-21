// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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

    const std::filesystem::path& state_path() const { return state_path_; }
    const std::string& device_name() const { return device_name_; }

    std::optional<long long> read_current() const {
        return device_name_.empty() ? std::nullopt : read_long(device_path() / "brightness");
    }
    std::optional<long long> read_max() const {
        return device_name_.empty() ? std::nullopt : read_long(device_path() / "max_brightness");
    }

    std::optional<Saved> load_saved() const {
        if (state_path_.empty()) return std::nullopt;
        std::ifstream in(state_path_);
        if (!in) return std::nullopt;
        long long raw = 0, mx = 0;
        // Bound like read_long: absurd values would overflow the scaling cast in restore_outcome.
        if (!(in >> raw >> mx) || raw < 0 || mx <= 0 || raw > 100000000LL || mx > 100000000LL)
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

    static std::optional<long long> read_long(const std::filesystem::path& p) {
        std::ifstream in(p);
        if (!in) return std::nullopt;
        long long v = 0;
        if (!(in >> v) || v < 0 || v > 100000000LL) return std::nullopt;
        return v;
    }

    void discover() {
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
        auto mx = read_max();
        if (!mx || *mx <= 0) return false;
        const long long pct = (value * 10000 + *mx / 2) / *mx;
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
        const long long tol = std::max<long long>(1, *mx / 200);
        for (int i = 0; i < 10; ++i) {
            auto now = read_long(device_path() / "brightness");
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
        const std::string cmd = "timeout 5 pkexec /usr/bin/steamos-polkit-helpers/steamos-priv-write " +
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
    bool logged_hw_fail_ = false;
    bool logged_state_fail_ = false;
};

} // namespace deckglide

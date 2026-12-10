// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace deckglide {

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
        if (!(in >> raw >> mx) || raw < 0 || mx <= 0) return std::nullopt;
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
        if (saved->max > 0 && saved->max != *cur_max)
            target = static_cast<long long>(
                (static_cast<double>(saved->raw) * static_cast<double>(*cur_max) / static_cast<double>(saved->max)) + 0.5);
        const long long lo = std::max<long long>(1, *cur_max / 100);
        target = std::clamp(target, lo, *cur_max);
        if (!write_brightness(target)) return out;
        RestoreInfo info;
        info.device = device_name_;
        info.raw = target;
        info.max = *cur_max;
        info.percent = static_cast<int>(target * 100 / *cur_max);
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
        std::ofstream out(device_path() / "brightness");
        if (!out) { log_hw_fail(); return false; }
        out << value << "\n";
        out.flush();
        if (!out) { log_hw_fail(); return false; }
        return true;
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

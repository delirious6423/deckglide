// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/types.h>
#include <utility>

namespace deckglide {

inline bool is_steam_comm(const std::string& proc) {
    return proc == "steam" || proc == "steamwebhelper" || proc == "gamescope-sessi";
}

inline bool is_steam_webhelper_comm(const std::string& proc) {
    return proc == "steamwebhelper";
}

// Fast Steam detector:
// 1) Checks cached PID in /proc/<pid>/comm (1 file read)
// 2) Checks ~/.steam/steam.pid (1 file read)
// 3) Periodically falls back to a full /proc scan (catches gamescope-session / flatpak Steam)
// Also exposes is_webhelper_running() so the brightness settle gate can wait
// until the real Steam UI (not just the updater or gamescope-session) is up.
class SteamWatcher {
public:
    explicit SteamWatcher(std::filesystem::path proc_root = "/proc")
        : proc_root_(std::move(proc_root)) {}

    bool is_running() {
        if (cached_pid_ > 0 && check_pid(cached_pid_, is_steam_comm)) {
            return true;
        }
        cached_pid_ = -1;

        // Fast-path: check ~/.steam/steam.pid before scanning /proc
        if (proc_root_ == "/proc") {
            if (const char* home = std::getenv("HOME"); home && *home) {
                std::ifstream pf(std::string(home) + "/.steam/steam.pid");
                pid_t pid = 0;
                if (pf && (pf >> pid) && pid > 0 && check_pid(pid, is_steam_comm)) {
                    cached_pid_ = pid;
                    return true;
                }
            }
        }

        // Full /proc scan only every 5th call (~10s) when ~/.steam/steam.pid is absent
        if (++scan_ticks_ < 5 && did_initial_scan_) {
            return false;
        }
        scan_ticks_ = 0;
        did_initial_scan_ = true;

        cached_pid_ = scan_for(is_steam_comm);
        return cached_pid_ > 0;
    }

    // True once any steamwebhelper process is alive (the real Steam client UI,
    // after any self-update/re-exec). Unthrottled on cache miss so the caller
    // sees steamwebhelper promptly; only intended to be polled while paused.
    bool is_webhelper_running() {
        if (cached_wh_pid_ > 0 && check_pid(cached_wh_pid_, is_steam_webhelper_comm)) {
            return true;
        }
        cached_wh_pid_ = scan_for(is_steam_webhelper_comm);
        return cached_wh_pid_ > 0;
    }

private:
    template <typename Pred>
    bool check_pid(pid_t pid, Pred pred) const {
        std::ifstream comm(proc_root_ / std::to_string(pid) / "comm");
        std::string proc;
        return comm && std::getline(comm, proc) && pred(proc);
    }

    template <typename Pred>
    pid_t scan_for(Pred pred) const {
        std::error_code ec;
        std::filesystem::directory_iterator it(proc_root_, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            const std::string name = it->path().filename().string();
            if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0]))) continue;

            std::ifstream comm(it->path() / "comm");
            std::string proc;
            if (comm && std::getline(comm, proc) && pred(proc)) {
                try { return std::stoi(name); } catch (...) { return -1; }
            }
        }
        return -1;
    }

    std::filesystem::path proc_root_;
    pid_t cached_pid_ = -1;
    pid_t cached_wh_pid_ = -1;
    int   scan_ticks_ = 0;
    bool  did_initial_scan_ = false;
};

inline bool is_steam_running() {
    SteamWatcher w;
    return w.is_running();
}

} // namespace deckglide

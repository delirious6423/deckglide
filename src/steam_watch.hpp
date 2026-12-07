// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/types.h>

namespace deckglide {

inline bool is_steam_comm(const std::string& proc) {
    return proc == "steam" || proc == "steamwebhelper" || proc == "gamescope-sessi";
}

// Fast Steam detector:
// 1) Checks cached PID in /proc/<pid>/comm (1 file read)
// 2) Checks ~/.steam/steam.pid (1 file read)
// 3) Periodically falls back to a full /proc scan (catches gamescope-session / flatpak Steam)
class SteamWatcher {
public:
    bool is_running() {
        if (cached_pid_ > 0 && check_pid(cached_pid_)) {
            return true;
        }
        cached_pid_ = -1;

        // Fast-path: check ~/.steam/steam.pid before scanning /proc
        if (const char* home = std::getenv("HOME"); home && *home) {
            std::ifstream pf(std::string(home) + "/.steam/steam.pid");
            pid_t pid = 0;
            if (pf && (pf >> pid) && pid > 0 && check_pid(pid)) {
                cached_pid_ = pid;
                return true;
            }
        }

        // Full /proc scan only every 5th call (~10s) when ~/.steam/steam.pid is absent
        if (++scan_ticks_ < 5 && did_initial_scan_) {
            return false;
        }
        scan_ticks_ = 0;
        did_initial_scan_ = true;

        std::error_code ec;
        std::filesystem::directory_iterator it("/proc", ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            const std::string name = it->path().filename().string();
            if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0]))) continue;

            std::ifstream comm(it->path() / "comm");
            std::string proc;
            if (comm && std::getline(comm, proc) && is_steam_comm(proc)) {
                try { cached_pid_ = std::stoi(name); } catch (...) { cached_pid_ = -1; }
                return true;
            }
        }
        return false;
    }

private:
    static bool check_pid(pid_t pid) {
        std::ifstream comm("/proc/" + std::to_string(pid) + "/comm");
        std::string proc;
        return comm && std::getline(comm, proc) && is_steam_comm(proc);
    }

    pid_t cached_pid_ = -1;
    int   scan_ticks_ = 0;
    bool  did_initial_scan_ = false;
};

inline bool is_steam_running() {
    SteamWatcher w;
    return w.is_running();
}

} // namespace deckglide

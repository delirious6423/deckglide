// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>

namespace deckglide {

// Scans /proc for running Steam client processes without spawning subprocesses.
inline bool is_steam_running() {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
        if (!entry.is_directory(ec)) continue;
        const std::string name = entry.path().filename().string();
        if (name.empty() || !std::isdigit(static_cast<unsigned char>(name[0]))) continue;

        std::ifstream comm(entry.path() / "comm");
        if (!comm) continue;
        std::string proc;
        if (!std::getline(comm, proc)) continue;

        if (proc == "steam" || proc == "steamwebhelper" || proc == "gamescope-sessi") {
            return true;
        }
    }
    return false;
}

} // namespace deckglide

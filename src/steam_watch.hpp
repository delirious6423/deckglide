// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <string>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>
#include <utility>

namespace deckglide {

inline bool is_steam_comm(const std::string& proc) {
    return proc == "steam" || proc == "steamwebhelper" || proc == "gamescope-sessi";
}

inline bool is_steam_webhelper_comm(const std::string& proc) {
    return proc == "steamwebhelper";
}

// Fast Steam detector:
// 1) Checks cached PID via pidfd_open() (1 poll(0) syscall, immune to PID reuse)
//    with /proc/<pid>/comm fallback when pidfd is unavailable or on fake proc roots.
// 2) Checks ~/.steam/steam.pid (1 stack-buffered open/read)
// 3) Periodically scans /proc via raw opendir/readdir + openat (zero std::filesystem allocs)
// Also exposes is_webhelper_running() so the brightness settle gate can wait
// until the real Steam UI (not just the updater or gamescope-session) is up.
class SteamWatcher {
public:
    explicit SteamWatcher(std::filesystem::path proc_root = "/proc")
        : proc_root_(std::move(proc_root)),
          use_pidfd_(proc_root_ == "/proc") {}

    ~SteamWatcher() {
        close_fd(cached_pidfd_);
        close_fd(cached_wh_pidfd_);
    }

    SteamWatcher(const SteamWatcher&) = delete;
    SteamWatcher& operator=(const SteamWatcher&) = delete;

    // Non-blocking pidfd for the tracked Steam process (or -1 if unavailable).
    // Callers can poll() on it while paused to wake immediately when Steam exits.
    int steam_pidfd() const { return cached_pidfd_; }
    int webhelper_pidfd() const { return cached_wh_pidfd_; }

    bool is_running() {
        const bool had_cached = (cached_pid_ > 0);
        if (had_cached && is_cached_alive(cached_pid_, cached_pidfd_, is_steam_comm)) {
            return true;
        }
        clear_cached(cached_pid_, cached_pidfd_);

        // Fast-path: check ~/.steam/steam.pid before scanning /proc
        if (use_pidfd_) {
            if (const char* home = std::getenv("HOME"); home && *home) {
                char ppath[512];
                const int plen = std::snprintf(ppath, sizeof(ppath), "%s/.steam/steam.pid", home);
                if (plen > 0 && static_cast<size_t>(plen) < sizeof(ppath)) {
                    int fd = ::open(ppath, O_RDONLY | O_CLOEXEC);
                    if (fd >= 0) {
                        char buf[32];
                        ssize_t n = 0;
                        do { n = ::read(fd, buf, sizeof(buf) - 1); } while (n < 0 && errno == EINTR);
                        ::close(fd);
                        if (n > 0) {
                            buf[n] = '\0';
                            char* end = nullptr;
                            long parsed = std::strtol(buf, &end, 10);
                            if (end != buf && parsed > 0 &&
                                check_pid(static_cast<pid_t>(parsed), is_steam_comm)) {
                                set_cached(cached_pid_, cached_pidfd_, static_cast<pid_t>(parsed), is_steam_comm);
                                return true;
                            }
                        }
                    }
                }
            }
        }

        // Full /proc scan only every 5th call (~10s) when ~/.steam/steam.pid is absent;
        // always scan immediately if a previously-cached Steam PID just exited (re-exec/sibling).
        if (!had_cached && ++scan_ticks_ < 5 && did_initial_scan_) {
            return false;
        }
        scan_ticks_ = 0;
        did_initial_scan_ = true;

        const pid_t found = scan_for(is_steam_comm);
        if (found > 0) {
            set_cached(cached_pid_, cached_pidfd_, found, is_steam_comm);
            return true;
        }
        return false;
    }

    // True once any steamwebhelper process is alive (the real Steam client UI,
    // after any self-update/re-exec). Unthrottled on cache miss so the caller
    // sees steamwebhelper promptly; only intended to be polled while paused.
    bool is_webhelper_running() {
        if (cached_wh_pid_ > 0 &&
            is_cached_alive(cached_wh_pid_, cached_wh_pidfd_, is_steam_webhelper_comm)) {
            return true;
        }
        clear_cached(cached_wh_pid_, cached_wh_pidfd_);
        const pid_t found = scan_for(is_steam_webhelper_comm);
        if (found > 0) {
            set_cached(cached_wh_pid_, cached_wh_pidfd_, found, is_steam_webhelper_comm);
            return true;
        }
        return false;
    }

private:
    static void close_fd(int& fd) {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    static void clear_cached(pid_t& pid, int& pidfd) {
        pid = -1;
        close_fd(pidfd);
    }

    template <typename Pred>
    void set_cached(pid_t& pid, int& pidfd, pid_t new_pid, Pred pred) {
        clear_cached(pid, pidfd);
        pid = new_pid;
        if (use_pidfd_ && new_pid > 0) {
#if defined(SYS_pidfd_open)
            int fd = static_cast<int>(::syscall(SYS_pidfd_open, new_pid, 0u));
            if (fd >= 0) {
                // Verify comm after opening pidfd to avoid racing a PID reuse.
                if (check_pid(new_pid, pred)) {
                    pidfd = fd;
                } else {
                    ::close(fd);
                }
            }
#endif
        }
    }

    template <typename Pred>
    bool is_cached_alive(pid_t pid, int pidfd, Pred pred) const {
        if (pidfd >= 0) {
            pollfd pfd{};
            pfd.fd = pidfd;
            pfd.events = POLLIN;
            int pr = ::poll(&pfd, 1, 0);
            if (pr == 0) return true; // still alive
            if (pr > 0) return false; // exited (POLLIN/POLLERR)
        }
        return check_pid(pid, pred);
    }

    template <typename Pred>
    static bool read_comm_fd(int fd, Pred pred) {
        char buf[64];
        ssize_t n = 0;
        do { n = ::read(fd, buf, sizeof(buf) - 1); } while (n < 0 && errno == EINTR);
        if (n <= 0) return false;
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) --n;
        buf[n] = '\0';
        return pred(std::string(buf, static_cast<size_t>(n)));
    }

    template <typename Pred>
    bool check_pid(pid_t pid, Pred pred) const {
        char path[256];
        const int len = std::snprintf(path, sizeof(path), "%s/%d/comm",
                                      proc_root_.c_str(), static_cast<int>(pid));
        if (len <= 0 || static_cast<size_t>(len) >= sizeof(path)) return false;
        int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        const bool ok = read_comm_fd(fd, pred);
        ::close(fd);
        return ok;
    }

    template <typename Pred>
    pid_t scan_for(Pred pred) const {
        DIR* dir = ::opendir(proc_root_.c_str());
        if (!dir) return -1;
        const int dfd = ::dirfd(dir);
        pid_t found = -1;
        while (struct dirent* ent = ::readdir(dir)) {
            if (ent->d_type != DT_DIR && ent->d_type != DT_UNKNOWN) continue;
            const char* name = ent->d_name;
            if (!std::isdigit(static_cast<unsigned char>(name[0]))) continue;
            char comm_rel[64];
            const int rlen = std::snprintf(comm_rel, sizeof(comm_rel), "%s/comm", name);
            if (rlen <= 0 || static_cast<size_t>(rlen) >= sizeof(comm_rel)) continue;
            int fd = ::openat(dfd, comm_rel, O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            const bool match = read_comm_fd(fd, pred);
            ::close(fd);
            if (match) {
                char* end = nullptr;
                long p = std::strtol(name, &end, 10);
                if (end != name && p > 0) {
                    found = static_cast<pid_t>(p);
                    break;
                }
            }
        }
        ::closedir(dir);
        return found;
    }

    std::filesystem::path proc_root_;
    bool  use_pidfd_ = true;
    pid_t cached_pid_ = -1;
    int   cached_pidfd_ = -1;
    pid_t cached_wh_pid_ = -1;
    int   cached_wh_pidfd_ = -1;
    int   scan_ticks_ = 0;
    bool  did_initial_scan_ = false;
};

inline bool is_steam_running() {
    SteamWatcher w;
    return w.is_running();
}

} // namespace deckglide

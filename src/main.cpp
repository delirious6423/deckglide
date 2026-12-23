// SPDX-License-Identifier: Apache-2.0
#include "brightness.hpp"
#include "config.hpp"
#include "dbus_client.hpp"
#include "double_tap.hpp"
#include "hid_deck.hpp"
#include "osk_ipc.hpp"
#include "pad_tracker.hpp"
#include "steam_watch.hpp"
#include "uinput_device.hpp"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <spawn.h>
#include <sys/inotify.h>
#include <thread>
#include <unistd.h>

extern char** environ;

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
    if (pid < 0) {
        std::cerr << "[deckglide] fork failed for shell command\n";
        return;
    }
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

// Direct posix_spawn launcher for built-in deckglide-osk (eliminates /bin/sh + pkill /proc scan).
class OskLauncher {
public:
    pid_t tracked_pid() const { return pid_; }
    const std::string& spawned_canon() const { return spawned_canon_; }

    bool is_builtin_alive() {
        if (pid_ <= 0) return false;
        auto clear_pid = [&]() { pid_ = -1; spawned_path_.clear(); spawned_canon_.clear(); };
        if (::kill(pid_, 0) != 0) { clear_pid(); return false; }
        // Guard against pid reuse: compare /proc/<pid>/exe with the spawned
        // path (works for renamed DECKGLIDE_OSK_BIN copies, unlike cmdline grep).
        if (!spawned_path_.empty()) {
            char exe_buf[4096];
            const ssize_t n = ::readlink(("/proc/" + std::to_string(pid_) + "/exe").c_str(),
                                         exe_buf, sizeof(exe_buf) - 1);
            if (n > 0) {
                std::string exe(exe_buf, static_cast<size_t>(n));
                const std::string deleted_suffix = " (deleted)";
                if (exe.size() > deleted_suffix.size() &&
                    exe.compare(exe.size() - deleted_suffix.size(), deleted_suffix.size(),
                                deleted_suffix) == 0)
                    exe.resize(exe.size() - deleted_suffix.size()); // binary replaced in place
                if (exe != spawned_canon_) { clear_pid(); return false; }
                return true;
            }
        }
        std::ifstream cmdline("/proc/" + std::to_string(pid_) + "/cmdline");
        std::string data((std::istreambuf_iterator<char>(cmdline)), std::istreambuf_iterator<char>());
        if (!data.empty() && data.find("deckglide-osk") == std::string::npos) {
            clear_pid();
            return false;
        }
        return true;
    }

    void toggle(const deckglide::Config& cfg, bool ipc_connected, bool& osk_maybe_open, bool dock_top = false) {
        if (cfg.osk_backend == "none") {
            if (ipc_connected) {
                close(cfg); // kill a builtin OSK stranded by a backend hot-reload
                osk_maybe_open = false;
            }
            return;
        }
        if (!cfg.uses_builtin_osk()) {
            if (osk_maybe_open) {
                close(cfg);
                osk_maybe_open = false;
                return;
            }
            std::string cmd = cfg.effective_osk_command();
            if (!cmd.empty()) {
                spawn_command(cmd);
                osk_maybe_open = true;
            }
            return;
        }
        if (ipc_connected || is_builtin_alive()) {
            close(cfg);
            osk_maybe_open = false;
            return;
        }
        spawned_path_.clear();
        spawned_canon_.clear(); // stale canon must not judge this spawn's peer
        std::string bin = deckglide::builtin_osk_binary_path();
        if (::access(bin.c_str(), X_OK) != 0) {
            std::cerr << "[deckglide] builtin OSK binary not found/executable: " << bin
                      << " — skipping spawn (reinstall or fix DECKGLIDE_OSK_BIN)\n";
            return;
        }
        std::string top_arg = "--top";
        char* argv_exec[3] = { bin.data(), dock_top ? top_arg.data() : nullptr, nullptr };
        posix_spawnattr_t attr{};
        posix_spawnattr_init(&attr);
        sigset_t def_sigs{};
        sigemptyset(&def_sigs);
        sigaddset(&def_sigs, SIGINT);
        sigaddset(&def_sigs, SIGTERM);
        sigaddset(&def_sigs, SIGHUP);
        sigaddset(&def_sigs, SIGCHLD);
        posix_spawnattr_setsigdefault(&attr, &def_sigs);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);

        pid_t child = -1;
        int rc = ::posix_spawn(&child, bin.c_str(), nullptr, &attr, argv_exec, environ);
        posix_spawnattr_destroy(&attr);
        if (rc == 0 && child > 0) {
            pid_ = child;
            spawned_path_ = bin;
            std::error_code ec;
            auto canon = std::filesystem::canonical(bin, ec);
            spawned_canon_ = ec ? bin : canon.string();
            osk_maybe_open = true;
        } else {
            // Fallback to configured shell command if binary path differs
            spawn_command(cfg.effective_osk_command());
            osk_maybe_open = true;
        }
    }

    // Kill the tracked builtin OSK regardless of the current backend setting
    // (backend hot-reload strand cleanup; close(cfg) with a non-builtin cfg
    // would only run the close command and leave pid_ alive).
    std::string osk_basename_quoted() const {
        std::string name = osk_basename();
        std::string out = "'";
        for (char ch : name) {
            if (ch == '\'') out += "'\\''";
            else out += ch;
        }
        return out + "'";
    }

    std::string osk_basename() const {
        if (spawned_path_.empty()) return "deckglide-osk";
        const size_t slash = spawned_path_.find_last_of('/');
        std::string name = slash == std::string::npos ? spawned_path_ : spawned_path_.substr(slash + 1);
        return name.empty() ? std::string("deckglide-osk") : name;
    }

    void kill_tracked() {
        if (is_builtin_alive()) {
            ::kill(pid_, SIGTERM);
            pid_ = -1;
        } else {
            spawn_command("pkill -x -- " + osk_basename_quoted() + " 2>/dev/null || true");
        }
        spawned_path_.clear();
        spawned_canon_.clear();
    }

    void close(const deckglide::Config& cfg) {
        // A tracked builtin pid is ours to kill regardless of backend: a
        // hot-reload to none/plasma/custom must not strand it.
        const std::string quoted_name = osk_basename_quoted(); // snapshot before clears
        const bool was_alive = is_builtin_alive();
        if (was_alive) ::kill(pid_, SIGTERM);
        pid_ = -1;
        spawned_path_.clear();
        spawned_canon_.clear();
        if (was_alive) return;
        if (cfg.uses_builtin_osk()) {
            // Fallback-spawned (no tracked pid): configured close command plus
            // by-name kill of the spawned basename (renamed copies included).
            std::string cmd = cfg.effective_osk_close_command();
            if (!cmd.empty()) spawn_command(cmd);
            spawn_command("pkill -x -- " + quoted_name + " 2>/dev/null || true");
            return;
        }
        std::string cmd = cfg.effective_osk_close_command();
        if (!cmd.empty()) spawn_command(cmd);
    }

private:
    pid_t pid_ = -1;
    std::string spawned_path_;
    std::string spawned_canon_;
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
            if (::inotify_add_watch(fd_, cfg_path.parent_path().c_str(),
                                    IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE) < 0)
                std::cerr << "[deckglide] warning: config watch failed — hot-reload via SIGHUP only\n";
        }
    }

    ~ConfigWatcher() {
        if (fd_ >= 0) ::close(fd_);
    }

    bool poll_changed() {
        if (fd_ >= 0) {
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
        return false;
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

    // Sync prev from physical state without losing debounce timestamps.
    void sync_preserving_fire(const deckglide::DeckState& st, bool l2_p, bool r2_p, bool lpad_p, bool rpad_p) {
        EdgeState saved = *this;
        sync_from(st, l2_p, r2_p, lpad_p, rpad_p);
        dpad_up.last_fire = saved.dpad_up.last_fire; dpad_down.last_fire = saved.dpad_down.last_fire;
        dpad_left.last_fire = saved.dpad_left.last_fire; dpad_right.last_fire = saved.dpad_right.last_fire;
        a.last_fire = saved.a.last_fire; b.last_fire = saved.b.last_fire;
        x.last_fire = saved.x.last_fire; y.last_fire = saved.y.last_fire;
        l1.last_fire = saved.l1.last_fire; r1.last_fire = saved.r1.last_fire;
        l2.last_fire = saved.l2.last_fire; r2.last_fire = saved.r2.last_fire;
        l3.last_fire = saved.l3.last_fire; r3.last_fire = saved.r3.last_fire;
        l4.last_fire = saved.l4.last_fire; r4.last_fire = saved.r4.last_fire;
        l5.last_fire = saved.l5.last_fire; r5.last_fire = saved.r5.last_fire;
        options.last_fire = saved.options.last_fire; quick_access.last_fire = saved.quick_access.last_fire;
        lpad_press.last_fire = saved.lpad_press.last_fire; rpad_press.last_fire = saved.rpad_press.last_fire;
    }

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
                   OskLauncher& osk_launcher, bool ipc_connected, bool dock_top,
                   bool& osk_maybe_open, Clock::time_point now) {
    constexpr auto kCmdDebounce = std::chrono::milliseconds(250);
    switch (act.kind) {
        case deckglide::ActionBinding::Kind::KEY:
            if (pressed && act.code < KEY_CNT) frame_keys.set(act.code);
            break;
        case deckglide::ActionBinding::Kind::OSK:
            if (pressed && !edge.prev && (now - edge.last_fire) >= kCmdDebounce) {
                osk_launcher.toggle(cfg, ipc_connected, osk_maybe_open, dock_top);
                edge.last_fire = now;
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

std::string capture_command(const std::string& cmd) {
    std::string out;
    FILE* pipe = ::popen((cmd + " 2>/dev/null").c_str(), "r");
    if (!pipe) return out;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), pipe)) out += buf;
    ::pclose(pipe);
    return out;
}

int run_doctor() {
    int failures = 0;
    auto pass = [&](const std::string& what, const std::string& detail = "") {
        std::cout << "[ OK ] " << what << (detail.empty() ? "" : ": ") << detail << "\n";
    };
    auto warn = [&](const std::string& what, const std::string& detail = "") {
        std::cout << "[WARN] " << what << (detail.empty() ? "" : ": ") << detail << "\n";
    };
    auto fail = [&](const std::string& what, const std::string& hint) {
        ++failures;
        std::cout << "[FAIL] " << what << "\n       fix: " << hint << "\n";
    };

    // HID controller device
    {
        bool any = false, deck_node = false, deck_accessible = false;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator("/dev", ec)) {
            const std::string name = e.path().filename().string();
            if (name.rfind("hidraw", 0) != 0) continue;
            any = true;
            // Identify the Deck controller node (28de:1205) via its sysfs device link.
            std::error_code ec3;
            auto target = std::filesystem::read_symlink(e.path().parent_path() / ("class/hidraw/" + name + "/device"), ec3);
            const std::string tstr = ec3 ? "" : target.string();
            std::error_code ec4;
            auto target2 = std::filesystem::read_symlink("/sys/class/hidraw/" + name + "/device", ec4);
            const std::string t2 = ec4 ? "" : target2.string();
            const std::string combined = tstr + t2;
            const bool is_deck = combined.find(":28DE:1205") != std::string::npos ||
                                 combined.find(":28de:1205") != std::string::npos;
            if (is_deck) {
                deck_node = true;
                if (::access(e.path().c_str(), R_OK | W_OK) == 0) deck_accessible = true;
            }
        }
        if (!any) fail("hidraw device", "no /dev/hidraw* found; connect the Steam Deck controller / check the kernel hid driver");
        else if (!deck_node) fail("hidraw device identity", "no Steam Deck controller (28de:1205) hidraw node found; daemon needs that specific device");
        else if (!deck_accessible) fail("hidraw permissions", "Steam Deck hidraw node not readable+writable; SteamOS normally grants deck access — check udev rules/permissions");
        else pass("hidraw device", "Steam Deck controller (28de:1205) present and accessible");
    }
    // uinput
    if (::access("/dev/uinput", W_OK) == 0) pass("uinput", "/dev/uinput writable");
    else fail("uinput", "/dev/uinput not writable; ensure the uinput kernel module is loaded and permissions allow deck");

    const auto cfg_path = deckglide::default_config_path();
    // Read-only: don't let load_config create a default file as a side effect.
    deckglide::Config cfg = (!cfg_path.empty() && std::filesystem::exists(cfg_path))
        ? deckglide::load_config(cfg_path) : deckglide::Config{};
    std::cout << "[INFO] config: " << (cfg_path.empty() ? "(none)" : cfg_path.string())
              << " (config_version=" << cfg.config_version
              << ", osk_backend=" << cfg.osk_backend << ")\n";
    if (!cfg_path.empty() && !std::filesystem::exists(cfg_path))
        warn("config file missing", "will be created with defaults on first daemon run");

    // OSK binary vs backend
    if (cfg.osk_backend == "builtin") {
        const std::string osk_bin = deckglide::builtin_osk_binary_path();
        bool ok = ::access(osk_bin.c_str(), X_OK) == 0;
        if (ok) pass("builtin OSK binary", "deckglide-osk executable found");
        else fail("builtin OSK binary", "deckglide-osk not found; re-run install.sh (or set osk_backend = plasma/none)");
    } else if (cfg.osk_backend == "custom") {
        if (!cfg.osk_command.empty()) pass("custom OSK command", "configured");
        else fail("custom OSK command", "osk_command is empty while osk_backend = custom");
    } else {
        pass("OSK backend", cfg.osk_backend + " (no builtin binary required)");
    }

    // KWin virtual-desktop script (only required for double-tap gestures)
    if (cfg.desktop_double_tap) {
        const char* home = std::getenv("HOME");
        const std::filesystem::path script =
            std::filesystem::path(home ? home : "") /
            ".local/share/kwin/scripts/deckglide-virtual-desktops/contents/code/main.js";
        if (std::filesystem::exists(script)) pass("KWin script installed", script.string());
        else fail("KWin script installed", "script missing; re-run install.sh or set desktop_double_tap = false");
        const bool have_kread = !capture_command("command -v kreadconfig6").empty();
        const bool have_qdbus = !capture_command("command -v qdbus6").empty();
        const std::string enabled =
            capture_command("kreadconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled");
        if (!have_kread) warn("KWin script enabled", "kreadconfig6 not found — cannot verify");
        else if (enabled.find("true") != std::string::npos) pass("KWin script enabled", "kwinrc Plugins flag is true");
        else fail("KWin script enabled", "enable via install.sh (kwriteconfig6 + KWin reconfigure) or run: deckglide --doctor after reinstall");
        const std::string names = capture_command(
            "qdbus6 org.kde.kglobalaccel /component/kwin org.kde.kglobalaccel.Component.shortcutNames");
        bool names_ok = have_qdbus;
        for (const char* n : {"DeckGlide: Next Desktop", "DeckGlide: Previous Desktop",
                              "DeckGlide: Remove Current Desktop"}) {
            if (names.find(n) == std::string::npos) names_ok = false;
        }
        if (!have_qdbus) warn("KWin shortcuts registered", "qdbus6 not found — cannot verify");
        else if (names_ok) pass("KWin shortcuts registered", "all three DeckGlide shortcuts present");
        else fail("KWin shortcuts registered", "shortcuts missing from kglobalaccel; re-run install.sh and KWin reconfigure (verify with qdbus6 shortcutNames)");
    } else {
        pass("KWin script", "not required (desktop_double_tap = false)");
    }

    // Backlight
    if (cfg.brightness_remember) {
        deckglide::BacklightTracker tracker;
        if (!tracker.device_name().empty()) pass("backlight device", tracker.device_name());
        else fail("backlight device", "no usable /sys/class/backlight device found");
        const auto state = tracker.state_path();
        if (!state.empty() && std::filesystem::exists(state)) {
            if (tracker.load_saved()) pass("brightness state", state.string() + " readable");
            else warn("brightness state", state.string() + " unreadable/corrupt — current brightness will be adopted");
        } else {
            warn("brightness state", "no saved state yet — current brightness will be adopted on first run");
        }
    } else {
        pass("backlight memory", "disabled (brightness_remember = false)");
    }

    // Steam (warning only: pausing is by design)
    {
        deckglide::SteamWatcher watcher;
        if (watcher.is_running())
            warn("Steam is running", "deckglide daemon pauses/yields while Steam runs (normal in Gaming Mode)");
        else pass("Steam", "not running");
    }

    std::cout << (failures == 0 ? "[deckglide] doctor: all checks passed\n"
                                 : "[deckglide] doctor: " + std::to_string(failures) + " failure(s)\n");
    return failures == 0 ? 0 : 1;
}

int run_restore_brightness() {
    const auto cfg_path = deckglide::default_config_path();
    const deckglide::Config cfg = (!cfg_path.empty() && std::filesystem::exists(cfg_path))
        ? deckglide::load_config(cfg_path) : deckglide::Config{};
    if (!cfg.brightness_remember) return 0;

    deckglide::BacklightTracker backlight;
    auto outcome = backlight.restore_outcome();
    if (outcome.info) {
        std::cout << "[deckglide] backlight " << outcome.info->device << ": restored "
                  << outcome.info->percent << "% (" << outcome.info->raw << "/" << outcome.info->max << ")\n"
                  << std::flush;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            std::cout << "deckglide " << deckglide::kDeckGlideVersion << " (Apache-2.0 License) — Lightweight Desktop Mode controller replacement for Steam Deck\n"
                      << "Config: " << deckglide::default_config_path() << "\n"
                      << "Run 'deckglide --doctor' for read-only diagnostics, or '--restore-brightness' to apply saved brightness once.\n";
            return 0;
        }
        if (arg == "--doctor") {
            return run_doctor();
        }
        if (arg == "--restore-brightness") {
            return run_restore_brightness();
        }
        if (arg == "-v" || arg == "--version") {
            std::cout << "deckglide " << deckglide::kDeckGlideVersion << "\n";
            return 0;
        }
    }

    install_signals();

    const auto cfg_path = deckglide::default_config_path();
    deckglide::Config cfg = deckglide::load_config(cfg_path);
    ConfigWatcher watcher(cfg_path);

    std::cout << "[deckglide] v" << deckglide::kDeckGlideVersion << " started (config: " << cfg_path
              << ", scroll=" << cfg.lpad_scroll_mode
              << ", osk=" << cfg.osk_backend
              << ", auto_pause_steam=" << (cfg.auto_pause_steam ? "true" : "false")
              << ")\n" << std::flush;

    deckglide::HidDeck hid;
    deckglide::UinputDesktop desktop_dev;
    deckglide::UinputGamepad gamepad_dev;
    deckglide::SteamWatcher steam_watcher;
    deckglide::OskServer osk_server;
    OskLauncher osk_launcher;
    // A previous daemon may have died by signal leaving its tracked OSK alive;
    // two survivors would ping-pong the single IPC slot forever. Clear them.
    spawn_command("pkill -x deckglide-osk 2>/dev/null || true");
    spawn_command("pkill -f '(^|/)deckglide-osk( |$)' 2>/dev/null || true");
    if (!osk_server.start()) {
        std::cerr << "[deckglide] warning: failed to start OSK IPC socket\n";
    }
    bool was_osk_connected = false;
    deckglide::FrameRing opening_ring;
    bool opening_buffer = false;
    bool opening_toggle_prev = false; // OSK-toggle button level last frame of the spawn window
    bool opening_menu_prev = false;   // Menu level last frame (Menu-OSK fires on release)
    Clock::time_point custom_spawn_since{}; // custom-backend expected-window start (2s expiry)
    Clock::time_point opening_menu_since{}; // Menu press start in window (tap vs long-hold)
    Clock::time_point opening_since{};
    deckglide::OskInputFrame last_osk_sent{};
    bool have_last_osk_sent = false;
    Clock::time_point last_osk_send{};
    bool suppress_a_after_osk = false;
    bool suppress_b_after_osk = false;
    bool suppress_lpad_after_osk = false;
    bool suppress_rpad_after_osk = false;
    bool suppress_l3_after_osk = false, suppress_r4_after_osk = false;
    bool suppress_l5_after_osk = false, suppress_r5_after_osk = false;
    const bool debug_pad = (std::getenv("DECKGLIDE_DEBUG_PAD") != nullptr &&
                            std::string(std::getenv("DECKGLIDE_DEBUG_PAD")) == "1");
    auto last_debug_pad_log = Clock::time_point{};
    deckglide::DeckState st{};
    deckglide::PadTracker lpad, rpad;
    TriggerTracker ltrig, rtrig;
    EdgeState edges{};
    deckglide::BacklightTracker backlight;
    deckglide::DoubleTapDetector dt_l1, dt_r1;
    deckglide::HoldBothDetector hold_both;
    constexpr int64_t kDesktopDeleteHoldMs = 800;
    const auto loop_start = Clock::now();
    bool startup_restore_done = false;
    bool bright_saved_during_pause = false;
    std::optional<deckglide::BacklightTracker::Saved> bright_saved_at_start;
    std::optional<long long> bright_initial_current = backlight.read_current(); // startup baseline for user-won detection
    int bright_restore_tries = 0;
    long long last_startup_bright_try_ms = 0;
    Clock::time_point last_bright_try{};
    bool bright_resume_pending = false; // resume restore failed; poll-save must not overwrite saved value
    bool bright_seeded_this_tick_ = false; // helper seeded the pending baseline this tick (defer restore)
    int bright_resume_tries = 0;        // exponential backoff for the resume retry
    std::optional<long long> bright_pending_baseline; // panel value when pending began (user-change detect)
    bool need_hid_frame_sync = true;    // resync edges/chords from first frame after HID (re)open
    std::optional<deckglide::BacklightTracker::Saved> bright_saved_at_pause;
    auto last_bright_poll_tick = loop_start;
    // Steam-entry settle gate (see BrightnessSettleGate): active whenever
    // paused_for_steam or steam_osk_coexist, so Steam's auto-applied entry
    // brightness is never adopted over the memorised Desktop value.
    deckglide::BrightnessSettleGate bright_gate;
    const bool debug_bright = (std::getenv("DECKGLIDE_DEBUG_BRIGHTNESS") != nullptr &&
                               std::string(std::getenv("DECKGLIDE_DEBUG_BRIGHTNESS")) == "1");
    auto bright_now_ms = [&]() {
        return static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch())
                .count());
    };
    auto fire_desktop_switch = [](bool next) {
        const char* name = next ? "DeckGlide: Next Desktop" : "DeckGlide: Previous Desktop";
        const char* fb = next ? "nextDesktop" : "previousDesktop";
        if (deckglide::shared_dbus_client().invoke_kwin_shortcut(name, fb)) return;
        // Fallback when libsystemd.so.0 / sd-bus is unavailable.
        // invokeShortcut exits 0 even for unknown shortcuts, so gate on shortcutNames.
        spawn_command(std::string("if /usr/bin/qdbus6 org.kde.kglobalaccel /component/kwin "
                                  "org.kde.kglobalaccel.Component.shortcutNames 2>/dev/null | /usr/bin/grep -qxF \"") +
                      name + "\"; then /usr/bin/qdbus6 org.kde.kglobalaccel /component/kwin "
                             "org.kde.kglobalaccel.Component.invokeShortcut \"" +
                      name + "\"; else /usr/bin/qdbus6 org.kde.KWin /KWin org.kde.KWin." + fb + "; fi");
    };
    auto fire_desktop_delete = []() {
        const char* name = "DeckGlide: Remove Current Desktop";
        if (deckglide::shared_dbus_client().invoke_kwin_shortcut(name, nullptr)) return;
        spawn_command(std::string("if /usr/bin/qdbus6 org.kde.kglobalaccel /component/kwin "
                                  "org.kde.kglobalaccel.Component.shortcutNames 2>/dev/null | /usr/bin/grep -qxF \"") +
                      name + "\"; then /usr/bin/qdbus6 org.kde.kglobalaccel /component/kwin "
                             "org.kde.kglobalaccel.Component.invokeShortcut \"" +
                      name + "\"; else echo \"[deckglide] remove-desktop shortcut unavailable\" >&2; fi");
    };
    // Capture current panel brightness as the saved value ONLY when it is a
    // genuine user change (or startup restore already completed / no saved
    // value exists): firmware-default panel values during the pre-restore
    // window must never overwrite the remembered brightness.
    auto capture_brightness_if_user_won = [&]() {
        if (!cfg.brightness_remember) return false;
        // Inside the Steam-entry settle window any observed change is Steam's
        // auto-applied entry value, not a user change: never adopt it here.
        // (Pause-entry ordering in the Steam check arms the gate first, so a
        // fresh Gamescope-session daemon cannot capture before the gate.)
        if (bright_gate.active() && !bright_gate.elapsed(bright_now_ms())) {
            if (debug_bright)
                std::cout << "[deckglide] brightness: capture skipped ("
                          << (bright_gate.ui_ready() ? "Steam-entry settle" : "waiting for Steam UI")
                          << ")\n" << std::flush;
            return false;
        }
        if (bright_resume_pending) {
            // A failed resume restore is awaiting retry: only a genuine user
            // change since the pending baseline may be captured (and clears
            // pending); anything else leaves saved value + pending intact.
            auto cur = backlight.read_current();
            if (!bright_pending_baseline && cur) {
                if (deckglide::brightness_user_won(bright_initial_current, cur)) {
                    // Panel changed since boot while baseline was unreadable:
                    // this is a user change, not the firmware default. Adopt it.
                    const bool saved = backlight.poll_and_save();
                    const bool persisted =
                        saved || (backlight.load_saved() && backlight.load_saved()->raw == *cur);
                    if (persisted) {
                        bright_resume_pending = false;
                        bright_resume_tries = 0;
                        bright_pending_baseline.reset();
                    }
                    return persisted;
                }
                bright_pending_baseline = cur; // seed-and-defer
                bright_seeded_this_tick_ = true;
                return false;
            }
            if (bright_pending_baseline && cur && *cur != *bright_pending_baseline) {
                const bool saved = backlight.poll_and_save();
                const bool persisted =
                    saved || (backlight.load_saved() && backlight.load_saved()->raw == *cur);
                if (persisted) {
                    bright_resume_pending = false;
                    bright_resume_tries = 0;
                    bright_pending_baseline.reset();
                }
                return persisted;
            }
            return false;
        }
        if (startup_restore_done || !backlight.load_saved()) return backlight.poll_and_save();
        return deckglide::brightness_user_won(bright_initial_current,
                                              backlight.read_current()) &&
               backlight.poll_and_save();
    };
    auto do_brightness_restore = [&]() {
        auto outcome = backlight.restore_outcome();
        if (outcome.info)
            std::cout << "[deckglide] backlight " << outcome.info->device << ": restored "
                      << outcome.info->percent << "% (" << outcome.info->raw << "/" << outcome.info->max << ")\n" << std::flush;
        if (outcome.completed()) {
            bright_resume_pending = false;
            bright_resume_tries = 0;
            bright_pending_baseline.reset();
        }
        return outcome.completed();
    };
    // Adopt a genuine user brightness change while a resume restore is
    // pending. Pending clears only when the value actually persisted
    // (written now or already saved), so a failed persist keeps the
    // pending protection alive for the next retry instead of letting a
    // later restore clobber the panel. Returns whether it persisted.
    auto adopt_pending_brightness = [&](const std::optional<long long>& cur) {
        const bool saved = backlight.poll_and_save();
        const bool persisted =
            saved || (cur && backlight.load_saved() && backlight.load_saved()->raw == *cur);
        if (persisted) {
            bright_resume_pending = false;
            bright_resume_tries = 0;
            bright_pending_baseline.reset();
        }
        return persisted;
    };
    auto mark_bright_resume_pending = [&]() {
        if (!bright_resume_pending) {
            bright_resume_tries = 0;
            bright_pending_baseline = backlight.read_current();
        }
        bright_resume_pending = true; // preserve tries/baseline across repeated marks (suspend cycles)
    };
    // Settle-end entry apply (unified last-change-wins): once Steam's entry
    // value has been seeded (and thereby neutralised), write the memorised
    // value to the panel so Game Mode carries the Desktop brightness, then
    // re-seed the adoption baseline to the applied value so a later deliberate
    // Quick Access change is detected against it. Returns the new panel
    // value when an apply happened, std::nullopt otherwise.
    auto apply_saved_after_settle = [&](const std::optional<long long>& cur)
        -> std::optional<long long> {
        if (!cfg.brightness_remember || !cur || !bright_gate.active()) return std::nullopt;
        auto saved = backlight.load_saved();
        if (!saved || saved->raw == *cur) return std::nullopt;
        if (debug_bright)
            std::cout << "[deckglide] brightness: applying saved " << saved->raw
                      << " over Steam entry value " << *cur << "\n" << std::flush;
        if (!do_brightness_restore()) return std::nullopt;
        auto now_cur = backlight.read_current();
        if (now_cur) bright_gate.reseed_baseline(now_cur);
        return now_cur;
    };

    bool gamepad_mode = false;
    bool paused_for_steam = false;
    bool steam_osk_coexist = false;
    bool initial_steam_checked = (cfg.steam_mode == "ignore");
    bool coexist_chord_prev = false;
    bool osk_maybe_open = false;

    // Chord & hold trackers
    bool steam_held = false;
    bool steam_chord_used = false;
    bool chord_x_prev = false, chord_r1_prev = false;
    bool chord_bright_up_prev = false, chord_bright_dn_prev = false;
    bool chord_b_holding = false, chord_b_fired = false, chord_b_prev = false;
    Clock::time_point chord_b_start{};
    Clock::time_point chord_bright_last{};
    bool chord_bright_fired = false; // true only after a genuine in-chord rising edge fired

    bool menu_holding = false, menu_toggled = false;
    bool menu_needs_release = false; // Menu held across a resync: no fresh hold until released
    Clock::time_point menu_start{};

    auto last_periodic    = Clock::time_point{};
    auto last_dev_retry   = Clock::time_point{};
    auto last_steam_check = Clock::time_point{};
    auto last_lizard_keep = Clock::now();
    auto last_hid_activity = Clock::now();
    int64_t last_boot_ms  = boottime_ms();

    // Buttons whose KEY-level bindings must not leak after OSK close/reset until released.
    uint32_t suppress_held_mask = 0;
    auto held_buttons_mask = [&](bool l2p, bool r2p) -> uint32_t {
        uint32_t m = 0;
        auto bit = [&](int i, bool on) { if (on) m |= (1u << i); };
        bit(0, st.dpad_up); bit(1, st.dpad_down); bit(2, st.dpad_left); bit(3, st.dpad_right);
        bit(4, st.x); bit(5, st.y); bit(6, st.l1); bit(7, st.r1); bit(8, l2p); bit(9, r2p);
        bit(10, st.r3); bit(11, st.l4); bit(12, st.options); bit(13, st.quick_access);
        return m;
    };
    auto seed_chord_prev = [&]() {
        chord_x_prev = st.x;
        chord_r1_prev = st.r1;
        const double lsy_c = apply_deadzone(st.lstick_y, 0.4);
        chord_bright_up_prev = st.dpad_up || lsy_c > 0.0;
        chord_bright_dn_prev = st.dpad_down || lsy_c < 0.0;
        chord_b_prev = st.b;
        coexist_chord_prev = (st.quick_access && st.x) || (st.steam && st.l5);
        chord_b_holding = chord_b_fired = false;
        chord_bright_fired = false;
    };
    auto reset_all_inputs = [&]() {
        const bool l2_p = ltrig.pulled, r2_p = rtrig.pulled;
        const bool lpad_p = lpad.soft_pressed, rpad_p = rpad.soft_pressed;
        hid.invalidate_cache();
        desktop_dev.release_all_keys();
        gamepad_dev.release_all();
        lpad.reset();
        rpad.reset();
        ltrig.reset();
        rtrig.reset();
        // Preserve debounce timestamps; sync prev so held buttons need release+repress.
        edges.sync_preserving_fire(st, l2_p, r2_p, lpad_p, rpad_p);
        dt_l1.reset();
        dt_r1.reset();
        hold_both.reset();
        steam_held = steam_chord_used = false;
        seed_chord_prev();
        menu_holding = menu_toggled = false;
        menu_needs_release = st.menu;
        // Recompute OSK suppression from current physical state (never stale across transitions).
        // Pad suppression also arms on raw force above the soft-press threshold:
        // the 3-frame debounce must not mature into a click after the sync.
        auto pad_force_held = [&](bool touch, uint16_t force, double thr) {
            return thr > 0.0 && touch && static_cast<double>(force) / 32767.0 >= thr;
        };
        suppress_a_after_osk = st.a;
        suppress_b_after_osk = st.b;
        suppress_lpad_after_osk =
            lpad_p || st.lpad_press || pad_force_held(st.lpad_touch, st.lpad_force, cfg.lpad_click_force);
        suppress_rpad_after_osk =
            rpad_p || st.rpad_press || pad_force_held(st.rpad_touch, st.rpad_force, cfg.rpad_click_force);
        suppress_l3_after_osk = st.l3;
        suppress_r4_after_osk = st.r4;
        suppress_l5_after_osk = st.l5;
        suppress_r5_after_osk = st.r5;
        suppress_held_mask = held_buttons_mask(l2_p, r2_p);
        if (!osk_launcher.is_builtin_alive() &&
            !(osk_maybe_open && cfg.uses_builtin_osk())) {
            // No spawn in flight: safe to abandon any opening window. With a
            // live spawn (pid_-tracked), keep buffering until it connects or
            // the opening timeout/cancel aborts it (resetting here orphaned it).
            if (!osk_server.is_connected() && cfg.uses_builtin_osk()) osk_maybe_open = false;
            opening_buffer = false;
            opening_ring.clear();
        }
    };

    auto handle_system_resume = [&](Clock::time_point now) {
        std::cout << "[deckglide] system resume detected — re-initializing controller state\n" << std::flush;
        if (hid.is_open()) {
            hid.set_lizard_mode(false);
            last_lizard_keep = now;
        }
        reset_all_inputs();
        need_hid_frame_sync = true; // resync from first post-resume frame, not stale pre-suspend st
        if (bright_seeded_this_tick_) {
            bright_seeded_this_tick_ = false;
            return; // helper seeded the baseline this tick: defer restore one cycle
        }
        if (!paused_for_steam && cfg.brightness_remember && startup_restore_done) {
            // A user brightness change made while a resume restore was pending
            // must win over the stale saved value (mirror periodic retry check).
            bool user_changed = false;
            if (bright_resume_pending && !bright_pending_baseline) {
                if (auto cur = backlight.read_current()) {
                    if (deckglide::brightness_user_won(bright_initial_current, cur)) {
                        adopt_pending_brightness(cur); // adopt user change, don't seed over it
                        return;
                    }
                    bright_pending_baseline = cur; // seed now, defer restore one cycle
                    last_bright_try = now;
                    return;
                }
            }
            if (bright_resume_pending && bright_pending_baseline) {
                auto cur = backlight.read_current();
                user_changed = cur && *cur != *bright_pending_baseline;
            }
            if (user_changed) {
                adopt_pending_brightness(backlight.read_current());
            } else {
                last_bright_try = now;
                if (!do_brightness_restore()) mark_bright_resume_pending();
            }
        }
    };

    while (g_running) {
        auto now = Clock::now();
        // Suspend gap check every iteration (not just on the steady-clock
        // 500ms periodic tick, which freezes during suspend and can lag
        // ~500ms of awake time after wake processing stale edges).
        {
            const int64_t boot_top = boottime_ms();
            if (boot_top - last_boot_ms < 3000) {
                last_boot_ms = boot_top; // baseline tracks continuously (no periodic-tick lag)
            } else {
                handle_system_resume(now);
                // Stamp AFTER handling: the handler can block seconds in
                // brightness restore; a pre-handle stamp would look like a
                // fresh suspend gap next iteration and spuriously re-fire.
                last_boot_ms = boottime_ms();
            }
        }

        // Periodic 500ms housekeeping: suspend/resume check & config hot-reload
        const bool periodic_due = (now - last_periodic) >= std::chrono::milliseconds(500);
        if (periodic_due) {
            last_periodic = now;
            const int64_t boot_now = boottime_ms();
            if (boot_now - last_boot_ms >= 3000) handle_system_resume(now);
            last_boot_ms = boottime_ms(); // fresh read: handler may have blocked
            if (cfg.brightness_remember) {
                // Poll-and-save runs always (even in startup grace / Steam pause) to capture
                // user changes; only restore WRITES are gated on grace expiry + !paused.
                // A change during grace is user-won: save it and skip the pending restore.
                if (!startup_restore_done && !bright_saved_at_start)
                    bright_saved_at_start = backlight.load_saved();
                const bool poll_due = (now - last_bright_poll_tick) >= std::chrono::seconds(1);
                if (poll_due) {
                    last_bright_poll_tick = now;
                    if (!startup_restore_done) {
                        auto cur = backlight.read_current();
                        if (!bright_initial_current && cur) bright_initial_current = cur;
                        // Paused/coexisting: during the Steam-entry settle window
                        // a changed panel value is Steam's auto-applied entry
                        // brightness — seed it as the adoption baseline (never
                        // save it) and skip adoption until it settles. After
                        // seeding, only changes vs that baseline are user-won.
                        bool settle_blocked = false;
                        if (bright_gate.active()) {
                            if (bright_gate.seed_baseline(bright_now_ms(), cur)) {
                                bright_initial_current = cur;
                                if (debug_bright)
                                    std::cout << "[deckglide] brightness: settle baseline seeded at "
                                              << (cur ? *cur : -1) << "\n" << std::flush;
                                // Carry the memorised value into Game Mode:
                                // overwrite Steam's entry value on the panel and
                                // adopt against the applied value from here on.
                                if (auto applied = apply_saved_after_settle(cur)) {
                                    cur = applied;
                                    bright_initial_current = applied;
                                }
                            }
                            settle_blocked = !bright_gate.elapsed(bright_now_ms());
                        }
                        const bool user_won = !settle_blocked &&
                                              deckglide::brightness_user_won(bright_initial_current, cur);
                        if (user_won) {
                            backlight.poll_and_save();
                            startup_restore_done = true; // skip pending restore
                            bright_saved_at_start = backlight.load_saved();
                            if (paused_for_steam) bright_saved_during_pause = true;
                        } else if (!bright_saved_at_start && !settle_blocked) {
                            backlight.poll_and_save(); // missing state: adopt current
                            bright_saved_at_start = backlight.load_saved();
                        }
                    } else if (!bright_resume_pending) {
                        if (bright_gate.active() && !bright_gate.elapsed(bright_now_ms())) {
                            if (debug_bright)
                                std::cout << "[deckglide] brightness: poll adoption skipped ("
                                          << (bright_gate.ui_ready() ? "Steam-entry settle" : "waiting for Steam UI")
                                          << ")\n" << std::flush;
                        } else {
                            // Paused/coexisting after settle: seed the baseline
                            // on the first post-settle poll, then adopt only
                            // changes vs that baseline — the seeded entry value
                            // itself must not be saved over the Desktop value.
                            auto cur = backlight.read_current();
                            if (bright_gate.seed_baseline(bright_now_ms(), cur)) {
                                if (auto applied = apply_saved_after_settle(cur)) cur = applied;
                            }
                            const bool adopt = !bright_gate.active() ||
                                               bright_gate.adoptable(bright_now_ms(), cur);
                            if (adopt && backlight.poll_and_save() && paused_for_steam)
                                bright_saved_during_pause = true;
                        }
                    }
                }
                if (bright_resume_pending && !paused_for_steam) {
                    const long long delay_s =
                        std::min<long long>(30LL << std::min(bright_resume_tries, 3), 300);
                    if ((now - last_bright_try) >= std::chrono::seconds(delay_s)) {
                        last_bright_try = now;
                        auto cur_now = backlight.read_current();
                        bool seeded_now = false;
                        if (!bright_pending_baseline && cur_now &&
                            deckglide::brightness_user_won(bright_initial_current, cur_now)) {
                            // User changed brightness while the device was unreadable:
                            // adopt it now instead of seeding over it.
                            adopt_pending_brightness(cur_now);
                            seeded_now = true; // skip restore this cycle (value adopted)
                        } else if (!bright_pending_baseline && cur_now) {
                            // Baseline was unreadable when pending began; seed it
                            // now and defer one attempt instead of clobbering.
                            bright_pending_baseline = cur_now;
                            seeded_now = true;
                        }
                        const bool user_changed =
                            bright_pending_baseline && cur_now && *cur_now != *bright_pending_baseline;
                        if (seeded_now) {
                            // re-check next retry cycle against the seeded baseline
                        } else if (user_changed) {
                            // User changed brightness while pending: adopt theirs.
                            adopt_pending_brightness(cur_now);
                        } else if (bright_resume_tries >= 5) {
                            // Give up: adopt current panel value as the saved baseline.
                            backlight.poll_and_save();
                            bright_resume_pending = false;
                            bright_resume_tries = 0;
                            bright_pending_baseline.reset();
                        } else if (do_brightness_restore()) {
                            backlight.poll_and_save();
                            last_bright_poll_tick = now;
                        } else {
                            ++bright_resume_tries;
                        }
                    }
                }
            }
        }

        if (g_reload.exchange(false) || (periodic_due && watcher.poll_changed())) {
            const bool was_brightness_remember = cfg.brightness_remember;
            const std::string was_steam_mode = cfg.steam_mode;
            const std::string was_osk_backend = cfg.osk_backend;
            const deckglide::Config prev_cfg_snapshot = cfg;
            cfg = deckglide::load_config(cfg_path, &cfg);
            if (was_osk_backend != cfg.osk_backend &&
                (osk_server.is_connected() || osk_maybe_open)) {
                // Backend changed with an OSK live: close the PREVIOUS backend's
                // OSK (its close semantics), and drop our IPC client either way
                // (close_client triggers the normal close-suppression next loop).
                osk_launcher.close(prev_cfg_snapshot);
                osk_server.close_client();
                osk_maybe_open = false;
            }
            if (cfg.steam_mode != was_steam_mode)
                last_steam_check = Clock::time_point{}; // re-evaluate coexistence promptly
            if (!was_brightness_remember && cfg.brightness_remember) {
                startup_restore_done = false;
                bright_saved_at_start.reset();
                bright_saved_during_pause = false;
                bright_initial_current = backlight.read_current();
                bright_restore_tries = 0;
                last_startup_bright_try_ms = 0;
                bright_resume_pending = false;
                if (!paused_for_steam && !steam_osk_coexist) bright_gate.exit_pause();
            }
            if (!cfg.auto_pause_steam && paused_for_steam) {
                paused_for_steam = false;
                bright_gate.exit_pause();
            }
            reset_all_inputs();
            std::cout << "[deckglide] reloaded config (scroll=" << cfg.lpad_scroll_mode
                      << ", rpad_sens=" << cfg.rpad_sensitivity
                      << ", lpad_sens=" << cfg.lpad_scroll_sens << ")\n" << std::flush;
        }

        // Check Steam running state immediately on first loop, then every 2 seconds (yield | osk_only | ignore)
        if (cfg.steam_mode != "ignore" &&
            (!initial_steam_checked || (now - last_steam_check) >= std::chrono::seconds(2))) {
            initial_steam_checked = true;
            last_steam_check = now;
            const bool steam_up = steam_watcher.is_running();
            if (cfg.steam_mode == "yield") {
                steam_osk_coexist = false;
                if (steam_up && !paused_for_steam) {
                    std::cout << "[deckglide] Steam detected — pausing and yielding controller\n" << std::flush;
                    // Arm the settle gate BEFORE the entry capture: in a fresh
                    // Gamescope session Steam may already have applied its
                    // entry brightness, and capturing it here would overwrite
                    // the memorised Desktop value before the gate ever sees it.
                    // Wait for steamwebhelper before counting down 12s so a
                    // slow Steam self-update cannot expire the gate early.
                    // (Desktop changes are saved by the 1s poll while unpaused;
                    // a sub-second poll-gap change is the only casualty.)
                    const bool wh_up = steam_watcher.is_webhelper_running();
                    bright_gate.enter_pause(bright_now_ms(), wh_up);
                    if (debug_bright && !wh_up)
                        std::cout << "[deckglide] brightness: waiting for Steam UI (steamwebhelper) before settle\n"
                                  << std::flush;
                    if (!bright_resume_pending) capture_brightness_if_user_won();
                    bright_saved_during_pause = false;
                    bright_saved_at_pause = backlight.load_saved();
                    if (osk_server.is_connected() || osk_maybe_open) {
                        osk_server.close_client();
                        osk_launcher.close(cfg);
                    }
                    reset_all_inputs();
                    desktop_dev.close_device();
                    gamepad_dev.close_device();
                    hid.close_device(false);
                    paused_for_steam = true;
                } else if (steam_up && paused_for_steam) {
                    const bool wh_up = steam_watcher.is_webhelper_running();
                    if (bright_gate.update_ui_ready(wh_up, bright_now_ms()) && debug_bright)
                        std::cout << "[deckglide] brightness: Steam UI detected — starting settle window\n"
                                  << std::flush;
                } else if (!steam_up && paused_for_steam) {
                    std::cout << "[deckglide] Steam exited — resuming controls\n" << std::flush;
                    paused_for_steam = false;
                    osk_maybe_open = false;
                    dt_l1.reset();
                    dt_r1.reset();
                    hold_both.reset();
                    osk_launcher.close(cfg);
                    const int64_t boot_pre_sleep = boottime_ms();
                    std::this_thread::sleep_for(std::chrono::milliseconds(800));
                    now = Clock::now();
                    bool suspend_restore_attempted = false;
                    if (boottime_ms() - boot_pre_sleep >= 3000) {
                        suspend_restore_attempted =
                            cfg.brightness_remember && startup_restore_done;
                        // Suspended inside the sleep: capture any pause-end
                        // brightness FIRST (user-won must not be clobbered by
                        // the handler's restore attempt), clear pending, then
                        // run full resume handling.
                        if (cfg.brightness_remember) {
                            if (capture_brightness_if_user_won()) bright_saved_during_pause = true;
                        }
                        handle_system_resume(now);
                    }
                    last_boot_ms = boottime_ms();
                    last_periodic = now;
                    last_steam_check = now;
                    // Final capture before restoring: a Gaming Mode change in the last
                    // poll gap (or a failed save) must still win over the restore.
                    if (cfg.brightness_remember && !suspend_restore_attempted) {
                        if (capture_brightness_if_user_won()) bright_saved_during_pause = true;
                        auto cur = backlight.read_current();
                        const bool rescue_user_won =
                            bright_resume_pending && bright_pending_baseline
                                ? (cur && *cur != *bright_pending_baseline)
                                : deckglide::brightness_user_won(bright_initial_current, cur);
                        // Short pause still inside the settle window: the
                        // differing value is Steam's entry apply, not a user
                        // change — do not let the rescue claim it as saved.
                        if (bright_saved_at_pause && cur && *cur != bright_saved_at_pause->raw &&
                            rescue_user_won && bright_gate.elapsed(bright_now_ms()))
                            bright_saved_during_pause = true;
                    }
                    // Never overwrite a value saved during the pause (Gaming Mode change wins).
                    if (bright_seeded_this_tick_) {
                        bright_seeded_this_tick_ = false; // defer: pending retry re-checks next cycle
                    } else if (bright_saved_during_pause) {
                        startup_restore_done = true;
                    } else if (!suspend_restore_attempted && !startup_restore_done) {
                        if (cfg.brightness_remember && do_brightness_restore())
                            startup_restore_done = true;
                    } else if (!suspend_restore_attempted && cfg.brightness_remember) {
                        last_bright_try = now;
                        if (!do_brightness_restore()) mark_bright_resume_pending();
                    }
                    bright_saved_during_pause = false;
                    bright_gate.exit_pause();
                }
            } else if (cfg.steam_mode == "osk_only") {
                paused_for_steam = false;
                if (steam_up && !steam_osk_coexist) {
                    std::cout << "[deckglide] Steam detected — entering OSK-only Gaming Mode standby (QuickAccess+X or Steam+L5)\n" << std::flush;
                    reset_all_inputs();
                    gamepad_dev.close_device();
                    steam_osk_coexist = true;
                    const bool wh_up = steam_watcher.is_webhelper_running();
                    bright_gate.enter_pause(bright_now_ms(), wh_up);
                    if (debug_bright && !wh_up)
                        std::cout << "[deckglide] brightness: waiting for Steam UI (steamwebhelper) before settle\n"
                                  << std::flush;
                } else if (steam_up && steam_osk_coexist) {
                    const bool wh_up = steam_watcher.is_webhelper_running();
                    if (bright_gate.update_ui_ready(wh_up, bright_now_ms()) && debug_bright)
                        std::cout << "[deckglide] brightness: Steam UI detected — starting settle window\n"
                                  << std::flush;
                } else if (!steam_up && steam_osk_coexist) {
                    std::cout << "[deckglide] Steam exited — restoring full Desktop Mode controls\n" << std::flush;
                    steam_osk_coexist = false;
                    bright_gate.exit_pause();
                    if (hid.is_open()) hid.set_lizard_mode(false);
                }
            }
        } else if (cfg.steam_mode == "ignore") {
            initial_steam_checked = true;
            paused_for_steam = false;
            steam_osk_coexist = false;
            bright_gate.exit_pause();
        }

        // Apply saved brightness immediately on startup once Steam state is known
        // (no 3s grace delay and no 30s CLOCK_MONOTONIC cold-boot stall).
        if (cfg.brightness_remember && initial_steam_checked &&
            deckglide::startup_brightness_restore_due(startup_restore_done,
                                                      paused_for_steam || bright_gate.active(),
                                                      bright_restore_tries,
                                                      bright_now_ms(),
                                                      last_startup_bright_try_ms)) {
            ++bright_restore_tries;
            last_startup_bright_try_ms = bright_now_ms();
            // Re-check right before restoring: a change since startup is user-won.
            auto cur = backlight.read_current();
            if (deckglide::brightness_user_won(bright_initial_current, cur)) {
                backlight.poll_and_save();
                startup_restore_done = true;
            } else if (do_brightness_restore()) {
                startup_restore_done = true;
                backlight.poll_and_save();
                last_bright_poll_tick = now;
            }
            last_boot_ms = boottime_ms(); // fresh read: restore may have blocked
        }

        if (paused_for_steam) {
            const int spfd = steam_watcher.steam_pidfd();
            if (spfd >= 0) {
                pollfd pfd{};
                pfd.fd = spfd;
                pfd.events = POLLIN;
                const int pr = ::poll(&pfd, 1, 250);
                if (pr > 0) last_steam_check = Clock::time_point{}; // wake immediately on Steam exit
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            continue;
        }

        auto drain_osk_commands = [&]() {
            deckglide::OskCommand cmd{};
            for (int i = 0; i < 64 && osk_server.recv_cmd(cmd); ++i) { // capped per loop
                if (cmd.type == deckglide::OskCmdType::KEY_TAP) {
                    const bool meta    = (cmd.flags & deckglide::OSK_MOD_META)  != 0;
                    const bool ctrl    = (cmd.flags & deckglide::OSK_MOD_CTRL)  != 0;
                    const bool alt     = (cmd.flags & deckglide::OSK_MOD_ALT)   != 0;
                    const bool ralt    = (cmd.flags & deckglide::OSK_MOD_RALT)  != 0;
                    const bool shifted = (cmd.flags & deckglide::OSK_MOD_SHIFT) != 0;
                    const bool any_mod = meta || ctrl || alt || ralt || shifted;
                    if (meta)    desktop_dev.set_key(KEY_LEFTMETA,  true);
                    if (ctrl)    desktop_dev.set_key(KEY_LEFTCTRL,  true);
                    if (alt)     desktop_dev.set_key(KEY_LEFTALT,   true);
                    if (ralt)    desktop_dev.set_key(KEY_RIGHTALT,  true);
                    if (shifted) desktop_dev.set_key(KEY_LEFTSHIFT, true);
                    if (any_mod) desktop_dev.sync();

                    desktop_dev.tap_key(cmd.code);

                    if (shifted) desktop_dev.set_key(KEY_LEFTSHIFT, false);
                    if (ralt)    desktop_dev.set_key(KEY_RIGHTALT,  false);
                    if (alt)     desktop_dev.set_key(KEY_LEFTALT,   false);
                    if (ctrl)    desktop_dev.set_key(KEY_LEFTCTRL,  false);
                    if (meta)    desktop_dev.set_key(KEY_LEFTMETA,  false);
                    if (any_mod) desktop_dev.sync();
                } else if (cmd.type == deckglide::OskCmdType::HAPTIC && cfg.haptics_enabled) {
                    const uint16_t dur = (cmd.value == 0)
                        ? static_cast<uint16_t>(cfg.haptics_click_us)
                        : std::min<uint16_t>(cmd.value, 5000);
                    hid.pulse_haptic(static_cast<uint8_t>(cmd.code & 1u), dur);
                } else if (cmd.type == deckglide::OskCmdType::WORD_DELETE) {
                    // Emit Ctrl+Backspace so the target app decides word boundaries
                    desktop_dev.set_key(KEY_LEFTCTRL, true);
                    desktop_dev.set_key(KEY_BACKSPACE, true);
                    desktop_dev.sync();
                    desktop_dev.set_key(KEY_BACKSPACE, false);
                    desktop_dev.set_key(KEY_LEFTCTRL, false);
                    desktop_dev.sync();
                } else if (cmd.type == deckglide::OskCmdType::CLOSE) {
                    osk_server.close_client();
                }
            }
        };

        if (osk_server.is_connected()) drain_osk_commands(); // even if HID unavailable below

        // Ensure HID is open (required); uinput retries are throttled and must NOT
        // block hid.poll_state below, so Menu-hold escape stays reachable.
        // Downstream uinput calls no-op while a device is closed.
        if (!hid.is_open()) {
            if (!hid.open_device()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            last_lizard_keep = Clock::now();
            need_hid_frame_sync = true; // first polled frame seeds edges/chords (no phantom first-frame edges)
            std::cout << "[deckglide] acquired Steam Deck controller\n" << std::flush;
        }
        if ((!desktop_dev.is_open() || (gamepad_mode && !gamepad_dev.is_open() && !steam_osk_coexist)) &&
            (now - last_dev_retry) >= std::chrono::milliseconds(500)) {
            last_dev_retry = now;
            if (!desktop_dev.is_open()) desktop_dev.open_device();
            if (gamepad_mode && !gamepad_dev.is_open()) gamepad_dev.open_device();
        }

        if (!steam_osk_coexist && (now - last_lizard_keep) >= std::chrono::seconds(2)) {
            hid.keep_lizard_disabled();
            last_lizard_keep = now;
        }

        // Adaptive idle pacing: after 2s of complete inactivity in Desktop Mode,
        // sleep ~20ms between non-blocking hidraw drains (50Hz instead of 250Hz)
        // while keeping the OSK socket immediately wakeable. Any non-idle frame
        // snaps straight back to zero-latency 250Hz; hidraw's 64-report kernel
        // ring buffer and poll_state's edge-preserving drain ensure no press is lost.
        const bool can_idle_pace =
            !need_hid_frame_sync && !gamepad_mode && !steam_osk_coexist &&
            !osk_server.is_connected() && !was_osk_connected && !opening_buffer &&
            !steam_held && !menu_holding && !hold_both.active() &&
            !rpad.soft_pressed && !lpad.soft_pressed &&
            rpad.dx == 0.0 && rpad.dy == 0.0 &&
            lpad.dx == 0.0 && lpad.dy == 0.0 && lpad.ang_vel == 0.0 &&
            apply_deadzone(st.rstick_x, cfg.stick_deadzone) == 0.0 &&
            apply_deadzone(st.rstick_y, cfg.stick_deadzone) == 0.0 &&
            apply_deadzone(st.lstick_x, cfg.stick_deadzone) == 0.0 &&
            apply_deadzone(st.lstick_y, cfg.stick_deadzone) == 0.0 &&
            (now - last_hid_activity) >= std::chrono::seconds(2);

        bool payload_changed = true;
        bool osk_accept_ready = false;
        bool osk_client_ready = false;
        int rc = 0;
        if (can_idle_pace) {
            pollfd pfds[2]{};
            int nfds = 0;
            const int lfd = osk_server.listen_fd();
            const int cfd = osk_server.client_fd();
            if (lfd >= 0) { pfds[nfds++] = {lfd, POLLIN, 0}; }
            if (cfd >= 0) { pfds[nfds++] = {cfd, POLLIN, 0}; }
            if (nfds > 0) {
                const int pr = ::poll(pfds, nfds, 20);
                if (pr > 0) {
                    int idx = 0;
                    if (lfd >= 0) { if (pfds[idx].revents & POLLIN) osk_accept_ready = true; ++idx; }
                    if (cfd >= 0) { if (pfds[idx].revents & (POLLIN | POLLHUP | POLLERR)) osk_client_ready = true; }
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (!osk_accept_ready && !osk_client_ready) {
                rc = hid.poll_state(st, 0, payload_changed,
                                    osk_server.listen_fd(), &osk_accept_ready,
                                    osk_server.client_fd(), &osk_client_ready,
                                    true);
            }
        } else {
            rc = hid.poll_state(st, 50, payload_changed,
                                osk_server.listen_fd(), &osk_accept_ready,
                                osk_server.client_fd(), &osk_client_ready,
                                !gamepad_mode);
        }
        {
            const bool osk_client_expected = opening_buffer || osk_maybe_open ||
                                             osk_launcher.is_builtin_alive();
            const bool osk_backend_ok = cfg.osk_backend != "plasma" && cfg.osk_backend != "none";
            if (osk_accept_ready && !osk_backend_ok && osk_server.poll_accept_reject()) {
                // plasma/none: consume+close pending connections so poll_state
                // stops returning instantly forever (backlog busy-spin).
            }
            if (osk_accept_ready && osk_backend_ok && !osk_client_expected &&
                !osk_server.is_connected() && osk_server.poll_accept()) {
                std::cerr << "[deckglide] rejecting unexpected OSK client (no spawn expected)\n";
                osk_server.close_client();
            }
            if (osk_accept_ready && osk_backend_ok && osk_server.is_connected() &&
                osk_server.poll_accept_reject()) {
                std::cerr << "[deckglide] dropped duplicate OSK client connection\n";
            }
            if (osk_accept_ready && osk_backend_ok && osk_client_expected &&
                !osk_server.is_connected() && osk_server.poll_accept()) {
            const pid_t peer = osk_server.peer_pid();
            const pid_t tracked_pre = osk_launcher.tracked_pid();
            const bool tracked_alive =
                tracked_pre > 0 && osk_launcher.is_builtin_alive(); // generation check (clears stale pid)
            bool peer_ok = true;
            if (tracked_pre > 0) {
                peer_ok = tracked_alive && peer == tracked_pre; // fail-closed, generation-checked
            } else if (!osk_launcher.spawned_canon().empty()) {
                peer_ok = false; // known canon: unknown/readlink-failed peers rejected
                if (peer > 0) {
                    char exe_buf[4096];
                    const ssize_t en = ::readlink(("/proc/" + std::to_string(peer) + "/exe").c_str(),
                                                  exe_buf, sizeof(exe_buf) - 1);
                    if (en > 0) {
                        std::string exe(exe_buf, static_cast<size_t>(en));
                        const std::string deleted_suffix = " (deleted)";
                        if (exe.size() > deleted_suffix.size() &&
                            exe.compare(exe.size() - deleted_suffix.size(), deleted_suffix.size(),
                                        deleted_suffix) == 0)
                            exe.resize(exe.size() - deleted_suffix.size());
                        peer_ok = (exe == osk_launcher.spawned_canon());
                    }
                }
            } else if (cfg.osk_backend == "builtin") {
                // Untracked builtin spawn: require the genuine binary basename.
                peer_ok = false;
                if (peer > 0) {
                    char exe_buf[4096];
                    const ssize_t en = ::readlink(("/proc/" + std::to_string(peer) + "/exe").c_str(),
                                                  exe_buf, sizeof(exe_buf) - 1);
                    if (en > 0) {
                        std::string exe(exe_buf, static_cast<size_t>(en));
                        const std::string deleted_suffix = " (deleted)";
                        if (exe.size() > deleted_suffix.size() &&
                            exe.compare(exe.size() - deleted_suffix.size(), deleted_suffix.size(),
                                        deleted_suffix) == 0)
                            exe.resize(exe.size() - deleted_suffix.size());
                        const size_t slash = exe.find_last_of('/');
                        const std::string base = slash == std::string::npos ? exe : exe.substr(slash + 1);
                        peer_ok = (base == "deckglide-osk");
                    }
                }
            }
            // custom backend + empty canon: accepted (user-configured command)
            if (!peer_ok) {
                std::cerr << "[deckglide] rejecting OSK client pid " << peer
                          << " (tracked spawn pid " << tracked_pre << ")\n";
                osk_server.close_client();
            } else {
            desktop_dev.release_all_keys();
            if (gamepad_mode) gamepad_dev.release_all();
            dt_l1.reset();
            dt_r1.reset();
            hold_both.reset();
            // Clear stale chord/menu timers so OSK dwell time cannot fire them on close.
            menu_holding = menu_toggled = false;
            menu_needs_release = st.menu;
            steam_held = false;
            steam_chord_used = false;
            chord_b_start = Clock::time_point{};
            seed_chord_prev();
            have_last_osk_sent = false; // always send first frame after connect
            // Replay frames buffered during the spawn window, in order.
            {
                deckglide::OskInputFrame rf{};
                size_t replayed = 0;
                while (opening_ring.pop_front(rf)) {
                    osk_server.send_frame(rf);
                    ++replayed;
                }
                if (replayed > 0)
                    std::cout << "[deckglide] replayed " << replayed
                              << " buffered OSK frames (overwritten=" << opening_ring.overwritten() << ")\n" << std::flush;
                opening_buffer = false;
            }
            was_osk_connected = true;
            std::cout << "[deckglide] OSK overlay connected\n" << std::flush;
            while (osk_server.poll_accept_reject()) {
            } // drain any queued duplicate connections same-iteration
            }
        }
        }
        if (osk_client_ready && osk_server.is_connected()) {
            drain_osk_commands();
        }
        if (rc < 0) {
            reset_all_inputs();
            hid.close_device(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        if (rc == 0) continue;
        if (need_hid_frame_sync) {
            // Seed all edge/chord/suppression state from this fresh frame so
            // buttons held across (re)open/resume need a release + fresh press
            // instead of firing phantom actions/double-taps on frame one.
            // Derived trigger state must be recomputed from the fresh frame
            // first: reset_all_inputs seeds edges from ltrig.pulled, which is
            // stale (pre-gap) until update() runs on this frame.
            need_hid_frame_sync = false;
            (void)ltrig.update(st.l2, st.l_trigg, cfg.trigger_click_threshold);
            (void)rtrig.update(st.r2, st.r_trigg, cfg.trigger_click_threshold);
            reset_all_inputs();
        }

        // Idle fast-path: skip all math & key-loop work when the 250Hz HID frame is identical
        // and no inertia, stick motion, holds, or OSK session are active.
        const bool any_digital_held =
            st.a || st.b || st.x || st.y || st.l1 || st.r1 || st.l2 || st.r2 ||
            st.dpad_up || st.dpad_down || st.dpad_left || st.dpad_right ||
            st.menu || st.options || st.steam || st.quick_access ||
            st.l3 || st.r3 || st.l4 || st.r4 || st.l5 || st.r5 ||
            st.lpad_press || st.rpad_press || st.lpad_touch || st.rpad_touch;
        if (!payload_changed && !any_digital_held && !osk_server.is_connected() && !was_osk_connected && !opening_buffer &&
            !steam_held && !menu_holding && !hold_both.active() &&
            !rpad.soft_pressed && !lpad.soft_pressed &&
            rpad.dx == 0.0 && rpad.dy == 0.0 && lpad.dx == 0.0 && lpad.dy == 0.0 && lpad.ang_vel == 0.0 &&
            apply_deadzone(st.rstick_x, cfg.stick_deadzone) == 0.0 &&
            apply_deadzone(st.rstick_y, cfg.stick_deadzone) == 0.0) {
            continue;
        }

        const bool l2_pulled = ltrig.update(st.l2, st.l_trigg, cfg.trigger_click_threshold);
        const bool r2_pulled = rtrig.update(st.r2, st.r_trigg, cfg.trigger_click_threshold);
        // Gate idle-pacing wakeup on actual effective input rather than raw
        // payload_changed: real Deck sticks often rest slightly above hidraw's
        // 0.8% analog_quiet threshold while still well inside stick_deadzone.
        const bool any_effective_input =
            st.a || st.b || st.x || st.y || st.l1 || st.r1 || st.l2 || st.r2 ||
            st.dpad_up || st.dpad_down || st.dpad_left || st.dpad_right ||
            st.menu || st.options || st.steam || st.quick_access ||
            st.l3 || st.r3 || st.l4 || st.r4 || st.l5 || st.r5 ||
            st.lpad_press || st.rpad_press || st.lpad_touch || st.rpad_touch ||
            l2_pulled || r2_pulled ||
            apply_deadzone(st.lstick_x, cfg.stick_deadzone) != 0.0 ||
            apply_deadzone(st.lstick_y, cfg.stick_deadzone) != 0.0 ||
            apply_deadzone(st.rstick_x, cfg.stick_deadzone) != 0.0 ||
            apply_deadzone(st.rstick_y, cfg.stick_deadzone) != 0.0 ||
            osk_server.is_connected() || was_osk_connected || opening_buffer ||
            steam_held || menu_holding || hold_both.active() ||
            rpad.soft_pressed || lpad.soft_pressed ||
            rpad.dx != 0.0 || rpad.dy != 0.0 ||
            lpad.dx != 0.0 || lpad.dy != 0.0 || lpad.ang_vel != 0.0;
        if (any_effective_input) {
            last_hid_activity = now;
        }

        auto build_osk_frame = [&](bool lpad_press, bool rpad_press) {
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
            if (lpad_press) frm.buttons |= deckglide::OSK_BTN_LPAD_PRESS;
            if (rpad_press) frm.buttons |= deckglide::OSK_BTN_RPAD_PRESS;
            if (st.l3)          frm.buttons |= deckglide::OSK_BTN_L3;
            if (st.r3)          frm.buttons |= deckglide::OSK_BTN_R3;
            if (st.l4 && cfg.bind.l4.kind == deckglide::ActionBinding::Kind::KEY)
                frm.buttons |= deckglide::OSK_BTN_L4;
            if (st.r4)          frm.buttons |= deckglide::OSK_BTN_R4;
            if (st.l5)          frm.buttons |= deckglide::OSK_BTN_L5;
            if (st.r5)          frm.buttons |= deckglide::OSK_BTN_R5;
            if (st.quick_access) frm.buttons |= deckglide::OSK_BTN_QUICK_ACCESS;
            // Allow external L4 command binding (e.g. voice dictation) to trigger even while OSK is open
            if (cfg.bind.l4.kind == deckglide::ActionBinding::Kind::CMD) {
                std::bitset<KEY_CNT> dummy_keys{};
                bool dummy_open = false;
                handle_button(cfg, cfg.bind.l4, st.l4, edges.l4, dummy_keys, osk_launcher, true, false, dummy_open, now);
            }
            frm.lpad_x   = st.lpad_x;
            frm.lpad_y   = st.lpad_y;
            frm.rpad_x   = st.rpad_x;
            frm.rpad_y   = st.rpad_y;
            frm.lstick_x   = st.lstick_x;
            frm.lstick_y   = st.lstick_y;
            frm.lpad_force = st.lpad_force;
            frm.rpad_force = st.rpad_force;
            return frm;
        };

        // Opening window: OSK spawned but not yet connected. Buffer frames (no desktop
        // leak) and replay on connect; give up after 2s so a failed spawn cannot wedge.
        if (osk_maybe_open && !opening_buffer && !osk_server.is_connected() && !was_osk_connected &&
            cfg.osk_backend == "builtin") {
            opening_buffer = true;
            opening_since = now;
            opening_ring.clear();
            opening_toggle_prev = true; // the spawning press itself is not a cancel
            opening_menu_prev = st.menu; // pre-held Menu is not a fresh press (no artificial tap)
            opening_menu_since = Clock::time_point{};
        }
        if (!osk_maybe_open) opening_buffer = false;
        if (cfg.osk_backend == "custom" && osk_maybe_open && !osk_server.is_connected()) {
            if (custom_spawn_since == Clock::time_point{}) custom_spawn_since = now;
            else if ((now - custom_spawn_since) >= std::chrono::seconds(2)) {
                osk_maybe_open = false; // expected window expired; late connects rejected
                custom_spawn_since = Clock::time_point{};
            }
        } else {
            custom_spawn_since = Clock::time_point{};
        }
        if (opening_buffer && !osk_server.is_connected()) {
            // Shared abort path (timeout or toggle-cancel): resync edges/chords
            // so buttons pressed during the window don't rising-fire on resume
            // (or instant-fire Menu mode-toggle), and reset frozen pad trackers.
            auto abort_opening = [&]() {
                opening_buffer = false;
                osk_maybe_open = false;
                opening_ring.clear();
                {
                    const bool lp2 = lpad.soft_pressed, rp2 = rpad.soft_pressed;
                    edges.sync_preserving_fire(st, l2_pulled, r2_pulled, lp2, rp2);
                }
                seed_chord_prev();
                menu_holding = menu_toggled = false;
                menu_needs_release = st.menu;
                dt_l1.reset();
                dt_r1.reset();
                hold_both.reset();
                auto pad_force_held = [&](bool touch, uint16_t force, double thr) {
                    return thr > 0.0 && touch && static_cast<double>(force) / 32767.0 >= thr;
                };
                suppress_lpad_after_osk = lpad.soft_pressed || st.lpad_press ||
                    pad_force_held(st.lpad_touch, st.lpad_force, cfg.lpad_click_force);
                suppress_rpad_after_osk = rpad.soft_pressed || st.rpad_press ||
                    pad_force_held(st.rpad_touch, st.rpad_force, cfg.rpad_click_force);
                suppress_held_mask = held_buttons_mask(l2_pulled, r2_pulled);
                suppress_a_after_osk = st.a;
                suppress_b_after_osk = st.b;
                suppress_l3_after_osk = st.l3;
                suppress_r4_after_osk = st.r4;
                suppress_l5_after_osk = st.l5;
                suppress_r5_after_osk = st.r5;
                lpad.reset();
                rpad.reset();
            };
            // Re-pressing the OSK-toggle button during the spawn window cancels
            // the spawn instead of being buffered and replayed into the OSK as a
            // fresh X edge (which it would read as Backspace).
            auto osk_toggle_held = [&]() {
                using K = deckglide::ActionBinding::Kind;
                auto is_osk = [](const deckglide::ActionBinding& b) { return b.kind == K::OSK; };
                return (is_osk(cfg.bind.a) && st.a) || (is_osk(cfg.bind.b) && st.b) ||
                       (is_osk(cfg.bind.x) && st.x) || (is_osk(cfg.bind.y) && st.y) ||
                       (is_osk(cfg.bind.l1) && st.l1) || (is_osk(cfg.bind.r1) && st.r1) ||
                       (is_osk(cfg.bind.l2) && l2_pulled) || (is_osk(cfg.bind.r2) && r2_pulled) ||
                       (is_osk(cfg.bind.l3) && st.l3) || (is_osk(cfg.bind.r3) && st.r3) ||
                       (is_osk(cfg.bind.l4) && st.l4) || (is_osk(cfg.bind.r4) && st.r4) ||
                       (is_osk(cfg.bind.l5) && st.l5) || (is_osk(cfg.bind.r5) && st.r5) ||
                       // Menu-OSK fires on release (menu block), not press: excluded here.
                       (is_osk(cfg.bind.options) && st.options) ||
                       (is_osk(cfg.bind.quick_access) && st.quick_access) ||
                       (is_osk(cfg.bind.lpad_press) && lpad.soft_pressed) ||
                       (is_osk(cfg.bind.rpad_press) && rpad.soft_pressed) ||
                       (is_osk(cfg.bind.dpad_up) && st.dpad_up) ||
                       (is_osk(cfg.bind.dpad_down) && st.dpad_down) ||
                       (is_osk(cfg.bind.dpad_left) && st.dpad_left) ||
                       (is_osk(cfg.bind.dpad_right) && st.dpad_right) ||
                       (steam_osk_coexist && ((st.quick_access && st.x) || (st.steam && st.l5))) ||
                       (st.steam && st.x); // Steam+X toggles unconditionally (chord layer)
            };
            if (st.menu && !opening_menu_prev) opening_menu_since = now;
            const bool menu_tap = opening_menu_prev && !st.menu && opening_menu_since != Clock::time_point{} &&
                                  std::chrono::duration_cast<std::chrono::milliseconds>(now - opening_menu_since).count() <
                                      cfg.mode_hold_ms;
            const bool menu_cancel = cfg.bind.menu.kind == deckglide::ActionBinding::Kind::OSK && menu_tap;
            if (!st.menu) opening_menu_since = Clock::time_point{};
            opening_menu_prev = st.menu;
            const bool toggle_cancel = (osk_toggle_held() && !opening_toggle_prev) || menu_cancel;
            opening_toggle_prev = osk_toggle_held();
            if (toggle_cancel) {
                std::cerr << "[deckglide] OSK spawn cancelled by toggle button\n";
                osk_launcher.close(cfg);
                abort_opening();
            } else if ((now - opening_since) >= std::chrono::seconds(2)) {
                std::cerr << "[deckglide] OSK did not connect within 2s — assuming spawn failed, resuming\n";
                osk_launcher.close(cfg); // a slow spawn may still connect later; kill it now
                abort_opening();
            } else {
                const bool rp = rpad.update_press(st.rpad_press, st.rpad_touch, st.rpad_force, cfg.rpad_click_force, now);
                const bool lp = lpad.update_press(st.lpad_press, st.lpad_touch, st.lpad_force, cfg.lpad_click_force, now);
                rpad.prev_press = rp;
                lpad.prev_press = lp;
                opening_ring.push(build_osk_frame(lp, rp));
                continue;
            }
        }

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

            // Identical-frame suppression: send only on change + heartbeat <=2/s +
            // always first frame after connect. Lossless: sequential drain on the OSK
            // side sees every distinct frame; identical repeats carry no edges.
            {
                auto frm = build_osk_frame(lpad_osk_press, rpad_osk_press);
                const bool heartbeat_due =
                    (now - last_osk_send) >= std::chrono::milliseconds(500);
                // Repeat-driven buttons/stick must stream: OSK repeat timers are
                // frame-driven, suppression would collapse them to the heartbeat.
                const bool repeat_active =
                    (frm.buttons & (deckglide::OSK_BTN_X | deckglide::OSK_BTN_DPAD_UP |
                                    deckglide::OSK_BTN_DPAD_DOWN | deckglide::OSK_BTN_DPAD_LEFT |
                                    deckglide::OSK_BTN_DPAD_RIGHT)) != 0 ||
                    frm.lstick_x > 14000 || frm.lstick_x < -14000 ||
                    frm.lstick_y > 14000 || frm.lstick_y < -14000;
                if (!have_last_osk_sent || heartbeat_due || repeat_active ||
                    !deckglide::osk_frame_suppressable(last_osk_sent, frm)) {
                    if (osk_server.send_frame(frm)) {
                        last_osk_sent = frm;
                        have_last_osk_sent = true;
                        last_osk_send = now;
                    }
                }
            }
            drain_osk_commands();
            continue;
        } else if (was_osk_connected) {
            was_osk_connected = false;
            osk_maybe_open = false;
            suppress_a_after_osk = st.a; // Prevent held A on Close from leaking KEY_ENTER
            suppress_b_after_osk = st.b; // Prevent held B from leaking KEY_ESC and blurring text box
            menu_holding = menu_toggled = false;
            menu_needs_release = st.menu; // Menu presses consumed by the OSK must not re-fire here
            {
                auto pad_force_held = [&](bool touch, uint16_t force, double thr) {
                    return thr > 0.0 && touch && static_cast<double>(force) / 32767.0 >= thr;
                };
                suppress_lpad_after_osk = lpad.soft_pressed || st.lpad_press ||
                    pad_force_held(st.lpad_touch, st.lpad_force, cfg.lpad_click_force);
                suppress_rpad_after_osk = rpad.soft_pressed || st.rpad_press ||
                    pad_force_held(st.rpad_touch, st.rpad_force, cfg.rpad_click_force);
            }
            suppress_held_mask = held_buttons_mask(l2_pulled, r2_pulled);
            suppress_l3_after_osk = st.l3;
            suppress_r4_after_osk = st.r4;
            suppress_l5_after_osk = st.l5;
            suppress_r5_after_osk = st.r5;
            if (st.steam) {
                steam_held = true;
                steam_chord_used = true;
                // Prevent held Steam+X/R1/D-pad/B at close from firing chord actions:
                // chord prevs were frozen at connect while the OSK session ran.
                seed_chord_prev();
            }
            edges.sync_preserving_fire(st, l2_pulled, r2_pulled, lpad.soft_pressed, rpad.soft_pressed);
            dt_l1.reset();
            dt_r1.reset();
            hold_both.reset();
            lpad.reset();
            rpad.reset();
            std::cout << "[deckglide] OSK overlay closed — resuming normal controls\n" << std::flush;
        }
        if (suppress_a_after_osk && !st.a) suppress_a_after_osk = false;
        if (suppress_b_after_osk && !st.b) suppress_b_after_osk = false;
        if (suppress_l3_after_osk && !st.l3) suppress_l3_after_osk = false;
        if (suppress_r4_after_osk && !st.r4) suppress_r4_after_osk = false;
        if (suppress_l5_after_osk && !st.l5) suppress_l5_after_osk = false;
        if (suppress_r5_after_osk && !st.r5) suppress_r5_after_osk = false;

        // In Gaming Mode OSK-only standby (while OSK overlay is closed), never emit passive mouse/gamepad events
        if (steam_osk_coexist) {
            const bool summon_chord = (st.quick_access && st.x) || (st.steam && st.l5);
            if (summon_chord && !coexist_chord_prev) {
                osk_launcher.toggle(cfg, osk_server.is_connected(), osk_maybe_open, false);
            }
            coexist_chord_prev = summon_chord;
            continue;
        }

        // Hold Menu for mode_hold_ms to toggle Desktop <-> Gamepad mode; tap on release if short
        if (menu_needs_release && !st.menu) menu_needs_release = false;
        if (st.menu && !st.steam && !menu_needs_release) {
            if (!menu_holding) {
                menu_holding = true;
                menu_toggled = false;
                menu_start = now;
            } else if (!menu_toggled &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(now - menu_start).count() >= cfg.mode_hold_ms) {
                menu_toggled = true;
                const bool want_gamepad = !gamepad_mode;
                bool gamepad_ok = true;
                if (want_gamepad) gamepad_ok = gamepad_dev.open_device();
                if (want_gamepad && !gamepad_ok) {
                    std::cerr << "[deckglide] gamepad device open failed — staying in DESKTOP mode\n";
                    menu_holding = true;
                    menu_toggled = true;
                    edges.sync_preserving_fire(st, l2_pulled, r2_pulled, lpad.soft_pressed, rpad.soft_pressed);
                    seed_chord_prev();
                    continue;
                }
                gamepad_mode = want_gamepad;
                // Mode toggle: sync edges from physical state (no full reset / lost debounce).
                desktop_dev.release_all_keys();
                if (!gamepad_mode) gamepad_dev.release_all();
                const bool lp_was = lpad.soft_pressed, rp_was = rpad.soft_pressed;
                lpad.reset();
                rpad.reset();
                edges.sync_preserving_fire(st, l2_pulled, r2_pulled, lp_was, rp_was);
                seed_chord_prev();
                steam_held = false;
                dt_l1.reset();
                dt_r1.reset();
                hold_both.reset();
                suppress_a_after_osk = st.a;
                suppress_b_after_osk = st.b;
                {
                    auto pad_force_held = [&](bool touch, uint16_t force, double thr) {
                        return thr > 0.0 && touch && static_cast<double>(force) / 32767.0 >= thr;
                    };
                    suppress_lpad_after_osk = lp_was || st.lpad_press ||
                        pad_force_held(st.lpad_touch, st.lpad_force, cfg.lpad_click_force);
                    suppress_rpad_after_osk = rp_was || st.rpad_press ||
                        pad_force_held(st.rpad_touch, st.rpad_force, cfg.rpad_click_force);
                }
                menu_holding = true;
                menu_toggled = true;
                if (gamepad_mode) {
                    std::cout << "[deckglide] switched to GAMEPAD mode\n" << std::flush;
                } else {
                    gamepad_dev.close_device();
                    std::cout << "[deckglide] switched to DESKTOP mode\n" << std::flush;
                }
                if (cfg.haptics_enabled) {
                    hid.pulse_haptic(0, 650, 50000, 2);
                    hid.pulse_haptic(1, 650, 50000, 2);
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
                        osk_launcher.toggle(cfg, osk_server.is_connected(), osk_maybe_open,
                    cfg.osk_auto_dock && desktop_dev.should_auto_dock_top(cfg.osk_exclusive_zone, cfg.osk_opacity_mode));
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
                dt_l1.reset();
                dt_r1.reset();
                hold_both.reset();
                rpad.dx = rpad.dy = 0.0;
                rpad.prev_touch = false;
                lpad.dx = lpad.dy = 0.0;
                lpad.prev_touch = false;
                lpad.has_angle = false;
                lpad.ang_vel = 0.0;
                // Seed chord prevs from held state: holding X/R1/D-pad/B then tapping
                // Steam must not fire OSK/screenshot/brightness/Alt+F4.
                seed_chord_prev();
                desktop_dev.release_all_keys();
                if (gamepad_mode) gamepad_dev.release_all();
            }

            // Steam + X -> Toggle On-Screen Keyboard
            if (st.x && !chord_x_prev) {
                steam_chord_used = true;
                osk_launcher.toggle(cfg, osk_server.is_connected(), osk_maybe_open,
                    cfg.osk_auto_dock && desktop_dev.should_auto_dock_top(cfg.osk_exclusive_zone, cfg.osk_opacity_mode));
            }
            chord_x_prev = st.x;

            // Steam + R1 -> Screenshot
            if (st.r1 && !chord_r1_prev) {
                steam_chord_used = true;
                desktop_dev.tap_key(KEY_SYSRQ);
            }
            chord_r1_prev = st.r1;

            // Steam + B (hold 800ms) -> Alt+F4 (timer starts only on a rising edge inside the chord)
            if (st.b) {
                if (!chord_b_holding && !chord_b_prev) {
                    chord_b_holding = true;
                    chord_b_fired = false;
                    chord_b_start = now;
                } else if (!chord_b_fired && chord_b_holding &&
                           std::chrono::duration_cast<std::chrono::milliseconds>(now - chord_b_start).count() >= 800) {
                    chord_b_fired = true;
                    steam_chord_used = true;
                    desktop_dev.set_key(KEY_LEFTALT, true);
                    desktop_dev.set_key(KEY_F4, true);
                    desktop_dev.sync();
                    desktop_dev.set_key(KEY_F4, false);
                    desktop_dev.set_key(KEY_LEFTALT, false);
                    desktop_dev.sync();
                    if (cfg.haptics_enabled) hid.pulse_haptic(0, 650);
                }
            } else {
                chord_b_holding = false;
                chord_b_fired = false;
            }
            chord_b_prev = st.b;

            // Steam + Dpad/LStick Up/Down -> Screen Brightness (repeats every 150ms)
            double lsy_c = apply_deadzone(st.lstick_y, 0.4);
            bool bup = st.dpad_up || lsy_c > 0.0;
            bool bdn = st.dpad_down || lsy_c < 0.0;
            const bool bright_rising = (bup && !chord_bright_up_prev) || (bdn && !chord_bright_dn_prev);
            if ((bup || bdn) &&
                (bright_rising ||
                 (chord_bright_fired && (now - chord_bright_last) >= std::chrono::milliseconds(150)))) {
                steam_chord_used = true;
                chord_bright_fired = true;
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
            edges.sync_preserving_fire(st, l2_pulled, r2_pulled, lpad.soft_pressed, rpad.soft_pressed);
            dt_l1.reset();
            dt_r1.reset();
            hold_both.reset();
            rpad.prev_touch = false;
            rpad.dx = rpad.dy = 0.0;
            lpad.prev_touch = false;
            lpad.dx = lpad.dy = 0.0;
            lpad.has_angle = false;
            lpad.ang_vel = 0.0;
            steam_held = false;
            seed_chord_prev();
        }

        // ---------------- GAMEPAD MODE ----------------
        if (gamepad_mode) {
            auto clamp_stick = [](int32_t v) { return std::clamp(v, -32767, 32767); };
            auto clamp_trigg = [](int32_t v) { return std::clamp(v, 0, 32767); };

            gamepad_dev.set_btn(BTN_SOUTH,  st.a && !suppress_a_after_osk);
            gamepad_dev.set_btn(BTN_EAST,   st.b && !suppress_b_after_osk);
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
        const bool rpad_raw_clicked = rpad.update_press(st.rpad_press, st.rpad_touch, st.rpad_force, cfg.rpad_click_force, now);
        const bool lpad_raw_clicked = lpad.update_press(st.lpad_press, st.lpad_touch, st.lpad_force, cfg.lpad_click_force, now);
        auto pad_force_down = [&](bool touch, uint16_t force, double thr) {
            return thr > 0.0 && touch && static_cast<double>(force) / 32767.0 >= thr;
        };
        if (suppress_rpad_after_osk && !rpad_raw_clicked && !st.rpad_press &&
            !pad_force_down(st.rpad_touch, st.rpad_force, cfg.rpad_click_force))
            suppress_rpad_after_osk = false;
        if (suppress_lpad_after_osk && !lpad_raw_clicked && !st.lpad_press &&
            !pad_force_down(st.lpad_touch, st.lpad_force, cfg.lpad_click_force))
            suppress_lpad_after_osk = false;
        const bool rpad_clicked = rpad_raw_clicked && !suppress_rpad_after_osk;
        const bool lpad_clicked = lpad_raw_clicked && !suppress_lpad_after_osk;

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

            const bool move_pulse = rpad.update_move_haptic(
                st.rpad_touch, r_speed, cfg.haptics_move_step, now);
            if (move_pulse) {
                hid.pulse_haptic(0, static_cast<uint16_t>(cfg.haptics_move_us));
            }
            if (debug_pad && st.rpad_touch && (r_speed < 0.5 || move_pulse)) {
                if (move_pulse || (now - last_debug_pad_log) >= std::chrono::milliseconds(100)) {
                    last_debug_pad_log = now;
                    std::cerr << "[deckglide:pad] x=" << st.rpad_x
                              << " y=" << st.rpad_y
                              << " force=" << st.rpad_force
                              << " speed=" << r_speed
                              << " accum=" << rpad.haptic_accum
                              << " press=" << (rpad_clicked ? 1 : 0)
                              << (move_pulse ? " PULSE" : "") << "\n";
                }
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
        // Unified with double-tap cleanliness deadzone:
        double lsx = apply_deadzone(st.lstick_x, cfg.stick_deadzone);
        double lsy = apply_deadzone(st.lstick_y, cfg.stick_deadzone);
        if (lsy >  0.0) frame_keys.set(KEY_UP);
        if (lsy <  0.0) frame_keys.set(KEY_DOWN);
        if (lsx <  0.0) frame_keys.set(KEY_LEFT);
        if (lsx >  0.0) frame_keys.set(KEY_RIGHT);

        // Pressing B dismisses external OSK if toggled open
        const bool b_active = st.b && !suppress_b_after_osk;
        if (b_active && !edges.b.prev && osk_maybe_open) {
            osk_launcher.close(cfg);
            osk_maybe_open = false;
        }

        const bool ipc_conn = osk_server.is_connected();
        const bool dock_top = cfg.osk_auto_dock &&
            desktop_dev.should_auto_dock_top(cfg.osk_exclusive_zone, cfg.osk_opacity_mode);
        suppress_held_mask &= held_buttons_mask(l2_pulled, r2_pulled);
        auto gated = [&](bool pressed, int bit) {
            return pressed && !((suppress_held_mask >> bit) & 1u);
        };
        handle_button(cfg, cfg.bind.dpad_up,      gated(st.dpad_up, 0),      edges.dpad_up,      frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.dpad_down,    gated(st.dpad_down, 1),    edges.dpad_down,    frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.dpad_left,    gated(st.dpad_left, 2),    edges.dpad_left,    frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.dpad_right,   gated(st.dpad_right, 3),   edges.dpad_right,   frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.a,            st.a && !suppress_a_after_osk, edges.a, frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.b,            b_active,        edges.b,            frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.x,            gated(st.x, 4),            edges.x,            frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.y,            gated(st.y, 5),            edges.y,            frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l1,           gated(st.l1, 6),           edges.l1,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r1,           gated(st.r1, 7),           edges.r1,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l2,           gated(l2_pulled, 8),       edges.l2,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r2,           gated(r2_pulled, 9),       edges.r2,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l3,           st.l3 && !suppress_l3_after_osk,           edges.l3,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r3,           gated(st.r3, 10),           edges.r3,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l4,           gated(st.l4, 11),           edges.l4,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r4,           st.r4 && !suppress_r4_after_osk,           edges.r4,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.l5,           st.l5 && !suppress_l5_after_osk,           edges.l5,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.r5,           st.r5 && !suppress_r5_after_osk,           edges.r5,           frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.options,      gated(st.options, 12),      edges.options,      frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.quick_access, gated(st.quick_access, 13), edges.quick_access, frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.lpad_press,   lpad_clicked,    edges.lpad_press,   frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);
        handle_button(cfg, cfg.bind.rpad_press,   rpad_clicked,    edges.rpad_press,   frame_keys, osk_launcher, ipc_conn, dock_top, osk_maybe_open, now);

        {
            const bool stick_deflected =
                apply_deadzone(st.lstick_x, cfg.stick_deadzone) != 0.0 ||
                apply_deadzone(st.lstick_y, cfg.stick_deadzone) != 0.0 ||
                rsx != 0.0 || rsy != 0.0 ||
                lsx != 0.0 || lsy != 0.0;
            // Trackpad motion/scroll is intentionally excluded so users can
            // double-tap L1/R1 while positioning the cursor or scrolling.
            // Button chords, trackpad clicks, and stick arrows still dirty taps.
            const bool other_input =
                st.a || st.b || st.x || st.y ||
                st.dpad_up || st.dpad_down || st.dpad_left || st.dpad_right ||
                l2_pulled || r2_pulled || st.l3 || st.r3 || st.l4 || st.r4 || st.l5 || st.r5 ||
                st.menu || st.options || st.quick_access ||
                lpad_clicked || rpad_clicked || st.lpad_press || st.rpad_press ||
                stick_deflected;
            const int64_t now_ms = boottime_ms();
            const bool l1_guard = cfg.bind.l1.kind == deckglide::ActionBinding::Kind::KEY &&
                                  cfg.bind.l1.code == KEY_LEFTCTRL;
            const bool r1_guard = cfg.bind.r1.kind == deckglide::ActionBinding::Kind::KEY &&
                                  cfg.bind.r1.code == KEY_LEFTALT;
            if (cfg.desktop_double_tap && !osk_maybe_open && l1_guard) {
                if (dt_l1.update(st.l1, !other_input && !st.r1, now_ms, cfg.desktop_double_tap_ms))
                    fire_desktop_switch(false);
            } else {
                dt_l1.reset();
            }
            if (cfg.desktop_double_tap && !osk_maybe_open && r1_guard) {
                if (dt_r1.update(st.r1, !other_input && !st.l1, now_ms, cfg.desktop_double_tap_ms))
                    fire_desktop_switch(true);
            } else {
                dt_r1.reset();
            }
            if (cfg.desktop_double_tap && !osk_maybe_open && l1_guard && r1_guard) {
                if (hold_both.update(st.l1, st.r1, !other_input, now_ms, kDesktopDeleteHoldMs)) {
                    if (cfg.haptics_enabled) hid.pulse_haptic(0, 650);
                    // Release Ctrl+Alt before switching so the app doesn't hold the chord.
                    desktop_dev.set_key(KEY_LEFTCTRL, false);
                    desktop_dev.set_key(KEY_LEFTALT, false);
                    desktop_dev.sync();
                    frame_keys.reset(KEY_LEFTCTRL);
                    frame_keys.reset(KEY_LEFTALT);
                    fire_desktop_delete();
                }
            } else {
                hold_both.reset();
            }
        }

        for (uint16_t code : desktop_dev.registered_keys()) {
            desktop_dev.set_key(code, frame_keys.test(code));
        }

        desktop_dev.sync();
    }

    std::cout << "[deckglide] shutting down\n" << std::flush;
    osk_launcher.close(cfg);
    desktop_dev.close_device();
    gamepad_dev.close_device();
    hid.close_device(!deckglide::is_steam_running());
    return 0;
}

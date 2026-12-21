// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "keycodes.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace deckglide {

inline constexpr const char* kDeckGlideVersion = "0.6.5";

struct ButtonBindings {
    ActionBinding dpad_up      = parse_action("KEY_UP");
    ActionBinding dpad_down    = parse_action("KEY_DOWN");
    ActionBinding dpad_left    = parse_action("KEY_LEFT");
    ActionBinding dpad_right   = parse_action("KEY_RIGHT");
    ActionBinding a            = parse_action("KEY_ENTER");
    ActionBinding b            = parse_action("KEY_ESC");
    ActionBinding x            = parse_action("osk");
    ActionBinding y            = parse_action("KEY_SPACE");
    ActionBinding l1           = parse_action("KEY_LEFTCTRL");
    ActionBinding r1           = parse_action("KEY_LEFTALT");
    ActionBinding l2           = parse_action("BTN_RIGHT");
    ActionBinding r2           = parse_action("BTN_LEFT");
    ActionBinding l3           = parse_action("none");
    ActionBinding r3           = parse_action("BTN_LEFT");
    ActionBinding l4           = parse_action("KEY_LEFTSHIFT");
    ActionBinding r4           = parse_action("KEY_PAGEUP");
    ActionBinding l5           = parse_action("KEY_LEFTMETA");
    ActionBinding r5           = parse_action("KEY_PAGEDOWN");
    ActionBinding menu         = parse_action("KEY_ESC");
    ActionBinding options      = parse_action("KEY_TAB");
    ActionBinding quick_access = parse_action("BTN_RIGHT");
    ActionBinding lpad_press   = parse_action("BTN_MIDDLE");
    ActionBinding rpad_press   = parse_action("BTN_LEFT");
};

inline std::string builtin_osk_binary_path() {
    if (const char* env_bin = std::getenv("DECKGLIDE_OSK_BIN"); env_bin && *env_bin) {
        if (::access(env_bin, X_OK) == 0) return env_bin;
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        std::string p = std::string(home) + "/.local/bin/deckglide-osk";
        if (::access(p.c_str(), X_OK) == 0) return p;
    }
    if (::access("./build/deckglide-osk", X_OK) == 0) return "./build/deckglide-osk";
    return "/usr/bin/deckglide-osk";
}

struct Config {
    // Right trackpad pointer tuning
    double rpad_sensitivity = 1.0;    // Base cursor speed
    double rpad_accel       = 1.25;   // Acceleration exponent (1.0 = linear, >1.0 = accel)
    double rpad_jitter      = 0.08;   // Micro-jitter deadband in scaled pad units
    double rpad_decay       = 0.05;   // Trackball inertia decay per 250Hz frame (0..1; 1 = off)
    double rpad_click_force = 0.06;   // Soft-press click threshold (0.04..0.8; 0 = firmware default)
    double lpad_click_force = 0.06;   // Left pad soft-press click threshold

    // Left trackpad scroll tuning
    std::string lpad_scroll_mode = "circular"; // "circular" or "linear"
    double lpad_scroll_sens      = 0.03;       // Linear scroll sensitivity
    double lpad_circular_sens    = 1.4;        // Circular scroll sensitivity (detents per radian)
    double lpad_decay            = 0.15;       // Inertial scroll decay
    bool   natural_scroll        = false;      // false = wheel style, true = touchscreen style

    // Right stick mouse & stick/trigger thresholds
    double rstick_speed            = 6.0;    // Max pixels/frame at full deflection
    double stick_deadzone          = 0.18;   // Analog stick deadzone (0..0.9)
    double trigger_click_threshold = 0.25;   // Soft-pull L2/R2 threshold (0.05..0.9; 0 = digital full pull)

    // Haptics
    bool   haptics_enabled     = true;
    int    haptics_click_us    = 1100;
    int    haptics_move_us     = 180;
    int    haptics_scroll_us   = 260;
    double haptics_move_step   = 24.0;

    // Steam auto-yield & OSK settings
    int    config_version = 2;
    bool   brightness_remember = true;
    bool   desktop_double_tap = true;
    int    desktop_double_tap_ms = 300;
    bool   auto_pause_steam   = true;
    std::string steam_mode    = "yield"; // yield | osk_only | ignore
    int    mode_hold_ms       = 1200;   // Hold Menu to toggle Desktop <-> Gamepad mode
    std::string osk_backend   = "builtin"; // builtin | plasma | custom | none
    int    osk_height         = 268;    // Compact 800p OSK height in pixels (220..600)
    int    osk_opacity_mode   = 0;      // 0 = solid, 1 = translucent, 2 = wireframe ghost
    bool   osk_auto_dock      = true;   // Auto-dock top when cursor is in bottom viewport & non-exclusive
    bool   osk_exclusive_zone = true;   // Push windows up so OSK doesn't cover text boxes
    bool   osk_split          = false;  // iPad-style split keyboard with transparent center gap
    std::string osk_one_hand  = "off";  // off | left | right: compact one-sided panel (either pad maps whole panel)
    int    osk_one_hand_width  = 640;   // One-sided panel width px (480..1000)
    int    osk_one_hand_height = 360;   // One-sided panel height px (300..760); ~0.55x width like phone keyboards
    double osk_pad_dpi        = 1.85;   // Built-in OSK trackpad reach multiplier (1.0..3.0)
    double osk_pad_overlap    = 0.62;   // Dual-pad center overlap fraction (0.50..0.75)
    bool   osk_auto_capitalize = true;  // Auto-capitalize start of sentence in built-in OSK
    bool   double_space_period = true;  // Double-tap Space within window inserts ". "
    int    double_space_ms     = 500;   // Double-tap Space window in ms (100..1000)
    bool   auto_correct        = true;  // Auto-correct unknown words on Space (with 'keep' undo pill)
    std::string osk_macros     = "copy,sel_all,paste"; // 3 customizable left-rail macro slots
    std::string osk_command =
        "if pkill -x deckglide-osk 2>/dev/null; then :; else \"$HOME/.local/bin/deckglide-osk\"; fi";
    std::string osk_close_command =
        "pkill -x deckglide-osk 2>/dev/null || true";

    ButtonBindings bind;

    bool uses_builtin_osk() const { return osk_backend == "builtin"; }

    std::string effective_osk_command() const {
        if (osk_backend == "none") return {};
        if (osk_backend == "plasma") {
            return "if [ \"$(qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.visible)\" = \"true\" ]; then "
                   "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.mode 0; "
                   "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.active false; else "
                   "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.mode 2; "
                   "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.active true; "
                   "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.forceActivate; fi";
        }
        if (osk_backend == "custom") return osk_command;
        // "builtin" (fallback shell string; daemon uses direct posix_spawn)
        return "if pkill -x deckglide-osk 2>/dev/null; then :; else \"$HOME/.local/bin/deckglide-osk\"; fi";
    }

    std::string effective_osk_close_command() const {
        if (osk_backend == "none") return {};
        if (osk_backend == "plasma") {
            return "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.mode 0; "
                   "qdbus6 org.kde.KWin /VirtualKeyboard org.kde.kwin.VirtualKeyboard.active false";
        }
        if (osk_backend == "custom") return osk_close_command;
        return "pkill -x deckglide-osk 2>/dev/null || true";
    }
};

inline std::filesystem::path default_config_path() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        return std::filesystem::path(xdg) / "deckglide" / "config.ini";
    }
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return std::filesystem::path(home) / ".config" / "deckglide" / "config.ini";
    }
    return {};
}

// Atomically updates (or inserts under [General]) a single key in config.ini.
inline bool persist_config_key(const std::filesystem::path& path,
                               const std::string& key,
                               const std::string& value) {
    if (path.empty()) return false;
    std::error_code ec;
    const bool existed = std::filesystem::exists(path, ec);
    std::ifstream in(path);
    if (existed && !in) return false; // never overwrite an existing file we failed to read
    std::vector<std::string> lines;
    std::string line;
    bool in_general = false;
    bool saw_general = false;
    bool replaced = false;
    size_t general_insert_at = 0;
    if (in) {
        while (std::getline(in, line)) {
            std::string trimmed = line;
            while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
            if (!trimmed.empty() && trimmed.front() == '[') {
                if (in_general) general_insert_at = lines.size();
                in_general = (trimmed.rfind("[General]", 0) == 0);
                if (in_general) saw_general = true;
            } else if (!trimmed.empty() && trimmed.front() != '#' && trimmed.front() != ';') {
                const size_t eq = trimmed.find('=');
                if (eq != std::string::npos) {
                    std::string k = trimmed.substr(0, eq);
                    while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
                    if (k == key) {
                        lines.push_back(key + " = " + value);
                        replaced = true;
                        continue;
                    }
                }
            }
            lines.push_back(line);
        }
        if (in_general) general_insert_at = lines.size();
    }
    if (!replaced) {
        if (saw_general) {
            lines.insert(lines.begin() + static_cast<ptrdiff_t>(general_insert_at), key + " = " + value);
        } else {
            lines.push_back("[General]");
            lines.push_back(key + " = " + value);
        }
    }
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);
    const auto tmp = path.string() + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp, rm_ec);
            return false;
        }
        for (const auto& l : lines) out << l << "\n";
        out.flush();
        if (!out) {
            std::error_code rm_ec;
            std::filesystem::remove(tmp, rm_ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        return false;
    }
    return true;
}

inline double parse_double(const std::string& val, double lo, double hi, double fallback) {
    try {
        size_t used = 0;
        double v = std::stod(val, &used);
        if (used != val.size() || !std::isfinite(v)) return fallback;
        return std::clamp(v, lo, hi);
    } catch (...) {
        return fallback;
    }
}

inline std::string trim(std::string s) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

inline bool parse_bool(const std::string& v, bool fallback) {
    std::string lower = v;
    for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return false;
    return fallback;
}

inline void write_default_config(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path);
    if (!out) return;
    Config def;
    out << "# DeckGlide Configuration (Apache-2.0 License)\n"
        << "# Edits hot-reload automatically when saved!\n\n"
        << "[Trackpads]\n"
        << "rpad_sensitivity = " << def.rpad_sensitivity << "\n"
        << "rpad_accel = " << def.rpad_accel << "\n"
        << "rpad_jitter = " << def.rpad_jitter << "\n"
        << "rpad_decay = " << def.rpad_decay << "\n"
        << "rpad_click_force = " << def.rpad_click_force << "   # 0.04..0.9 (lower = lighter click, 0 = firmware default)\n"
        << "lpad_click_force = " << def.lpad_click_force << "\n"
        << "lpad_scroll_mode = " << def.lpad_scroll_mode << "   # circular or linear\n"
        << "lpad_scroll_sens = " << def.lpad_scroll_sens << "\n"
        << "lpad_circular_sens = " << def.lpad_circular_sens << "\n"
        << "lpad_decay = " << def.lpad_decay << "\n"
        << "natural_scroll = false\n\n"
        << "[Sticks]\n"
        << "rstick_speed = " << def.rstick_speed << "\n"
        << "stick_deadzone = " << def.stick_deadzone << "\n"
        << "trigger_click_threshold = " << def.trigger_click_threshold << "   # 0.05..0.9 (lower = lighter trigger pull)\n\n"
        << "[Haptics]\n"
        << "haptics_enabled = true\n"
        << "haptics_click_us = " << def.haptics_click_us << "\n"
        << "haptics_move_us = " << def.haptics_move_us << "\n"
        << "haptics_scroll_us = " << def.haptics_scroll_us << "\n"
        << "haptics_move_step = " << def.haptics_move_step << "\n"
        << "\n"
        << "[General]\n"
        << "config_version = 2\n"
        << "brightness_remember = true   # memorised brightness across reboots & Desktop/Game Mode switches (12s Steam-entry settle; see README)\n"
        << "desktop_double_tap = true\n"
        << "desktop_double_tap_ms = " << def.desktop_double_tap_ms << "\n"
        << "auto_pause_steam = true\n"
        << "steam_mode = " << def.steam_mode << "   # yield (Desktop default) | osk_only (Gaming Mode OSK) | ignore\n"
        << "mode_hold_ms = " << def.mode_hold_ms << "\n"
        << "osk_backend = " << def.osk_backend << "   # builtin | plasma | custom | none\n"
        << "osk_height = " << def.osk_height << "\n"
        << "osk_opacity_mode = " << def.osk_opacity_mode << "   # 0 = solid, 1 = translucent, 2 = ghost\n"
        << "osk_auto_dock = " << (def.osk_auto_dock ? "true" : "false") << "\n"
        << "osk_exclusive_zone = true\n"
        << "osk_split = false\n"
        << "osk_one_hand = off   # off | left | right (compact one-sided panel)\n"
        << "osk_one_hand_width = " << def.osk_one_hand_width << "\n"
        << "osk_one_hand_height = " << def.osk_one_hand_height << "\n"
        << "osk_pad_dpi = " << def.osk_pad_dpi << "\n"
        << "osk_pad_overlap = " << def.osk_pad_overlap << "\n"
        << "osk_auto_capitalize = " << (def.osk_auto_capitalize ? "true" : "false") << "\n"
        << "double_space_period = " << (def.double_space_period ? "true" : "false") << "\n"
        << "double_space_ms = " << def.double_space_ms << "\n"
        << "auto_correct = " << (def.auto_correct ? "true" : "false") << "\n"
        << "osk_macros = " << def.osk_macros << "   # 3 left-rail macro slots (copy,paste,sel_all,undo,refresh,find,ctrl_c,ctrl_r)\n"
        << "osk_command = " << def.osk_command << "\n"
        << "osk_close_command = " << def.osk_close_command << "\n\n"
        << "[Bindings]\n"
        << "# Values: KEY_*, BTN_*, osk, none, or cmd:<shell command>\n"
        << "dpad_up = KEY_UP\n"
        << "dpad_down = KEY_DOWN\n"
        << "dpad_left = KEY_LEFT\n"
        << "dpad_right = KEY_RIGHT\n"
        << "a = KEY_ENTER\n"
        << "b = KEY_ESC\n"
        << "x = osk\n"
        << "y = KEY_SPACE\n"
        << "l1 = KEY_LEFTCTRL\n"
        << "r1 = KEY_LEFTALT\n"
        << "l2 = BTN_RIGHT\n"
        << "r2 = BTN_LEFT\n"
        << "l3 = none\n"
        << "r3 = BTN_LEFT\n"
        << "l4 = KEY_LEFTSHIFT\n"
        << "r4 = KEY_PAGEUP\n"
        << "l5 = KEY_LEFTMETA\n"
        << "r5 = KEY_PAGEDOWN\n"
        << "menu = KEY_ESC\n"
        << "options = KEY_TAB\n"
        << "quick_access = BTN_RIGHT\n"
        << "lpad_press = BTN_MIDDLE\n"
        << "rpad_press = BTN_LEFT\n";
}

// previous: on hot-reload, invalid binding/enum values retain the previous value
// (struct default on first load) instead of silently becoming NONE/default.
inline Config load_config(const std::filesystem::path& path, const Config* previous = nullptr) {
    Config cfg;
    const Config prev = previous ? *previous : Config{};
    if (path.empty()) return cfg;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (!ec) write_default_config(path);
        return cfg;
    }

    std::ifstream in(path);
    std::string line;
    int file_version = -1; // -1 = absent
    bool seen_auto_pause = false, seen_steam_mode = false;
    bool seen_valid_steam_mode = false, version_seen_invalid = false;
    std::string steam_invalid_token;
    bool steam_invalid_seen = false;
    std::string assigned_keys; // " key " per line seen (fallback: earlier line > previous)
    bool file_auto_pause = false;
    std::string file_steam_mode;
    while (std::getline(in, line)) {
        // Key-aware comment stripping: '#' starts a comment unless this line's key is
        // osk_command/osk_close_command or its value starts with cmd: (case-insensitive).
        // A trailing comment mentioning those substrings must not poison parsing.
        {
            auto eq0 = line.find('=');
            bool keep_hash = false;
            if (eq0 != std::string::npos) {
                std::string k0 = trim(line.substr(0, eq0));
                std::string v0 = trim(line.substr(eq0 + 1));
                std::string lv = v0;
                for (char& ch : lv) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                keep_hash = (k0 == "osk_command" || k0 == "osk_close_command" ||
                             lv.rfind("cmd:", 0) == 0);
            }
            if (!keep_hash) {
                auto hash = line.find('#');
                if (hash != std::string::npos) line.resize(hash);
            }
        }
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == '[') continue;

        auto eq = t.find('=');
        if (eq == std::string::npos) continue;

        std::string key = trim(t.substr(0, eq));
        std::string val = trim(t.substr(eq + 1));
        auto parse_int = [&](const std::string& v, int lo, int hi, int prev_v) {
            try {
                size_t used = 0;
                const int parsed = std::stoi(v, &used);
                if (used != v.size()) throw std::invalid_argument("trailing junk");
                return std::clamp(parsed, lo, hi);
            } catch (...) {
                std::cerr << "[deckglide] WARNING: invalid integer value '" << v
                          << "' for key '" << key << "' — keeping previous value\n";
                return prev_v;
            }
        };
        auto apply_binding = [&](ActionBinding& dst, const ActionBinding& prev_dst) {
            ActionBinding parsed{};
            if (parse_action_strict(val, parsed)) {
                dst = parsed;
            } else {
                std::cerr << "[deckglide] WARNING: unknown binding value '" << val
                          << "' for key '" << key << "' — keeping previous value\n";
                dst = prev_dst;
            }
        };
        try {
            if (key == "rpad_sensitivity")         cfg.rpad_sensitivity    = parse_double(val, 0.05, 10.0, (assigned_keys.find(" rpad_sensitivity ") != std::string::npos ? cfg.rpad_sensitivity : prev.rpad_sensitivity));
            else if (key == "rpad_accel")          cfg.rpad_accel          = parse_double(val, 0.5, 3.0, (assigned_keys.find(" rpad_accel ") != std::string::npos ? cfg.rpad_accel : prev.rpad_accel));
            else if (key == "rpad_jitter")         cfg.rpad_jitter         = parse_double(val, 0.0, 5.0, (assigned_keys.find(" rpad_jitter ") != std::string::npos ? cfg.rpad_jitter : prev.rpad_jitter));
            else if (key == "rpad_decay")          cfg.rpad_decay          = parse_double(val, 0.0, 1.0, (assigned_keys.find(" rpad_decay ") != std::string::npos ? cfg.rpad_decay : prev.rpad_decay));
            else if (key == "rpad_click_force")    cfg.rpad_click_force    = parse_double(val, 0.0, 0.9, (assigned_keys.find(" rpad_click_force ") != std::string::npos ? cfg.rpad_click_force : prev.rpad_click_force));
            else if (key == "lpad_click_force")    cfg.lpad_click_force    = parse_double(val, 0.0, 0.9, (assigned_keys.find(" lpad_click_force ") != std::string::npos ? cfg.lpad_click_force : prev.lpad_click_force));
            else if (key == "lpad_scroll_mode") {
                if (val == "linear" || val == "circular") cfg.lpad_scroll_mode = val;
                else {
                    std::cerr << "[deckglide] WARNING: invalid lpad_scroll_mode '" << val
                              << "' — keeping previous value '" << (assigned_keys.find(" lpad_scroll_mode ") != std::string::npos ? cfg.lpad_scroll_mode : prev.lpad_scroll_mode) << "'\n";
                    if (assigned_keys.find(" lpad_scroll_mode ") == std::string::npos) cfg.lpad_scroll_mode = prev.lpad_scroll_mode;
                }
            }
            else if (key == "lpad_scroll_sens")    cfg.lpad_scroll_sens    = parse_double(val, 0.001, 5.0, (assigned_keys.find(" lpad_scroll_sens ") != std::string::npos ? cfg.lpad_scroll_sens : prev.lpad_scroll_sens));
            else if (key == "lpad_circular_sens")  cfg.lpad_circular_sens  = parse_double(val, 0.05, 10.0, (assigned_keys.find(" lpad_circular_sens ") != std::string::npos ? cfg.lpad_circular_sens : prev.lpad_circular_sens));
            else if (key == "lpad_decay")          cfg.lpad_decay          = parse_double(val, 0.0, 1.0, (assigned_keys.find(" lpad_decay ") != std::string::npos ? cfg.lpad_decay : prev.lpad_decay));
            else if (key == "natural_scroll")      cfg.natural_scroll      = parse_bool(val, (assigned_keys.find(" natural_scroll ") != std::string::npos ? cfg.natural_scroll : prev.natural_scroll));
            else if (key == "rstick_speed")        cfg.rstick_speed        = parse_double(val, 0.1, 40.0, (assigned_keys.find(" rstick_speed ") != std::string::npos ? cfg.rstick_speed : prev.rstick_speed));
            else if (key == "stick_deadzone")          cfg.stick_deadzone          = parse_double(val, 0.0, 0.9, (assigned_keys.find(" stick_deadzone ") != std::string::npos ? cfg.stick_deadzone : prev.stick_deadzone));
            else if (key == "trigger_click_threshold") cfg.trigger_click_threshold = parse_double(val, 0.0, 0.9, (assigned_keys.find(" trigger_click_threshold ") != std::string::npos ? cfg.trigger_click_threshold : prev.trigger_click_threshold));
            else if (key == "haptics_enabled")     cfg.haptics_enabled     = parse_bool(val, (assigned_keys.find(" haptics_enabled ") != std::string::npos ? cfg.haptics_enabled : prev.haptics_enabled));
            else if (key == "haptics_click_us")    cfg.haptics_click_us    = parse_int(val, 0, 10000, (assigned_keys.find(" haptics_click_us ") != std::string::npos ? cfg.haptics_click_us : prev.haptics_click_us));
            else if (key == "haptics_move_us")     cfg.haptics_move_us     = parse_int(val, 0, 10000, (assigned_keys.find(" haptics_move_us ") != std::string::npos ? cfg.haptics_move_us : prev.haptics_move_us));
            else if (key == "haptics_scroll_us")   cfg.haptics_scroll_us   = parse_int(val, 0, 10000, (assigned_keys.find(" haptics_scroll_us ") != std::string::npos ? cfg.haptics_scroll_us : prev.haptics_scroll_us));
            else if (key == "haptics_move_step")   cfg.haptics_move_step   = parse_double(val, 1.0, 500.0, (assigned_keys.find(" haptics_move_step ") != std::string::npos ? cfg.haptics_move_step : prev.haptics_move_step));
            else if (key == "config_version")      {
                try {
                    size_t used = 0;
                    const int v = std::stoi(val, &used);
                    if (used != val.size()) throw std::invalid_argument("trailing junk");
                    file_version = std::clamp(v, 0, 99);
                    cfg.config_version = file_version;
                } catch (...) {
                    version_seen_invalid = true;
                    cfg.config_version =
                        file_version >= 0 ? file_version : prev.config_version;
                    std::cerr << "[deckglide] WARNING: invalid config_version '" << val
                              << "' — keeping previous value '" << cfg.config_version << "'\n";
                }
            }
            else if (key == "brightness_remember") cfg.brightness_remember = parse_bool(val, (assigned_keys.find(" brightness_remember ") != std::string::npos ? cfg.brightness_remember : prev.brightness_remember));
            else if (key == "desktop_double_tap")  cfg.desktop_double_tap  = parse_bool(val, (assigned_keys.find(" desktop_double_tap ") != std::string::npos ? cfg.desktop_double_tap : prev.desktop_double_tap));
            else if (key == "desktop_double_tap_ms") cfg.desktop_double_tap_ms = parse_int(val, 150, 600, (assigned_keys.find(" desktop_double_tap_ms ") != std::string::npos ? cfg.desktop_double_tap_ms : prev.desktop_double_tap_ms));
            else if (key == "auto_pause_steam") {
                file_auto_pause = parse_bool(val, seen_auto_pause ? file_auto_pause : prev.auto_pause_steam);
                seen_auto_pause = true;
            }
            else if (key == "steam_mode") {
                seen_steam_mode = true;
                if (val == "yield" || val == "osk_only" || val == "ignore") {
                    file_steam_mode = val;
                    seen_valid_steam_mode = true;
                } else {
                    steam_invalid_token = val; // warn after coupling with final value
                    steam_invalid_seen = true;
                }
            }
            else if (key == "mode_hold_ms")        cfg.mode_hold_ms        = parse_int(val, 300, 5000, (assigned_keys.find(" mode_hold_ms ") != std::string::npos ? cfg.mode_hold_ms : prev.mode_hold_ms));
            else if (key == "osk_backend") {
                if (val == "builtin" || val == "plasma" || val == "custom" || val == "none")
                    cfg.osk_backend = val;
                else {
                    std::cerr << "[deckglide] WARNING: invalid osk_backend '" << val
                              << "' — keeping previous value '" << (assigned_keys.find(" osk_backend ") != std::string::npos ? cfg.osk_backend : prev.osk_backend) << "'\n";
                    if (assigned_keys.find(" osk_backend ") == std::string::npos) cfg.osk_backend = prev.osk_backend;
                }
            }
            else if (key == "osk_height")          cfg.osk_height          = parse_int(val, 220, 600, (assigned_keys.find(" osk_height ") != std::string::npos ? cfg.osk_height : prev.osk_height));
            else if (key == "osk_opacity_mode")    cfg.osk_opacity_mode    = parse_int(val, 0, 2, (assigned_keys.find(" osk_opacity_mode ") != std::string::npos ? cfg.osk_opacity_mode : prev.osk_opacity_mode));
            else if (key == "osk_auto_dock")       cfg.osk_auto_dock       = parse_bool(val, (assigned_keys.find(" osk_auto_dock ") != std::string::npos ? cfg.osk_auto_dock : prev.osk_auto_dock));
            else if (key == "osk_exclusive_zone")  cfg.osk_exclusive_zone  = parse_bool(val, (assigned_keys.find(" osk_exclusive_zone ") != std::string::npos ? cfg.osk_exclusive_zone : prev.osk_exclusive_zone));
            else if (key == "osk_split")           cfg.osk_split           = parse_bool(val, (assigned_keys.find(" osk_split ") != std::string::npos ? cfg.osk_split : prev.osk_split));
            else if (key == "osk_one_hand") {
                if (val == "off" || val == "left" || val == "right") cfg.osk_one_hand = val;
                else {
                    std::cerr << "[deckglide] WARNING: invalid osk_one_hand '" << val
                              << "' — keeping previous value '" << (assigned_keys.find(" osk_one_hand ") != std::string::npos ? cfg.osk_one_hand : prev.osk_one_hand) << "'\n";
                    if (assigned_keys.find(" osk_one_hand ") == std::string::npos) cfg.osk_one_hand = prev.osk_one_hand;
                }
            }
            else if (key == "osk_one_hand_width")  cfg.osk_one_hand_width  = parse_int(val, 480, 1000, (assigned_keys.find(" osk_one_hand_width ") != std::string::npos ? cfg.osk_one_hand_width : prev.osk_one_hand_width));
            else if (key == "osk_one_hand_height") cfg.osk_one_hand_height = parse_int(val, 300, 760, (assigned_keys.find(" osk_one_hand_height ") != std::string::npos ? cfg.osk_one_hand_height : prev.osk_one_hand_height));
            else if (key == "osk_pad_dpi")         cfg.osk_pad_dpi         = parse_double(val, 1.0, 3.0, (assigned_keys.find(" osk_pad_dpi ") != std::string::npos ? cfg.osk_pad_dpi : prev.osk_pad_dpi));
            else if (key == "osk_pad_overlap")     cfg.osk_pad_overlap     = parse_double(val, 0.50, 0.75, (assigned_keys.find(" osk_pad_overlap ") != std::string::npos ? cfg.osk_pad_overlap : prev.osk_pad_overlap));
            else if (key == "osk_auto_capitalize") cfg.osk_auto_capitalize = parse_bool(val, (assigned_keys.find(" osk_auto_capitalize ") != std::string::npos ? cfg.osk_auto_capitalize : prev.osk_auto_capitalize));
            else if (key == "double_space_period") cfg.double_space_period = parse_bool(val, (assigned_keys.find(" double_space_period ") != std::string::npos ? cfg.double_space_period : prev.double_space_period));
            else if (key == "double_space_ms")     cfg.double_space_ms     = parse_int(val, 100, 1000, (assigned_keys.find(" double_space_ms ") != std::string::npos ? cfg.double_space_ms : prev.double_space_ms));
            else if (key == "auto_correct")        cfg.auto_correct        = parse_bool(val, (assigned_keys.find(" auto_correct ") != std::string::npos ? cfg.auto_correct : prev.auto_correct));
            else if (key == "osk_macros")          cfg.osk_macros          = val;
            else if (key == "osk_command")         cfg.osk_command         = val;
            else if (key == "osk_close_command")   cfg.osk_close_command   = val;
            else if (key == "dpad_up") apply_binding(cfg.bind.dpad_up, (assigned_keys.find(" dpad_up ") != std::string::npos ? cfg.bind.dpad_up : prev.bind.dpad_up));
            else if (key == "dpad_down") apply_binding(cfg.bind.dpad_down, (assigned_keys.find(" dpad_down ") != std::string::npos ? cfg.bind.dpad_down : prev.bind.dpad_down));
            else if (key == "dpad_left") apply_binding(cfg.bind.dpad_left, (assigned_keys.find(" dpad_left ") != std::string::npos ? cfg.bind.dpad_left : prev.bind.dpad_left));
            else if (key == "dpad_right") apply_binding(cfg.bind.dpad_right, (assigned_keys.find(" dpad_right ") != std::string::npos ? cfg.bind.dpad_right : prev.bind.dpad_right));
            else if (key == "a") apply_binding(cfg.bind.a, (assigned_keys.find(" a ") != std::string::npos ? cfg.bind.a : prev.bind.a));
            else if (key == "b") apply_binding(cfg.bind.b, (assigned_keys.find(" b ") != std::string::npos ? cfg.bind.b : prev.bind.b));
            else if (key == "x") apply_binding(cfg.bind.x, (assigned_keys.find(" x ") != std::string::npos ? cfg.bind.x : prev.bind.x));
            else if (key == "y") apply_binding(cfg.bind.y, (assigned_keys.find(" y ") != std::string::npos ? cfg.bind.y : prev.bind.y));
            else if (key == "l1") apply_binding(cfg.bind.l1, (assigned_keys.find(" l1 ") != std::string::npos ? cfg.bind.l1 : prev.bind.l1));
            else if (key == "r1") apply_binding(cfg.bind.r1, (assigned_keys.find(" r1 ") != std::string::npos ? cfg.bind.r1 : prev.bind.r1));
            else if (key == "l2") apply_binding(cfg.bind.l2, (assigned_keys.find(" l2 ") != std::string::npos ? cfg.bind.l2 : prev.bind.l2));
            else if (key == "r2") apply_binding(cfg.bind.r2, (assigned_keys.find(" r2 ") != std::string::npos ? cfg.bind.r2 : prev.bind.r2));
            else if (key == "l3") apply_binding(cfg.bind.l3, (assigned_keys.find(" l3 ") != std::string::npos ? cfg.bind.l3 : prev.bind.l3));
            else if (key == "r3") apply_binding(cfg.bind.r3, (assigned_keys.find(" r3 ") != std::string::npos ? cfg.bind.r3 : prev.bind.r3));
            else if (key == "l4") apply_binding(cfg.bind.l4, (assigned_keys.find(" l4 ") != std::string::npos ? cfg.bind.l4 : prev.bind.l4));
            else if (key == "r4") apply_binding(cfg.bind.r4, (assigned_keys.find(" r4 ") != std::string::npos ? cfg.bind.r4 : prev.bind.r4));
            else if (key == "l5") apply_binding(cfg.bind.l5, (assigned_keys.find(" l5 ") != std::string::npos ? cfg.bind.l5 : prev.bind.l5));
            else if (key == "r5") apply_binding(cfg.bind.r5, (assigned_keys.find(" r5 ") != std::string::npos ? cfg.bind.r5 : prev.bind.r5));
            else if (key == "menu") apply_binding(cfg.bind.menu, (assigned_keys.find(" menu ") != std::string::npos ? cfg.bind.menu : prev.bind.menu));
            else if (key == "options") apply_binding(cfg.bind.options, (assigned_keys.find(" options ") != std::string::npos ? cfg.bind.options : prev.bind.options));
            else if (key == "quick_access") apply_binding(cfg.bind.quick_access, (assigned_keys.find(" quick_access ") != std::string::npos ? cfg.bind.quick_access : prev.bind.quick_access));
            else if (key == "lpad_press") apply_binding(cfg.bind.lpad_press, (assigned_keys.find(" lpad_press ") != std::string::npos ? cfg.bind.lpad_press : prev.bind.lpad_press));
            else if (key == "rpad_press") apply_binding(cfg.bind.rpad_press, (assigned_keys.find(" rpad_press ") != std::string::npos ? cfg.bind.rpad_press : prev.bind.rpad_press));
        } catch (...) {
            std::cerr << "[deckglide] ignoring invalid config value for " << key << "\n";
        }
        assigned_keys += " " + key + " ";
    }
    // steam_mode/auto_pause_steam coupling: steam_mode (when present) is authoritative
    // regardless of file order; invalid steam_mode retains previous with a warning.
    if (seen_valid_steam_mode) {
        cfg.steam_mode = file_steam_mode;
        cfg.auto_pause_steam = (file_steam_mode == "yield");
    } else if (seen_auto_pause) {
        // No valid steam_mode line: legacy key is authoritative. Invalid-only
        // steam lines fall through to here too (their valid auto_pause line
        // must not be discarded by the invalid-token reset).
        cfg.auto_pause_steam = file_auto_pause;
        const std::string& base_mode = prev.steam_mode;
        if (file_auto_pause) cfg.steam_mode = "yield";
        else cfg.steam_mode = (base_mode == "yield") ? "ignore" : base_mode;
    } else if (seen_steam_mode) {
        // Only invalid steam_mode lines: retain previous pair.
        cfg.steam_mode = prev.steam_mode;
        cfg.auto_pause_steam = prev.auto_pause_steam;
    }
    if (steam_invalid_seen)
        std::cerr << "[deckglide] WARNING: invalid steam_mode '" << steam_invalid_token
                  << "' — keeping value '" << cfg.steam_mode << "'\n";
    // Migration (never auto-edit user config): old/absent version loads values as-is,
    // with ONE warning listing back-button keys still at pre-stock defaults.
    const int effective_version =
        file_version >= 0 ? file_version : (version_seen_invalid ? prev.config_version : 0);
    if (effective_version < 2) {
        cfg.config_version = effective_version;
        using K = ActionBinding::Kind;
        auto is_key = [](const ActionBinding& b, uint16_t code) {
            return b.kind == K::KEY && b.code == code;
        };
        std::string stale;
        auto note = [&](const char* name, bool old) { if (old) { if (!stale.empty()) stale += ", "; stale += name; } };
        note("l3", is_key(cfg.bind.l3, KEY_LEFTSHIFT));
        note("r3", is_key(cfg.bind.r3, BTN_MIDDLE));
        note("l4", cfg.bind.l4.kind == K::NONE);
        note("r4", is_key(cfg.bind.r4, BTN_EXTRA));
        note("l5", is_key(cfg.bind.l5, KEY_PAGEUP));
        // r5 = KEY_PAGEDOWN in both pre-stock and stock defaults: indistinguishable, not listed.
        if (!stale.empty()) {
            std::cerr << "[deckglide] WARNING: config_version < 2 and these back buttons still use "
                         "pre-stock defaults: " << stale << ". DeckGlide never auto-edits your config; "
                         "to adopt stock defaults paste:\n"
                         "  l3 = none\n  r3 = BTN_LEFT\n  l4 = KEY_LEFTSHIFT\n  r4 = KEY_PAGEUP\n"
                         "  l5 = KEY_LEFTMETA\n  r5 = KEY_PAGEDOWN\n";
        }
    }
    return cfg;
}

} // namespace deckglide

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <linux/input-event-codes.h>
#include <string>
#include <unordered_map>

namespace deckglide {

struct ActionBinding {
    enum class Kind { NONE, KEY, OSK, CMD };
    Kind        kind = Kind::NONE;
    uint16_t    code = 0;
    std::string cmd;
};

inline const std::unordered_map<std::string, uint16_t>& keycode_table() {
    static const std::unordered_map<std::string, uint16_t> kMap = {
        // Mouse buttons
        {"BTN_LEFT", BTN_LEFT}, {"BTN_RIGHT", BTN_RIGHT}, {"BTN_MIDDLE", BTN_MIDDLE},
        {"BTN_SIDE", BTN_SIDE}, {"BTN_EXTRA", BTN_EXTRA},
        // Navigation & editing
        {"KEY_UP", KEY_UP}, {"KEY_DOWN", KEY_DOWN}, {"KEY_LEFT", KEY_LEFT}, {"KEY_RIGHT", KEY_RIGHT},
        {"KEY_ENTER", KEY_ENTER}, {"KEY_ESC", KEY_ESC}, {"KEY_BACKSPACE", KEY_BACKSPACE},
        {"KEY_SPACE", KEY_SPACE}, {"KEY_TAB", KEY_TAB}, {"KEY_DELETE", KEY_DELETE},
        {"KEY_HOME", KEY_HOME}, {"KEY_END", KEY_END},
        {"KEY_PAGEUP", KEY_PAGEUP}, {"KEY_PAGEDOWN", KEY_PAGEDOWN},
        // Modifiers
        {"KEY_LEFTCTRL", KEY_LEFTCTRL}, {"KEY_RIGHTCTRL", KEY_RIGHTCTRL},
        {"KEY_LEFTALT", KEY_LEFTALT}, {"KEY_RIGHTALT", KEY_RIGHTALT},
        {"KEY_LEFTSHIFT", KEY_LEFTSHIFT}, {"KEY_RIGHTSHIFT", KEY_RIGHTSHIFT},
        {"KEY_LEFTMETA", KEY_LEFTMETA},
        // System & media
        {"KEY_SYSRQ", KEY_SYSRQ}, {"KEY_BRIGHTNESSUP", KEY_BRIGHTNESSUP},
        {"KEY_BRIGHTNESSDOWN", KEY_BRIGHTNESSDOWN}, {"KEY_VOLUMEUP", KEY_VOLUMEUP},
        {"KEY_VOLUMEDOWN", KEY_VOLUMEDOWN}, {"KEY_MUTE", KEY_MUTE},
        {"KEY_PLAYPAUSE", KEY_PLAYPAUSE},
        // Function keys
        {"KEY_F1", KEY_F1}, {"KEY_F2", KEY_F2}, {"KEY_F3", KEY_F3}, {"KEY_F4", KEY_F4},
        {"KEY_F5", KEY_F5}, {"KEY_F6", KEY_F6}, {"KEY_F7", KEY_F7}, {"KEY_F8", KEY_F8},
        {"KEY_F9", KEY_F9}, {"KEY_F10", KEY_F10}, {"KEY_F11", KEY_F11}, {"KEY_F12", KEY_F12},
        // Letters & digits
        {"KEY_A", KEY_A}, {"KEY_B", KEY_B}, {"KEY_C", KEY_C}, {"KEY_D", KEY_D},
        {"KEY_E", KEY_E}, {"KEY_F", KEY_F}, {"KEY_G", KEY_G}, {"KEY_H", KEY_H},
        {"KEY_I", KEY_I}, {"KEY_J", KEY_J}, {"KEY_K", KEY_K}, {"KEY_L", KEY_L},
        {"KEY_M", KEY_M}, {"KEY_N", KEY_N}, {"KEY_O", KEY_O}, {"KEY_P", KEY_P},
        {"KEY_Q", KEY_Q}, {"KEY_R", KEY_R}, {"KEY_S", KEY_S}, {"KEY_T", KEY_T},
        {"KEY_U", KEY_U}, {"KEY_V", KEY_V}, {"KEY_W", KEY_W}, {"KEY_X", KEY_X},
        {"KEY_Y", KEY_Y}, {"KEY_Z", KEY_Z},
        {"KEY_0", KEY_0}, {"KEY_1", KEY_1}, {"KEY_2", KEY_2}, {"KEY_3", KEY_3},
        {"KEY_4", KEY_4}, {"KEY_5", KEY_5}, {"KEY_6", KEY_6}, {"KEY_7", KEY_7},
        {"KEY_8", KEY_8}, {"KEY_9", KEY_9},
        // Punctuation & symbols (full US QWERTY coverage for DeckGlide OSK)
        {"KEY_MINUS", KEY_MINUS}, {"KEY_EQUAL", KEY_EQUAL},
        {"KEY_LEFTBRACE", KEY_LEFTBRACE}, {"KEY_RIGHTBRACE", KEY_RIGHTBRACE},
        {"KEY_BACKSLASH", KEY_BACKSLASH}, {"KEY_SEMICOLON", KEY_SEMICOLON},
        {"KEY_APOSTROPHE", KEY_APOSTROPHE}, {"KEY_GRAVE", KEY_GRAVE},
        {"KEY_COMMA", KEY_COMMA}, {"KEY_DOT", KEY_DOT}, {"KEY_SLASH", KEY_SLASH}
    };
    return kMap;
}

inline ActionBinding parse_action(const std::string& raw);

inline bool parse_action_strict(const std::string& raw, ActionBinding& out) {
    std::string lower = raw;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "none") {
        out = {};
        return true;
    }
    if (raw.empty()) return false; // truncated save: retain previous (see load_config)
    if (lower == "osk") {
        out = {ActionBinding::Kind::OSK, 0, {}};
        return true;
    }
    if (lower.rfind("cmd:", 0) == 0) {
        if (raw.size() == 4) return false; // empty command: retain previous
        out = {ActionBinding::Kind::CMD, 0, raw.substr(4)};
        return true;
    }
    std::string upper = raw;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    const auto& tbl = keycode_table();
    auto it = tbl.find(upper);
    if (it != tbl.end()) {
        out = {ActionBinding::Kind::KEY, it->second, {}};
        return true;
    }
    return false;
}

inline ActionBinding parse_action(const std::string& raw) {
    ActionBinding out{};
    if (!parse_action_strict(raw, out)) return {};
    return out;
}

} // namespace deckglide

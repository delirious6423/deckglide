// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <linux/input-event-codes.h>
#include <string>
#include <string_view>
#include <vector>

namespace deckglide::osk {

enum class SpecialKey : uint8_t {
    NONE = 0,
    SHIFT,
    CTRL,
    ALT,
    SUPER,
    SYMBOLS,
    MOVE,
    SPLIT,
    ONEHAND,
    CLOSE,
    LAYOUT,
    MACRO_1,
    MACRO_2,
    MACRO_3,
};

struct MacroDef {
    const char* id;
    const char* label;
    uint16_t    code;
    bool        ctrl;
    bool        smart_paste; // Ctrl+V if Ctrl latched, else Ctrl+Shift+V
};

inline const std::array<MacroDef, 8>& macro_catalog() {
    static constexpr std::array<MacroDef, 8> kMacros = {{
        {"copy",    "Copy",    KEY_C, true,  false},
        {"paste",   "Paste",   KEY_V, false, true},
        {"sel_all", "Sel All", KEY_A, true,  false},
        {"undo",    "Undo",    KEY_Z, true,  false},
        {"refresh", "Refresh", KEY_R, true,  false},
        {"find",    "Find",    KEY_F, true,  false},
        {"ctrl_c",  "^C Stop", KEY_C, true,  false},
        {"ctrl_r",  "^R Hist", KEY_R, true,  false},
    }};
    return kMacros;
}

inline const MacroDef& find_macro_by_id(std::string_view id) {
    const auto& cat = macro_catalog();
    for (const auto& m : cat) {
        if (id == m.id) return m;
    }
    return cat[0];
}

inline std::array<std::string, 3> parse_macro_slots(std::string_view csv) {
    std::array<std::string, 3> slots = {"copy", "sel_all", "paste"};
    size_t pos = 0;
    for (size_t i = 0; i < 3; ++i) {
        if (pos > csv.size()) break;
        const size_t comma = csv.find(',', pos);
        std::string_view tok = (comma == std::string_view::npos) ? csv.substr(pos) : csv.substr(pos, comma - pos);
        while (!tok.empty() && (tok.front() == ' ' || tok.front() == '\t')) tok.remove_prefix(1);
        while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t')) tok.remove_suffix(1);
        if (!tok.empty()) slots[i] = std::string(find_macro_by_id(tok).id);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return slots;
}

inline std::string join_macro_slots(const std::array<std::string, 3>& slots) {
    return slots[0] + "," + slots[1] + "," + slots[2];
}

struct PanelRect {
    double x = 0, y = 0, w = 0, h = 0;
};

struct KeyDef {
    const char* lower;
    const char* upper;
    const char* sym;
    uint16_t    code;        // Linux KEY_* for lower/upper
    uint16_t    sym_code;    // Linux KEY_* for symbols layer
    bool        sym_shift;   // Whether symbols layer requires Shift
    float       weight;      // Relative key width in row
    SpecialKey  special = SpecialKey::NONE;
    bool        is_mod  = false; // Styled as darker modifier key
    const char* badge   = nullptr; // Optional controller shortcut badge (e.g. "X", "Y", "L1")
};

struct KeyRect {
    int row = 0;
    int col = 0;
    double x = 0, y = 0, w = 0, h = 0;
    const KeyDef* def = nullptr;
};

inline const std::vector<std::vector<KeyDef>>& keyboard_rows() {
    static const std::vector<std::vector<KeyDef>> kRows = {
        // Row 0: Numbers & Backspace
        {
            {"1", "!", "!", KEY_1, KEY_1, true,  1.0f},
            {"2", "@", "@", KEY_2, KEY_2, true,  1.0f},
            {"3", "#", "#", KEY_3, KEY_3, true,  1.0f},
            {"4", "$", "$", KEY_4, KEY_4, true,  1.0f},
            {"5", "%", "%", KEY_5, KEY_5, true,  1.0f},
            {"6", "^", "^", KEY_6, KEY_6, true,  1.0f},
            {"7", "&", "&", KEY_7, KEY_7, true,  1.0f},
            {"8", "*", "*", KEY_8, KEY_8, true,  1.0f},
            {"9", "(", "(", KEY_9, KEY_9, true,  1.0f},
            {"0", ")", ")", KEY_0, KEY_0, true,  1.0f},
            {"-", "_", "_", KEY_MINUS, KEY_MINUS, true, 1.0f},
            {"Bksp", "Bksp", "Bksp", KEY_BACKSPACE, KEY_BACKSPACE, false, 1.6f, SpecialKey::NONE, true, "X"},
        },
        // Row 1: QWERTY
        {
            {"Tab", "Tab", "`", KEY_TAB, KEY_GRAVE, false, 1.3f, SpecialKey::NONE, true},
            {"q", "Q", "~", KEY_Q, KEY_GRAVE, true,  1.0f},
            {"w", "W", "[", KEY_W, KEY_LEFTBRACE, false, 1.0f},
            {"e", "E", "]", KEY_E, KEY_RIGHTBRACE, false, 1.0f},
            {"r", "R", "{", KEY_R, KEY_LEFTBRACE, true,  1.0f},
            {"t", "T", "}", KEY_T, KEY_RIGHTBRACE, true, 1.0f},
            {"y", "Y", "+", KEY_Y, KEY_EQUAL, true,  1.0f},
            {"u", "U", "=", KEY_U, KEY_EQUAL, false, 1.0f},
            {"i", "I", "|", KEY_I, KEY_BACKSLASH, true,  1.0f},
            {"o", "O", "\\", KEY_O, KEY_BACKSLASH, false, 1.0f},
            {"p", "P", ":", KEY_P, KEY_SEMICOLON, true,  1.0f},
            {"\\", "|", "\"", KEY_BACKSLASH, KEY_APOSTROPHE, true, 1.3f},
        },
        // Row 2: ASDF
        {
            {"Shift", "Shift", "Shift", 0, 0, false, 1.6f, SpecialKey::SHIFT, true, "L1"},
            {"a", "A", "F1", KEY_A, KEY_F1, false, 1.0f},
            {"s", "S", "F2", KEY_S, KEY_F2, false, 1.0f},
            {"d", "D", "F3", KEY_D, KEY_F3, false, 1.0f},
            {"f", "F", "F4", KEY_F, KEY_F4, false, 1.0f},
            {"g", "G", "F5", KEY_G, KEY_F5, false, 1.0f},
            {"h", "H", "F6", KEY_H, KEY_F6, false, 1.0f},
            {"j", "J", "'",  KEY_J, KEY_APOSTROPHE, false, 1.0f},
            {"k", "K", ";",  KEY_K, KEY_SEMICOLON, false, 1.0f},
            {"l", "L", "<",  KEY_L, KEY_COMMA, true,  1.0f},
            {"'", "\"", ">", KEY_APOSTROPHE, KEY_DOT, true, 1.0f},
            {"Enter", "Enter", "Enter", KEY_ENTER, KEY_ENTER, false, 1.8f, SpecialKey::NONE, true, "Menu"},
        },
        // Row 3: ZXCV
        {
            {"123", "123", "ABC", 0, 0, false, 1.7f, SpecialKey::SYMBOLS, true, "R1"},
            {"z", "Z", "F7",  KEY_Z, KEY_F7, false, 1.0f},
            {"x", "X", "F8",  KEY_X, KEY_F8, false, 1.0f},
            {"c", "C", "F9",  KEY_C, KEY_F9, false, 1.0f},
            {"v", "V", "F10", KEY_V, KEY_F10, false, 1.0f},
            {"b", "B", "F11", KEY_B, KEY_F11, false, 1.0f},
            {"n", "N", "F12", KEY_N, KEY_F12, false, 1.0f},
            {"m", "M", "Home", KEY_M, KEY_HOME, false, 1.0f},
            {",", "<", "End",  KEY_COMMA, KEY_END, false, 1.0f},
            {".", ">", "Del",  KEY_DOT, KEY_DELETE, false, 1.0f},
            {"/", "?", "PgUp", KEY_SLASH, KEY_PAGEUP, false, 1.0f},
            {"Shift", "Shift", "PgDn", 0, KEY_PAGEDOWN, false, 1.7f, SpecialKey::SHIFT, true},
        },
        // Row 4: Bottom action, terminal modifiers & spacebar row
        {
            {"Move", "Move", "Move", 0, 0, false, 1.25f, SpecialKey::MOVE, true, "View"},
            {"Split", "Split", "Split", 0, 0, false, 1.15f, SpecialKey::SPLIT, true},
            {"1Hand", "1Hand", "1Hand", 0, 0, false, 1.15f, SpecialKey::ONEHAND, true},
            {"Esc", "Esc", "Esc", KEY_ESC, KEY_ESC, false, 1.0f, SpecialKey::NONE, true},
            {"Ctrl", "Ctrl", "Ctrl", 0, 0, false, 1.15f, SpecialKey::CTRL, true, "L5"},
            {"Alt", "Alt", "Super", 0, 0, false, 1.10f, SpecialKey::ALT, true},
            {"Space", "Space", "Space", KEY_SPACE, KEY_SPACE, false, 3.55f, SpecialKey::NONE, false, "Y"},
            {"<", "<", "<", KEY_LEFT, KEY_LEFT, false, 0.92f, SpecialKey::NONE, true},
            {"Dn", "Dn", "Dn", KEY_DOWN, KEY_DOWN, false, 0.92f, SpecialKey::NONE, true},
            {"^", "^", "^", KEY_UP, KEY_UP, false, 0.92f, SpecialKey::NONE, true},
            {">", ">", ">", KEY_RIGHT, KEY_RIGHT, false, 0.92f, SpecialKey::NONE, true},
            {"Close", "Close", "Close", 0, 0, false, 1.35f, SpecialKey::CLOSE, true, "B"},
        },
    };
    return kRows;
}

inline const std::vector<KeyDef>& left_rail_defs() {
    static const std::vector<KeyDef> kLeft = {
        {"Esc",    "Esc",    "Esc",    KEY_ESC, KEY_ESC, false, 1.0f, SpecialKey::NONE,    true},
        {"Copy",   "Copy",   "Copy",   0,       0,       false, 1.0f, SpecialKey::MACRO_1, true},
        {"Sel All","Sel All","Sel All",0,       0,       false, 1.0f, SpecialKey::MACRO_2, true},
        {"Paste",  "Paste",  "Paste",  0,       0,       false, 1.0f, SpecialKey::MACRO_3, true},
        {"Ctrl",   "Ctrl",   "Ctrl",   0,       0,       false, 1.0f, SpecialKey::CTRL,    true, "L5"},
    };
    return kLeft;
}

inline const std::vector<KeyDef>& right_rail_defs() {
    // 0: PgUp, 1: PgDn, 2: Home, 3: End, 4: Del, 5: Up, 6: Left, 7: Down, 8: Right
    static const std::vector<KeyDef> kRight = {
        {"PgUp", "PgUp", "PgUp", KEY_PAGEUP,   KEY_PAGEUP,   false, 1.0f, SpecialKey::NONE, true},
        {"PgDn", "PgDn", "PgDn", KEY_PAGEDOWN, KEY_PAGEDOWN, false, 1.0f, SpecialKey::NONE, true},
        {"Home", "Home", "Home", KEY_HOME,     KEY_HOME,     false, 1.0f, SpecialKey::NONE, true},
        {"End",  "End",  "End",  KEY_END,      KEY_END,      false, 1.0f, SpecialKey::NONE, true},
        {"Del",  "Del",  "Del",  KEY_DELETE,   KEY_DELETE,   false, 1.0f, SpecialKey::NONE, true},
        {"^",    "^",    "^",    KEY_UP,       KEY_UP,       false, 1.0f, SpecialKey::NONE, true},
        {"<",    "<",    "<",    KEY_LEFT,     KEY_LEFT,     false, 1.0f, SpecialKey::NONE, true},
        {"Dn",   "Dn",   "Dn",   KEY_DOWN,     KEY_DOWN,     false, 1.0f, SpecialKey::NONE, true},
        {">",    ">",    ">",    KEY_RIGHT,    KEY_RIGHT,    false, 1.0f, SpecialKey::NONE, true},
    };
    return kRight;
}

// Uniform ANSI 13.5u center grid for Full v5 Side-Rail mode.
inline const std::vector<std::vector<KeyDef>>& full_center_rows() {
    static const std::vector<std::vector<KeyDef>> kRows = {
        // Row 0: 13.5u (11 * 1.0 + 2.5)
        {
            {"1", "!", "!", KEY_1, KEY_1, true,  1.0f},
            {"2", "@", "@", KEY_2, KEY_2, true,  1.0f},
            {"3", "#", "#", KEY_3, KEY_3, true,  1.0f},
            {"4", "$", "$", KEY_4, KEY_4, true,  1.0f},
            {"5", "%", "%", KEY_5, KEY_5, true,  1.0f},
            {"6", "^", "^", KEY_6, KEY_6, true,  1.0f},
            {"7", "&", "&", KEY_7, KEY_7, true,  1.0f},
            {"8", "*", "*", KEY_8, KEY_8, true,  1.0f},
            {"9", "(", "(", KEY_9, KEY_9, true,  1.0f},
            {"0", ")", ")", KEY_0, KEY_0, true,  1.0f},
            {"-", "_", "_", KEY_MINUS, KEY_MINUS, true, 1.0f},
            {"Bksp", "Bksp", "Bksp", KEY_BACKSPACE, KEY_BACKSPACE, false, 2.5f, SpecialKey::NONE, true, "X"},
        },
        // Row 1: 13.5u (1.5 + 10 * 1.0 + 2.0)
        {
            {"Tab", "Tab", "`", KEY_TAB, KEY_GRAVE, false, 1.5f, SpecialKey::NONE, true},
            {"q", "Q", "~", KEY_Q, KEY_GRAVE, true,  1.0f},
            {"w", "W", "[", KEY_W, KEY_LEFTBRACE, false, 1.0f},
            {"e", "E", "]", KEY_E, KEY_RIGHTBRACE, false, 1.0f},
            {"r", "R", "{", KEY_R, KEY_LEFTBRACE, true,  1.0f},
            {"t", "T", "}", KEY_T, KEY_RIGHTBRACE, true,  1.0f},
            {"y", "Y", "+", KEY_Y, KEY_EQUAL, true,  1.0f},
            {"u", "U", "=", KEY_U, KEY_EQUAL, false, 1.0f},
            {"i", "I", "|", KEY_I, KEY_BACKSLASH, true,  1.0f},
            {"o", "O", "\\", KEY_O, KEY_BACKSLASH, false, 1.0f},
            {"p", "P", ":", KEY_P, KEY_SEMICOLON, true,  1.0f},
            {"\\", "|", "\"", KEY_BACKSLASH, KEY_APOSTROPHE, true, 2.0f},
        },
        // Row 2: 13.5u (1.75 + 10 * 1.0 + 1.75)
        {
            {"Shift", "Shift", "Shift", 0, 0, false, 1.75f, SpecialKey::SHIFT, true, "L1"},
            {"a", "A", "F1", KEY_A, KEY_F1, false, 1.0f},
            {"s", "S", "F2", KEY_S, KEY_F2, false, 1.0f},
            {"d", "D", "F3", KEY_D, KEY_F3, false, 1.0f},
            {"f", "F", "F4", KEY_F, KEY_F4, false, 1.0f},
            {"g", "G", "F5", KEY_G, KEY_F5, false, 1.0f},
            {"h", "H", "F6", KEY_H, KEY_F6, false, 1.0f},
            {"j", "J", "'",  KEY_J, KEY_APOSTROPHE, false, 1.0f},
            {"k", "K", ";",  KEY_K, KEY_SEMICOLON, false, 1.0f},
            {"l", "L", "<",  KEY_L, KEY_COMMA, true,  1.0f},
            {"'", "\"", ">", KEY_APOSTROPHE, KEY_DOT, true, 1.0f},
            {"Enter", "Enter", "Enter", KEY_ENTER, KEY_ENTER, false, 1.75f, SpecialKey::NONE, true, "Menu"},
        },
        // Row 3: 13.5u (2.25 + 10 * 1.0 + 1.25)
        {
            {"123", "123", "ABC", 0, 0, false, 2.25f, SpecialKey::SYMBOLS, true, "R1"},
            {"z", "Z", "F7",  KEY_Z, KEY_F7, false, 1.0f},
            {"x", "X", "F8",  KEY_X, KEY_F8, false, 1.0f},
            {"c", "C", "F9",  KEY_C, KEY_F9, false, 1.0f},
            {"v", "V", "F10", KEY_V, KEY_F10, false, 1.0f},
            {"b", "B", "F11", KEY_B, KEY_F11, false, 1.0f},
            {"n", "N", "F12", KEY_N, KEY_F12, false, 1.0f},
            {"m", "M", "Home", KEY_M, KEY_HOME, false, 1.0f},
            {",", "<", "End",  KEY_COMMA, KEY_END, false, 1.0f},
            {".", ">", "Del",  KEY_DOT, KEY_DELETE, false, 1.0f},
            {"/", "?", "PgUp", KEY_SLASH, KEY_PAGEUP, false, 1.0f},
            {"Shift", "Shift", "PgDn", 0, KEY_PAGEDOWN, false, 1.25f, SpecialKey::SHIFT, true},
        },
        // Row 4: 13.5u (1.5 + 8.5 + 1.75 + 1.75)
        {
            {"Alt",   "Alt",   "Alt",   0,         0,         false, 1.5f,  SpecialKey::ALT,   true},
            {"Space", "Space", "Space", KEY_SPACE, KEY_SPACE, false, 8.5f,  SpecialKey::NONE,  false, "Y"},
            {"Super", "Super", "Super", 0,         0,         false, 1.75f, SpecialKey::SUPER, true},
            {"Close", "Close", "Close", 0,         0,         false, 1.75f, SpecialKey::CLOSE, true,  "B"},
        },
    };
    return kRows;
}

// 10-column iPhone-style grid for One-Hand v5 (paired with inner 76px Macro Rail).
inline const std::vector<std::vector<KeyDef>>& one_hand_grid_rows() {
    static const std::vector<std::vector<KeyDef>> kRows = {
        {
            {"1", "!", "!", KEY_1, KEY_1, true,  1.0f},
            {"2", "@", "@", KEY_2, KEY_2, true,  1.0f},
            {"3", "#", "#", KEY_3, KEY_3, true,  1.0f},
            {"4", "$", "$", KEY_4, KEY_4, true,  1.0f},
            {"5", "%", "%", KEY_5, KEY_5, true,  1.0f},
            {"6", "^", "^", KEY_6, KEY_6, true,  1.0f},
            {"7", "&", "&", KEY_7, KEY_7, true,  1.0f},
            {"8", "*", "*", KEY_8, KEY_8, true,  1.0f},
            {"9", "(", "(", KEY_9, KEY_9, true,  1.0f},
            {"0", ")", ")", KEY_0, KEY_0, true,  1.0f},
            {"Bksp", "Bksp", "Bksp", KEY_BACKSPACE, KEY_BACKSPACE, false, 1.45f, SpecialKey::NONE, true, "X"},
        },
        {
            {"q", "Q", "~",  KEY_Q, KEY_GRAVE,      true,  1.0f},
            {"w", "W", "[",  KEY_W, KEY_LEFTBRACE,  false, 1.0f},
            {"e", "E", "]",  KEY_E, KEY_RIGHTBRACE, false, 1.0f},
            {"r", "R", "{",  KEY_R, KEY_LEFTBRACE,  true,  1.0f},
            {"t", "T", "}",  KEY_T, KEY_RIGHTBRACE, true,  1.0f},
            {"y", "Y", "+",  KEY_Y, KEY_EQUAL,      true,  1.0f},
            {"u", "U", "=",  KEY_U, KEY_EQUAL,      false, 1.0f},
            {"i", "I", "|",  KEY_I, KEY_BACKSLASH,  true,  1.0f},
            {"o", "O", "\\", KEY_O, KEY_BACKSLASH,  false, 1.0f},
            {"p", "P", ":",  KEY_P, KEY_SEMICOLON,  true,  1.0f},
        },
        {
            {"a", "A", "-",  KEY_A, KEY_MINUS,      false, 1.0f},
            {"s", "S", "_",  KEY_S, KEY_MINUS,      true,  1.0f},
            {"d", "D", "/",  KEY_D, KEY_SLASH,      false, 1.0f},
            {"f", "F", "?",  KEY_F, KEY_SLASH,      true,  1.0f},
            {"g", "G", ";",  KEY_G, KEY_SEMICOLON,  false, 1.0f},
            {"h", "H", "'",  KEY_H, KEY_APOSTROPHE, false, 1.0f},
            {"j", "J", "\"", KEY_J, KEY_APOSTROPHE, true,  1.0f},
            {"k", "K", ",",  KEY_K, KEY_COMMA,      false, 1.0f},
            {"l", "L", "`",  KEY_L, KEY_GRAVE,      false, 1.0f},
            {"Enter", "Enter", "Enter", KEY_ENTER, KEY_ENTER, false, 1.5f, SpecialKey::NONE, true, "Menu"},
        },
        {
            {"Shift", "Shift", "Tab", 0, KEY_TAB, false, 1.4f, SpecialKey::SHIFT, true, "L1"},
            {"z", "Z", "Home", KEY_Z, KEY_HOME,     false, 1.0f},
            {"x", "X", "End",  KEY_X, KEY_END,      false, 1.0f},
            {"c", "C", "Del",  KEY_C, KEY_DELETE,   false, 1.0f},
            {"v", "V", "PgUp", KEY_V, KEY_PAGEUP,   false, 1.0f},
            {"b", "B", "PgDn", KEY_B, KEY_PAGEDOWN, false, 1.0f},
            {"n", "N", "<",    KEY_N, KEY_COMMA,    true,  1.0f},
            {"m", "M", ">",    KEY_M, KEY_DOT,      true,  1.0f},
            {".", ">", "?",    KEY_DOT, KEY_SLASH,  true,  1.0f},
            {"123", "123", "ABC", 0, 0, false, 1.3f, SpecialKey::SYMBOLS, true, "R1"},
        },
        {
            {"Alt", "Alt", "Super", 0, 0, false, 1.15f, SpecialKey::ALT, true},
            {"Space", "Space", "Space", KEY_SPACE, KEY_SPACE, false, 4.2f, SpecialKey::NONE, false, "Y"},
            {"<", "<", "<", KEY_LEFT,  KEY_LEFT,  false, 0.95f, SpecialKey::NONE, true},
            {"Dn", "Dn", "Dn", KEY_DOWN, KEY_DOWN, false, 0.95f, SpecialKey::NONE, true},
            {"^", "^", "^", KEY_UP,    KEY_UP,    false, 0.95f, SpecialKey::NONE, true},
            {">", ">", ">", KEY_RIGHT, KEY_RIGHT, false, 0.95f, SpecialKey::NONE, true},
        },
    };
    return kRows;
}

inline std::vector<KeyRect> compute_layout(int width, int height, bool split_mode,
                                           PanelRect& left_panel, PanelRect& right_panel,
                                           double& grid_x, double& grid_y,
                                           double& grid_w, double& grid_h,
                                           bool rail_on_right = false) {
    const bool compact = (height <= 300);
    const double pad_top = compact ? 34.0 : 58.0; // Room for top SmartBar strip (40px pills at y=8..48 + gap)
    const double pad_bot = compact ? 6.0  : 14.0;
    const double gap     = compact ? 4.0  : 6.0;
    const int nrows = 5;

    std::vector<KeyRect> rects;
    rects.reserve(72);

    if (!split_mode && width >= 920) {
        // Full v5: Asymmetric Macro Rail (104px) | ANSI 13.5u Center (972px @ 1280) | Nav Rail (154px)
        const double margin_x = 12.0;
        const double l_rail_w = 104.0;
        const double l_gap    = 14.0;
        const double r_gap    = 12.0;
        const double r_rail_w = 154.0;
        const double lx = margin_x;
        const double gx = lx + l_rail_w + l_gap;
        const double rx = width - margin_x - r_rail_w;
        const double gw = std::max(0.0, rx - r_gap - gx);

        grid_x = margin_x;
        grid_y = std::min(pad_top, std::max(0.0, static_cast<double>(height)));
        grid_w = std::max(0.0, static_cast<double>(width) - 2.0 * margin_x);
        grid_h = std::max(0.0, static_cast<double>(height) - pad_top - pad_bot);
        const double row_h = std::max(0.0, (grid_h - gap * (nrows - 1)) / nrows);

        left_panel  = {0, 0, std::max(0.0, static_cast<double>(width)),
                       std::max(0.0, static_cast<double>(height))};
        right_panel = {0, 0, 0, 0};

        const auto& lrail = left_rail_defs();
        const auto& crow  = full_center_rows();
        const auto& rrail = right_rail_defs();
        const double u = std::max(0.0, (gw - 12.0 * gap) / 13.5);
        const double aw = std::max(0.0, (r_rail_w - 2.0 * gap) / 3.0);
        const double hw = std::max(0.0, (r_rail_w - gap) / 2.0);

        for (int r = 0; r < nrows; ++r) {
            const double cy = std::min(grid_y + r * (row_h + gap), grid_y + grid_h);
            int col = 0;
            // Left Macro Rail key
            rects.push_back({r, col++, lx, cy, l_rail_w, row_h, &lrail[r]});

            // Center ANSI keys (exact uniform 1u pitch across rows 0..3)
            double cx = gx;
            const auto& row = crow[r];
            for (size_t c = 0; c < row.size(); ++c) {
                double kw = row[c].weight * u;
                if (c + 1 == row.size()) kw = std::max(0.0, (gx + gw) - cx);
                rects.push_back({r, col++, cx, cy, kw, row_h, &row[c]});
                cx += kw + gap;
            }

            // Right Nav & Ctrl Rail keys (complete TKL nav cluster, well clear of Bksp)
            if (r == 0) {
                rects.push_back({r, col++, rx, cy, hw, row_h, &rrail[0]});            // PgUp
                rects.push_back({r, col++, rx + hw + gap, cy, hw, row_h, &rrail[1]}); // PgDn
            } else if (r == 1) {
                rects.push_back({r, col++, rx, cy, hw, row_h, &rrail[2]});            // Home
                rects.push_back({r, col++, rx + hw + gap, cy, hw, row_h, &rrail[3]}); // End
            } else if (r == 2) {
                rects.push_back({r, col++, rx, cy, r_rail_w, row_h, &rrail[4]});      // Del
            } else if (r == 3) {
                rects.push_back({r, col++, rx + aw + gap, cy, aw, row_h, &rrail[5]}); // Up (inverted-T)
            } else {
                rects.push_back({r, col++, rx, cy, aw, row_h, &rrail[6]});                  // Left
                rects.push_back({r, col++, rx + aw + gap, cy, aw, row_h, &rrail[7]});       // Down
                rects.push_back({r, col++, rx + 2.0 * (aw + gap), cy, aw, row_h, &rrail[8]}); // Right
            }
        }
        return rects;
    }

    if (!split_mode && width < 920) {
        // One-Hand v5: 76px Macro Rail on inner edge + 10-col iPhone-style grid
        const double oh_pad_top = 50.0;
        const double oh_pad_bot = 10.0;
        const double oh_gap     = 5.0;
        const double margin_x   = 10.0;
        const double rail_w     = std::min(76.0, std::max(0.0, static_cast<double>(width)));
        const double rail_gap   = 10.0;

        const double max_w = std::max(0.0, static_cast<double>(width));
        const double max_h = std::max(0.0, static_cast<double>(height));
        grid_x = std::min(margin_x, max_w);
        grid_y = std::min(oh_pad_top, max_h);
        grid_w = std::max(0.0, max_w - 2.0 * margin_x);
        grid_h = std::max(0.0, max_h - oh_pad_top - oh_pad_bot);
        const double row_h = std::max(0.0, (grid_h - oh_gap * (nrows - 1)) / nrows);

        const double rlx = rail_on_right ? std::max(grid_x, std::min(max_w - margin_x - rail_w, grid_x + grid_w))
                                         : grid_x;
        const double eff_rail_w = std::min(rail_w, std::max(0.0, (grid_x + grid_w) - rlx));
        const double gx  = rail_on_right ? grid_x : std::min(grid_x + grid_w, grid_x + eff_rail_w + rail_gap);
        const double gw  = std::max(0.0, grid_w - eff_rail_w - rail_gap);

        left_panel  = {0, 0, max_w, max_h};
        right_panel = {0, 0, 0, 0};

        const auto& lrail = left_rail_defs();
        const auto& g_rows = one_hand_grid_rows();
        for (int r = 0; r < nrows; ++r) {
            const double cy = std::min(grid_y + r * (row_h + oh_gap), grid_y + grid_h);
            int col = 0;
            if (!rail_on_right) {
                rects.push_back({r, col++, rlx, cy, eff_rail_w, row_h, &lrail[r]});
            }
            const auto& row = g_rows[r];
            double total_w = 0.0;
            for (const auto& k : row) total_w += k.weight;
            const double usable_w = std::max(0.0, gw - oh_gap * (row.size() - 1));
            double cx = gx;
            for (size_t c = 0; c < row.size(); ++c) {
                double kw = total_w > 0.0 ? usable_w * (row[c].weight / total_w) : 0.0;
                if (c + 1 == row.size()) kw = std::max(0.0, (gx + gw) - cx);
                rects.push_back({r, col++, std::min(cx, grid_x + grid_w), cy, kw, row_h, &row[c]});
                cx += kw + oh_gap;
            }
            if (rail_on_right) {
                rects.push_back({r, col++, rlx, cy, eff_rail_w, row_h, &lrail[r]});
            }
        }
        return rects;
    }

    // Split Mode uses the classic balanced 2-panel keyboard_rows() layout
    const auto& rows = keyboard_rows();
    const double pad_x = std::max(12.0, width * 0.016);
    grid_x = std::min(pad_x, std::max(0.0, static_cast<double>(width)));
    grid_y = std::min(pad_top, std::max(0.0, static_cast<double>(height)));
    grid_w = std::max(0.0, width - 2.0 * pad_x);
    grid_h = std::max(0.0, height - pad_top - pad_bot);
    const double row_h = std::max(0.0, (grid_h - gap * (nrows - 1)) / nrows);

    if (!split_mode || width < 500) {
        left_panel  = {0, 0, std::max(0.0, static_cast<double>(width)),
                       std::max(0.0, static_cast<double>(height))};
        right_panel = {0, 0, 0, 0};

        for (int r = 0; r < nrows; ++r) {
            const auto& row = rows[r];
            double total_w = 0.0;
            for (const auto& k : row) total_w += k.weight;
            const double usable_w = std::max(0.0, grid_w - gap * (row.size() - 1));
            double cx = grid_x;
            const double cy = std::min(grid_y + r * (row_h + gap), grid_y + grid_h);

            for (int c = 0; c < static_cast<int>(row.size()); ++c) {
                const double kw = usable_w * (row[c].weight / total_w);
                rects.push_back({r, c, std::min(cx, grid_x + grid_w), cy, kw, row_h, &row[c]});
                cx += kw + gap;
            }
        }
        return rects;
    }

    // iPad-style Split Mode: two thumb-friendly side panels with a transparent center gap
    const double center_gap = std::max(140.0, width * 0.16);
    const double side_panel_w = std::max(0.0, (width - center_gap - 2.0 * 10.0) * 0.5);
    const double panel_h = std::max(0.0, height - 8.0);
    const double panel_y = std::min(4.0, std::max(0.0, static_cast<double>(height)));
    left_panel  = {10.0, panel_y, side_panel_w, panel_h};
    right_panel = {width - 10.0 - side_panel_w, panel_y, side_panel_w, panel_h};

    const double inner_pad = 10.0;
    const double lx0 = left_panel.x + inner_pad;
    const double lw  = left_panel.w - 2.0 * inner_pad;
    const double rx0 = right_panel.x + inner_pad;
    const double rw  = right_panel.w - 2.0 * inner_pad;

    // Split index per row: rows 0..3 split 6 left / 6 right; row 4 splits 5 left / 6 right
    static constexpr int kSplitCol[5] = {6, 6, 6, 6, 5};

    for (int r = 0; r < nrows; ++r) {
        const auto& row = rows[r];
        const int split_c = std::min(kSplitCol[r], static_cast<int>(row.size()));
        const double cy = std::min(grid_y + r * (row_h + gap), grid_y + grid_h);

        // Left half
        double l_total = 0.0;
        for (int c = 0; c < split_c; ++c) l_total += row[c].weight;
        double l_usable = std::max(0.0, lw - gap * std::max(0, split_c - 1));
        double cx = lx0;
        for (int c = 0; c < split_c; ++c) {
            double kw = l_usable * (row[c].weight / l_total);
            rects.push_back({r, c, std::min(cx, lx0 + lw), cy, kw, row_h, &row[c]});
            cx += kw + gap;
        }

        // Right half
        const int r_count = static_cast<int>(row.size()) - split_c;
        double r_total = 0.0;
        for (int c = split_c; c < static_cast<int>(row.size()); ++c) r_total += row[c].weight;
        double r_usable = std::max(0.0, rw - gap * std::max(0, r_count - 1));
        cx = rx0;
        for (int c = split_c; c < static_cast<int>(row.size()); ++c) {
            double kw = r_usable * (row[c].weight / r_total);
            rects.push_back({r, c, std::min(cx, rx0 + rw), cy, kw, row_h, &row[c]});
            cx += kw + gap;
        }
    }
    return rects;
}

inline int hit_test(const std::vector<KeyRect>& rects, double x, double y) {
    // 1px tolerance: accumulated key edges can fall a float epsilon short of the
    // clamped cursor position at the grid boundary (taps there were lost).
    // Key gaps are 6px, so ±1px expansion cannot overlap a neighbouring key.
    for (int i = 0; i < static_cast<int>(rects.size()); ++i) {
        const auto& r = rects[i];
        if (x >= r.x - 1.0 && x <= r.x + r.w + 1.0 && y >= r.y - 1.0 && y <= r.y + r.h + 1.0) {
            return i;
        }
    }
    return -1;
}


// Hysteresis + Voronoi nearest-key resolver for dual-trackpad hover:
// 1) Yields (-1) when cursor is in the top SmartBar strip (y < grid_y - 2).
// 2) Keeps prev_key while cursor remains within +3.5px sticky margin (zero boundary LRA chatter).
// 3) Exact hit_test match, or nearest key within 8px inter-key trench (eliminates dead gap clicks).
inline int resolve_key_hover(const std::vector<KeyRect>& rects, double x, double y,
                             int prev_key, double grid_y, double hysteresis_px = 3.5) {
    if (!std::isfinite(x) || !std::isfinite(y)) return -1;
    if (y < grid_y - 2.0 || rects.empty()) return -1;

    if (prev_key >= 0 && prev_key < static_cast<int>(rects.size())) {
        const auto& pr = rects[prev_key];
        if (x >= pr.x - hysteresis_px && x <= pr.x + pr.w + hysteresis_px &&
            y >= pr.y - hysteresis_px && y <= pr.y + pr.h + hysteresis_px) {
            return prev_key;
        }
    }

    const int direct = hit_test(rects, x, y);
    if (direct >= 0) return direct;

    constexpr double kMaxSnapDist = 8.5;
    int best_idx = -1;
    double best_d2 = kMaxSnapDist * kMaxSnapDist;
    for (int i = 0; i < static_cast<int>(rects.size()); ++i) {
        const auto& r = rects[i];
        const double dx = (x < r.x) ? (r.x - x) : ((x > r.x + r.w) ? (x - (r.x + r.w)) : 0.0);
        const double dy = (y < r.y) ? (r.y - y) : ((y > r.y + r.h) ? (y - (r.y + r.h)) : 0.0);
        const double d2 = dx * dx + dy * dy;
        if (d2 <= best_d2) {
            best_d2 = d2;
            best_idx = i;
        }
    }
    return best_idx;
}

} // namespace deckglide::osk

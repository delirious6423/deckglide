// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <linux/input-event-codes.h>
#include <string>
#include <vector>

namespace deckglide::osk {

enum class SpecialKey : uint8_t {
    NONE = 0,
    SHIFT,
    SYMBOLS,
    MOVE,
    CLOSE,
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
            {"Enter", "Enter", "Enter", KEY_ENTER, KEY_ENTER, false, 1.8f, SpecialKey::NONE, true, "R2"},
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
            {"/", "?", "?",    KEY_SLASH, KEY_SLASH, true, 1.0f},
            {"Shift", "Shift", "Shift", 0, 0, false, 1.7f, SpecialKey::SHIFT, true},
        },
        // Row 4: Bottom action & spacebar row
        {
            {"Move", "Move", "Move", 0, 0, false, 1.7f, SpecialKey::MOVE, true, "View"},
            {"Esc", "Esc", "Esc", KEY_ESC, KEY_ESC, false, 1.2f, SpecialKey::NONE, true},
            {"Space", "Space", "Space", KEY_SPACE, KEY_SPACE, false, 5.2f, SpecialKey::NONE, false, "Y"},
            {"<", "<", "<", KEY_LEFT, KEY_LEFT, false, 1.0f, SpecialKey::NONE, true},
            {"v", "v", "v", KEY_DOWN, KEY_DOWN, false, 1.0f, SpecialKey::NONE, true},
            {"^", "^", "^", KEY_UP, KEY_UP, false, 1.0f, SpecialKey::NONE, true},
            {">", ">", ">", KEY_RIGHT, KEY_RIGHT, false, 1.0f, SpecialKey::NONE, true},
            {"Close", "Close", "Close", 0, 0, false, 1.7f, SpecialKey::CLOSE, true, "B"},
        },
    };
    return kRows;
}

inline std::vector<KeyRect> compute_layout(int width, int height, double& grid_x, double& grid_y,
                                           double& grid_w, double& grid_h) {
    const auto& rows = keyboard_rows();
    const double pad_x = std::max(14.0, width * 0.02);
    const double pad_top = 42.0; // Room for top glide suggestion strip
    const double legend_h = 10.0;
    const double gap = 6.0;

    grid_x = pad_x;
    grid_y = pad_top;
    grid_w = width - 2.0 * pad_x;
    grid_h = height - pad_top - legend_h - 8.0;

    const int nrows = static_cast<int>(rows.size());
    const double row_h = (grid_h - gap * (nrows - 1)) / nrows;

    std::vector<KeyRect> rects;
    rects.reserve(64);

    for (int r = 0; r < nrows; ++r) {
        const auto& row = rows[r];
        double total_w = 0.0;
        for (const auto& k : row) total_w += k.weight;
        const double usable_w = grid_w - gap * (row.size() - 1);
        double cx = grid_x;
        const double cy = grid_y + r * (row_h + gap);

        for (int c = 0; c < static_cast<int>(row.size()); ++c) {
            const double kw = usable_w * (row[c].weight / total_w);
            rects.push_back({r, c, cx, cy, kw, row_h, &row[c]});
            cx += kw + gap;
        }
    }
    return rects;
}

inline int hit_test(const std::vector<KeyRect>& rects, double x, double y) {
    for (int i = 0; i < static_cast<int>(rects.size()); ++i) {
        const auto& r = rects[i];
        if (x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h) {
            return i;
        }
    }
    return -1;
}

} // namespace deckglide::osk

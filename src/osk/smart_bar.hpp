// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "cmd_queue.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <linux/input-event-codes.h>
#include <string>
#include <string_view>
#include <vector>

namespace deckglide::osk {

// Maps a Linux KEY_* + shift flag to its US QWERTY ASCII character (0 if non-printable/navigation).
inline char keycode_to_ascii(uint16_t code, bool shifted) {
    switch (code) {
        case KEY_A: return shifted ? 'A' : 'a';
        case KEY_B: return shifted ? 'B' : 'b';
        case KEY_C: return shifted ? 'C' : 'c';
        case KEY_D: return shifted ? 'D' : 'd';
        case KEY_E: return shifted ? 'E' : 'e';
        case KEY_F: return shifted ? 'F' : 'f';
        case KEY_G: return shifted ? 'G' : 'g';
        case KEY_H: return shifted ? 'H' : 'h';
        case KEY_I: return shifted ? 'I' : 'i';
        case KEY_J: return shifted ? 'J' : 'j';
        case KEY_K: return shifted ? 'K' : 'k';
        case KEY_L: return shifted ? 'L' : 'l';
        case KEY_M: return shifted ? 'M' : 'm';
        case KEY_N: return shifted ? 'N' : 'n';
        case KEY_O: return shifted ? 'O' : 'o';
        case KEY_P: return shifted ? 'P' : 'p';
        case KEY_Q: return shifted ? 'Q' : 'q';
        case KEY_R: return shifted ? 'R' : 'r';
        case KEY_S: return shifted ? 'S' : 's';
        case KEY_T: return shifted ? 'T' : 't';
        case KEY_U: return shifted ? 'U' : 'u';
        case KEY_V: return shifted ? 'V' : 'v';
        case KEY_W: return shifted ? 'W' : 'w';
        case KEY_X: return shifted ? 'X' : 'x';
        case KEY_Y: return shifted ? 'Y' : 'y';
        case KEY_Z: return shifted ? 'Z' : 'z';
        case KEY_1: return shifted ? '!' : '1';
        case KEY_2: return shifted ? '@' : '2';
        case KEY_3: return shifted ? '#' : '3';
        case KEY_4: return shifted ? '$' : '4';
        case KEY_5: return shifted ? '%' : '5';
        case KEY_6: return shifted ? '^' : '6';
        case KEY_7: return shifted ? '&' : '7';
        case KEY_8: return shifted ? '*' : '8';
        case KEY_9: return shifted ? '(' : '9';
        case KEY_0: return shifted ? ')' : '0';
        case KEY_SPACE:      return ' ';
        case KEY_ENTER:      return '\n';
        case KEY_TAB:        return '\t';
        case KEY_MINUS:      return shifted ? '_' : '-';
        case KEY_EQUAL:      return shifted ? '+' : '=';
        case KEY_LEFTBRACE:  return shifted ? '{' : '[';
        case KEY_RIGHTBRACE: return shifted ? '}' : ']';
        case KEY_BACKSLASH:  return shifted ? '|' : '\\';
        case KEY_SEMICOLON:  return shifted ? ':' : ';';
        case KEY_APOSTROPHE: return shifted ? '"' : '\'';
        case KEY_GRAVE:      return shifted ? '~' : '`';
        case KEY_COMMA:      return shifted ? '<' : ',';
        case KEY_DOT:        return shifted ? '>' : '.';
        case KEY_SLASH:      return shifted ? '?' : '/';
        default:             return '\0';
    }
}

// Inverse mapping for re-emitting saved ASCII text (e.g. undo / keep-original).
inline bool ascii_to_key(char c, uint16_t& code, bool& shifted) {
    shifted = false;
    if (c >= 'a' && c <= 'z') {
        static constexpr uint16_t kLower[26] = {
            KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J,
            KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T,
            KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
        };
        code = kLower[c - 'a'];
        return true;
    }
    if (c >= 'A' && c <= 'Z') {
        static constexpr uint16_t kUpper[26] = {
            KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J,
            KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T,
            KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z
        };
        code = kUpper[c - 'A'];
        shifted = true;
        return true;
    }
    switch (c) {
        case '0': code = KEY_0; return true;
        case '1': code = KEY_1; return true;
        case '2': code = KEY_2; return true;
        case '3': code = KEY_3; return true;
        case '4': code = KEY_4; return true;
        case '5': code = KEY_5; return true;
        case '6': code = KEY_6; return true;
        case '7': code = KEY_7; return true;
        case '8': code = KEY_8; return true;
        case '9': code = KEY_9; return true;
        case ' ':  code = KEY_SPACE; return true;
        case '\n': code = KEY_ENTER; return true;
        case '\t': code = KEY_TAB; return true;
        case '.':  code = KEY_DOT; return true;
        case ',':  code = KEY_COMMA; return true;
        case '-':  code = KEY_MINUS; return true;
        case '=':  code = KEY_EQUAL; return true;
        case '/':  code = KEY_SLASH; return true;
        case '\'': code = KEY_APOSTROPHE; return true;
        case ';':  code = KEY_SEMICOLON; return true;
        case '[':  code = KEY_LEFTBRACE; return true;
        case ']':  code = KEY_RIGHTBRACE; return true;
        case '\\': code = KEY_BACKSLASH; return true;
        case '`':  code = KEY_GRAVE; return true;
        case '!':  code = KEY_1; shifted = true; return true;
        case '@':  code = KEY_2; shifted = true; return true;
        case '#':  code = KEY_3; shifted = true; return true;
        case '$':  code = KEY_4; shifted = true; return true;
        case '%':  code = KEY_5; shifted = true; return true;
        case '^':  code = KEY_6; shifted = true; return true;
        case '&':  code = KEY_7; shifted = true; return true;
        case '*':  code = KEY_8; shifted = true; return true;
        case '(':  code = KEY_9; shifted = true; return true;
        case ')':  code = KEY_0; shifted = true; return true;
        case '_':  code = KEY_MINUS; shifted = true; return true;
        case '+':  code = KEY_EQUAL; shifted = true; return true;
        case '?':  code = KEY_SLASH; shifted = true; return true;
        case '"':  code = KEY_APOSTROPHE; shifted = true; return true;
        case ':':  code = KEY_SEMICOLON; shifted = true; return true;
        case '{':  code = KEY_LEFTBRACE; shifted = true; return true;
        case '}':  code = KEY_RIGHTBRACE; shifted = true; return true;
        case '|':  code = KEY_BACKSLASH; shifted = true; return true;
        case '~':  code = KEY_GRAVE; shifted = true; return true;
        case '<':  code = KEY_COMMA; shifted = true; return true;
        case '>':  code = KEY_DOT; shifted = true; return true;
        default:   return false;
    }
}

// Bounded 32-character history of what the OSK emitted (zero heap allocations).
// Updated exclusively through send_key() when no Ctrl/Alt/Meta chord is active.
class TypedHistory {
public:
    static constexpr size_t kMaxChars = 32;

    // Context: whether our tail is known to reflect the field at the cursor.
    // Starts unknown (reopen mid-text in an existing field is indistinguishable
    // from a fresh empty field, so we must not assume sentence-start).
    bool context_known() const { return context_known_; }
    // Marks an empty field as known sentence-start. No production caller yet:
    // reopening mid-text is indistinguishable from a genuinely empty field, so
    // production starts unknown; kept for a future real field-empty signal.
    void note_field_empty() { len_ = 0; context_known_ = true; }

    void push_char(char c) {
        if (c == '\0') return;
        context_known_ = true;
        if (len_ == kMaxChars) {
            for (size_t i = 1; i < kMaxChars; ++i) buf_[i - 1] = buf_[i];
            buf_[kMaxChars - 1] = c;
        } else {
            buf_[len_++] = c;
        }
    }

    void pop() {
        if (len_ > 0) --len_;
        if (len_ == 0) context_known_ = false; // backspace-to-empty: preceding context unknown
    }

    // Approximate local sync after sending Ctrl+Backspace (WORD_DELETE) to the target app.
    void pop_word() {
        while (len_ > 0 && std::isspace(static_cast<unsigned char>(buf_[len_ - 1]))) --len_;
        while (len_ > 0 && !std::isspace(static_cast<unsigned char>(buf_[len_ - 1]))) --len_;
        if (len_ == 0) context_known_ = false;
    }

    void clear() { len_ = 0; context_known_ = false; }

    // ctrl: the Ctrl bit specifically. ASCII-equivalent chords (H/M/J/I)
    // only apply under Ctrl; under Alt/Meta they fall to the clear list
    // below (unknown-context, conservative) rather than typing history.
    void record_key(uint16_t code, bool shifted, bool has_non_shift_mod = false, bool ctrl = false) {
        if (has_non_shift_mod) {
            // Chords like Ctrl+C, Ctrl+W, Alt+B alter cursor/app state without typing literal letters
            if (code == KEY_BACKSPACE) {
                pop_word(); // Ctrl/Alt+Bksp deletes a word in the field
                return;
            }
            if (code == KEY_ENTER || code == KEY_TAB) { clear(); return; }
            if (ctrl && code == KEY_H) { pop(); return; }        // Ctrl+H = Backspace
            if (ctrl && (code == KEY_M || code == KEY_J)) {      // Ctrl+M/J = Enter
                push_char('\n');
                return;
            }
            if (ctrl && (code == KEY_I || code == KEY_MINUS)) { clear(); return; } // Ctrl+I = Tab, Ctrl+_ = undo
            // Cursor-motion/edit chords invalidate the tail unless already cleared above.
            if (code == KEY_W || code == KEY_U || code == KEY_C ||
                code == KEY_Y || code == KEY_D || code == KEY_T ||
                code == KEY_Z || code == KEY_R ||
                code == KEY_H || code == KEY_M || code == KEY_J || code == KEY_I ||
                code == KEY_N || code == KEY_P ||
                code == KEY_A || code == KEY_B || code == KEY_E || code == KEY_F ||
                code == KEY_K || code == KEY_LEFT || code == KEY_RIGHT ||
                code == KEY_UP || code == KEY_DOWN || code == KEY_HOME ||
                code == KEY_END || code == KEY_PAGEUP || code == KEY_PAGEDOWN ||
                code == KEY_DELETE)
                clear();
            clear(); // unhandled chord (Ctrl+X/O/V/L, digits...): unknown field effect
            return;
        }
        if (code == KEY_BACKSPACE) {
            pop();
            return;
        }
        // Cursor navigation / Delete / Escape invalidates our local tail assumption.
        if (code == KEY_LEFT || code == KEY_RIGHT || code == KEY_UP || code == KEY_DOWN ||
            code == KEY_HOME || code == KEY_END || code == KEY_PAGEUP || code == KEY_PAGEDOWN ||
            code == KEY_DELETE || code == KEY_ESC) {
            clear();
            return;
        }
        char c = keycode_to_ascii(code, shifted);
        if (c != '\0') push_char(c);
    }

    bool empty() const { return len_ == 0; }
    size_t size() const { return len_; }
    char back() const { return len_ > 0 ? buf_[len_ - 1] : '\0'; }
    std::string_view view() const { return {buf_.data(), len_}; }

    // Trailing contiguous ASCII letter run (for prefix completion and auto-correct).
    std::string current_word() const {
        size_t start = len_;
        while (start > 0 && std::isalpha(static_cast<unsigned char>(buf_[start - 1]))) {
            --start;
        }
        return std::string(buf_.data() + start, len_ - start);
    }

private:
    std::array<char, kMaxChars> buf_{};
    size_t len_ = 0;
    bool context_known_ = false;
};

// Printable character keys whose output changes under Shift (letters/digits/punct).
// Navigation/editing keys (Tab, arrows, Backspace, Enter, Delete, Space) are excluded:
// Caps/Shift must never transform them into Shift-variants. One-shot Shift is also
// not consumed by arrows (Shift+Arrow = selection, decided behaviour).
inline bool is_printable_key(uint16_t code) {
    const char c = keycode_to_ascii(code, false);
    return c != '\0' && c != '\n' && c != '\t' && c != ' ';
}

// SmartBar item model
enum class BarKind : uint8_t {
    WORD   = 0,
    ACTION = 1,
};

enum class BarAction : uint8_t {
    NONE = 0,
    KEEP_ORIGINAL, // Restore word before auto-correct
    WORD_DELETE,   // Send Ctrl+Backspace (WORD_DELETE IPC)
    UNDO_COMMIT,   // Revert last glide/suggestion commit
    MACRO_TAB,     // Idle terminal quick-pill: Tab
    MACRO_CTRL_C,  // Idle terminal quick-pill: Ctrl+C
    MACRO_CTRL_R,  // Idle terminal quick-pill: Ctrl+R (reverse history search)
    MACRO_PASTE,   // Idle terminal quick-pill: Paste (Shift+Insert / Ctrl+Shift+V)
    MACRO_SLASH,   // Idle terminal quick-pill: /
    MACRO_TILDE,   // Idle terminal quick-pill: ~
    TOGGLE_GHOST,  // Cycle Solid -> Translucent -> Ghost Wireframe overlay
    OPEN_LAYOUT,   // Toggle inline SmartBar Layout Strip (pinned above Esc)
    LAYOUT_FULL,   // Switch to Full side-rail layout
    LAYOUT_SPLIT,  // Switch to Split layout
    LAYOUT_1H_LEFT,  // Switch to One-Hand left-docked layout
    LAYOUT_1H_RIGHT, // Switch to One-Hand right-docked layout
    LAYOUT_MOVE,   // Toggle top / bottom anchor
    LAYOUT_CLOSE,  // Dismiss OSK (useful in One-Hand mode)
    LAYOUT_DONE,   // Close inline SmartBar strip
    MACRO_PICK,    // Assign payload macro ID to active long-pressed rail slot
};

struct BarItem {
    BarKind     kind   = BarKind::WORD;
    BarAction   action = BarAction::NONE;
    std::string label;
    std::string payload; // Word text for WORD, original text for KEEP_ORIGINAL
};

struct LastCommit {
    bool        active        = false;
    size_t      committed_len = 0;
    std::string previous_text;
};

struct CorrectionUndo {
    bool        active       = false;
    std::string original;
    size_t      replaced_len = 0;
};

// Pure function computing SmartBar items from current typing state.
// Action ranking: correction-undo > delete-word > undo-commit.
inline std::vector<BarItem> compute_smart_bar(
    const TypedHistory& history,
    const std::vector<std::string>& suggestions,
    const LastCommit& last_commit,
    const CorrectionUndo& correction = {}) {
    (void)history; // WORD_DELETE visibility is history-independent (see below)

    std::vector<BarItem> items;
    items.reserve(6);

    // 1. Word suggestions (glide candidates or prefix completions, up to 3;
    //    empty entries don't consume a slot)
    for (const auto& sug : suggestions) {
        size_t word_count = 0;
        for (const auto& it : items) if (it.kind == BarKind::WORD) ++word_count;
        if (word_count >= 3) break;
        if (!sug.empty()) items.push_back({BarKind::WORD, BarAction::NONE, sug, sug});
    }

    // 2. Contextual action pills: correction-undo > undo-commit, then the
    //    persistent delete-word pill last (compute_bar_rects pins it to the
    //    right edge, beside Backspace, for thumb reach).
    if (correction.active && !correction.original.empty()) {
        items.push_back({BarKind::ACTION, BarAction::KEEP_ORIGINAL,
                         "keep " + correction.original, correction.original});
    }
    if (last_commit.active && last_commit.committed_len > 0) {
        items.push_back({BarKind::ACTION, BarAction::UNDO_COMMIT, "undo", last_commit.previous_text});
    }
    // WORD_DELETE is persistent: always present regardless of TypedHistory.
    // It sends Ctrl+Backspace, so the target app deletes its own last word --
    // including text inserted externally (dictation, paste) that never passed
    // through send_key() and therefore never entered TypedHistory.
    items.push_back({BarKind::ACTION, BarAction::WORD_DELETE, "del word", {}});

    return items;
}

// Clickable terminal & shell quick-pills rendered in the SmartBar whenever no typing suggestions are active.
// WORD_DELETE trails the bar (pinned to the right edge by compute_bar_rects,
// beside Backspace) so the persistent delete-word pill (muted rose, like in the typing
// SmartBar) is present even with empty OSK history: fresh open, >2s idle, or
// after dictating text externally.
inline std::vector<BarItem> compute_idle_macro_bar() {
    return {
        {BarKind::ACTION, BarAction::MACRO_TAB,    "Tab",      {}},
        {BarKind::ACTION, BarAction::MACRO_CTRL_C, "Ctrl+C",   {}},
        {BarKind::ACTION, BarAction::MACRO_CTRL_R, "Ctrl+R",   {}},
        {BarKind::ACTION, BarAction::MACRO_PASTE,  "Paste",    {}},
        {BarKind::ACTION, BarAction::MACRO_SLASH,  "/",        {}},
        {BarKind::ACTION, BarAction::TOGGLE_GHOST, "Ghost",    {}},
        {BarKind::ACTION, BarAction::WORD_DELETE,  "del word", {}},
    };
}

struct BarRect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
};

// Shared layout geometry for SmartBar rendering, hit-testing, and Wayland input region.
inline std::vector<BarRect> compute_bar_rects(
    const std::vector<BarItem>& items, int width,
    bool split_mode = false,
    double left_x = 0.0, double left_w = 0.0,
    double right_x = 0.0, double right_w = 0.0,
    int surface_h = 360,
    bool pin_left_macros = false,
    bool pin_layout_btn = false,
    double layout_btn_x = 0.0, double layout_btn_w = 0.0) {

    std::vector<BarRect> rects;
    if (items.empty() || width <= 0) return rects;

    const bool compact = (surface_h <= 300);
    const bool one_hand_bar = (!split_mode && width < 920 && !compact);
    const double pill_h = one_hand_bar ? 34.0 : (compact ? 24.0 : 40.0);
    const double py     = one_hand_bar ? 8.0  : (compact ? 5.0  : 8.0);
    auto pill_w_for = [&](size_t idx) {
        const auto& it = items[idx];
        return (it.kind == BarKind::WORD)
            ? std::clamp(static_cast<double>(it.label.size()) * 11.0 + 44.0, 110.0, 170.0)
            : std::clamp(static_cast<double>(it.label.size()) * 10.0 + 34.0, 62.0, 170.0);
    };
    auto layout_group = [&](const std::vector<size_t>& idxs, double box_x, double box_w, double gap) {
        if (idxs.empty() || box_w <= 0.0) return;
        const double max_total_w = box_w;
        std::vector<double> widths;
        widths.reserve(idxs.size());
        double sum_w = 0.0;
        for (size_t idx : idxs) {
            double w = pill_w_for(idx);
            widths.push_back(w);
            sum_w += w;
        }
        const double gaps_w = gap * static_cast<double>(idxs.size() - 1);
        if (sum_w + gaps_w > max_total_w && sum_w > 0.0) {
            const double avail = std::max(1.0, max_total_w - gaps_w);
            const double scale = avail / sum_w;
            sum_w = 0.0;
            for (double& w : widths) {
                w = std::max(44.0, w * scale);
                sum_w += w;
            }
            if (sum_w + gaps_w > max_total_w && sum_w > 0.0) {
                const double clamp_scale = avail / sum_w;
                sum_w = 0.0;
                for (double& w : widths) {
                    w *= clamp_scale;
                    sum_w += w;
                }
            }
        }
        const double total_w = sum_w + gaps_w;
        double cx = box_x + (box_w - total_w) * 0.5;
        for (size_t k = 0; k < idxs.size(); ++k) {
            rects[idxs[k]] = {cx, py, widths[k], pill_h};
            cx += widths[k] + gap;
        }
    };
    // WORD_DELETE is pinned to the right edge of its box (right panel in split
    // mode), beside Backspace at the top-right of the grid, so the thumb that
    // reaches Bksp reaches it too. Falls back to the centered group when the
    // box is too narrow to reserve a slot (tiny surfaces).
    auto layout_with_pin = [&](const std::vector<size_t>& idxs, double box_x, double box_w, double gap) {
        int wd = -1;
        std::vector<size_t> left_pins;
        for (size_t idx : idxs) {
            const auto& it = items[idx];
            if (it.kind == BarKind::ACTION && it.action == BarAction::WORD_DELETE) {
                wd = static_cast<int>(idx);
            } else if (pin_left_macros && it.kind == BarKind::ACTION &&
                       (it.action == BarAction::MACRO_CTRL_C ||
                        it.action == BarAction::MACRO_CTRL_R ||
                        it.action == BarAction::MACRO_PASTE)) {
                left_pins.push_back(idx);
            }
        }
        double left_used = 0.0;
        if (!left_pins.empty()) {
            double total_lp = 0.0;
            for (size_t k = 0; k < left_pins.size(); ++k) {
                total_lp += pill_w_for(left_pins[k]) + (k > 0 ? gap : 0.0);
            }
            const double right_reserve = (wd >= 0) ? (pill_w_for(static_cast<size_t>(wd)) + gap) : 0.0;
            if (box_w >= total_lp + right_reserve + gap + 120.0) {
                double lx = box_x;
                for (size_t idx : left_pins) {
                    const double lw = pill_w_for(idx);
                    rects[idx] = {lx, py, lw, pill_h};
                    lx += lw + gap;
                }
                left_used = total_lp + gap;
            } else {
                left_pins.clear(); // too narrow to pin safely; fall back to centered layout
            }
        }
        auto is_left_pin = [&](size_t idx) {
            for (size_t lp : left_pins) if (lp == idx) return true;
            return false;
        };
        if (wd < 0) {
            std::vector<size_t> rest;
            for (size_t idx : idxs) if (!is_left_pin(idx)) rest.push_back(idx);
            layout_group(rest, box_x + left_used, std::max(0.0, box_w - left_used), gap);
            return;
        }
        const double pw = pill_w_for(static_cast<size_t>(wd));
        if (box_w - left_used < pw + gap + 80.0) {
            layout_group(idxs, box_x, box_w, gap);
            return;
        }
        std::vector<size_t> rest;
        for (size_t idx : idxs) {
            if (static_cast<int>(idx) != wd && !is_left_pin(idx)) rest.push_back(idx);
        }
        layout_group(rest, box_x + left_used, std::max(0.0, box_w - left_used - pw - gap), gap);
        rects[static_cast<size_t>(wd)] = {box_x + box_w - pw, py, pw, pill_h};
    };

    rects.resize(items.size());
    if (split_mode && left_w > 0.0 && right_w > 0.0) {
        std::vector<size_t> word_idxs, action_idxs;
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].kind == BarKind::WORD) word_idxs.push_back(i);
            else                                action_idxs.push_back(i);
        }
        const double pad = 10.0;
        if (word_idxs.empty() && action_idxs.size() >= 4) {
            // Idle split: halve the macro pills across panels, but keep
            // WORD_DELETE out of the halving so it pins to the right panel's
            // far edge (beside Backspace) instead of landing mid-row.
            std::vector<size_t> acts = action_idxs;
            int wd = -1;
            for (size_t k = 0; k < acts.size(); ++k) {
                if (items[acts[k]].action == BarAction::WORD_DELETE) {
                    wd = static_cast<int>(acts[k]);
                    acts.erase(acts.begin() + static_cast<ptrdiff_t>(k));
                    break;
                }
            }
            const size_t half = acts.size() / 2;
            std::vector<size_t> l_grp(acts.begin(), acts.begin() + static_cast<ptrdiff_t>(half));
            std::vector<size_t> r_grp(acts.begin() + static_cast<ptrdiff_t>(half), acts.end());
            if (wd >= 0) r_grp.push_back(static_cast<size_t>(wd));
            layout_group(l_grp, left_x + pad,  std::max(0.0, left_w - 2.0 * pad),  8.0);
            layout_with_pin(r_grp, right_x + pad, std::max(0.0, right_w - 2.0 * pad), 8.0);
        } else {
            layout_group(word_idxs,   left_x + pad,  std::max(0.0, left_w - 2.0 * pad),  8.0);
            layout_with_pin(action_idxs, right_x + pad, std::max(0.0, right_w - 2.0 * pad), 8.0);
        }
    } else {
        std::vector<size_t> all_idxs;
        all_idxs.reserve(items.size());
        int layout_idx = -1;
        for (size_t i = 0; i < items.size(); ++i) {
            if (pin_layout_btn && layout_btn_w > 0.0 &&
                items[i].kind == BarKind::ACTION &&
                items[i].action == BarAction::OPEN_LAYOUT) {
                layout_idx = static_cast<int>(i);
            } else {
                all_idxs.push_back(i);
            }
        }
        if (layout_idx >= 0) {
            rects[static_cast<size_t>(layout_idx)] = {layout_btn_x, py, layout_btn_w, pill_h};
            const bool on_right = (layout_btn_x + layout_btn_w * 0.5 > width * 0.5);
            const double box_x = on_right ? 10.0 : (layout_btn_x + layout_btn_w + 14.0);
            const double box_r = on_right ? (layout_btn_x - 10.0) : (width - 12.0);
            layout_with_pin(all_idxs, box_x, std::max(0.0, box_r - box_x), 10.0);
        } else {
            layout_with_pin(all_idxs, 14.0, std::max(0.0, static_cast<double>(width) - 28.0), 10.0);
        }
    }
    return rects;
}

inline int hit_bar_rects(const std::vector<BarRect>& rects, double x, double y,
                         double grid_y = 1e9) {
    for (int i = 0; i < static_cast<int>(rects.size()); ++i) {
        const auto& r = rects[i];
        if (r.w <= 0.0 || r.h <= 0.0) continue; // degenerate empty rects never hit
        // Vertical tolerance below the pill reaches into the gap before the
        // number row but never into it: compact pills end at 29 with grid_y
        // 34 (tolerance 4), non-compact pills end at 46 with grid_y 58 (6).
        const double below = std::min(6.0, std::max(0.0, grid_y - (r.y + r.h) - 1.0));
        if (x >= r.x && x <= r.x + r.w && y >= (r.y - 4.0) && y <= (r.y + r.h + below)) {
            return i;
        }
    }
    return -1;
}


// Emits word letters (with capitalization flags) plus a single trailing space ONLY if
// the last emitted character in history is not already a space. Returns total keys emitted.
template <typename EmitFn>
inline size_t emit_word_with_space(const std::string& word, bool capitalize_first, bool all_caps,
                                   const TypedHistory& history, EmitFn&& emit_fn) {
    size_t emitted = 0;
    char last_emitted = '\0';
    bool first_letter_done = false;
    for (size_t i = 0; i < word.size(); ++i) {
        uint16_t code = 0;
        bool shifted = false;
        if (!ascii_to_key(word[i], code, shifted) || code == 0) continue;
        const bool is_letter =
            (word[i] >= 'a' && word[i] <= 'z') || (word[i] >= 'A' && word[i] <= 'Z');
        const bool is_digit = word[i] >= '0' && word[i] <= '9';
        bool upper = shifted || (all_caps && is_letter) ||
                     (capitalize_first && is_letter && !first_letter_done);
        if (is_letter || is_digit) first_letter_done = true;
        if (!emit_fn(code, upper)) break; // drop mid-word: abort composite
        ++emitted;
        last_emitted = word[i];
    }
    // Decide from what was actually emitted, not the (possibly snapshot)
    // history: a snapshot ending in ' ' must not swallow the separator.
    const bool need_space = emitted > 0 ? (last_emitted != ' ')
                                        : (history.empty() || history.back() != ' ');
    if (need_space && emit_fn(KEY_SPACE, false)) {
        ++emitted;
    }
    return emitted;
}


// Phone-style auto-capitalization from TypedHistory tail:
// true only on known sentence-start (known-empty, or last non-space char is
// '.', '!', '?', or '\n'); false on unknown context (fresh/reopened field,
// after cursor movement, or backspace-to-empty-from-nonempty).
inline bool auto_shift(const TypedHistory& history) {
    if (!history.context_known()) return false;
    if (history.empty()) return true;
    const std::string_view v = history.view();
    size_t i = v.size();
    while (i > 0 && v[i - 1] == ' ') --i;
    if (i == 0) return false; // all-spaces tail: no preceding-char evidence (len==0 handled above)
    const char c = v[i - 1];
    return c == '.' || c == '!' || c == '?' || c == '\n';
}

// Effective uppercase state for letters (Caps Lock overrides; one-key override suppresses auto-shift).
inline bool is_effective_upper(bool shift_active, bool caps_lock, bool auto_cap_enabled,
                               bool auto_shift_override, const TypedHistory& history) {
    if (caps_lock) return true;
    if (shift_active) return true;
    if (auto_cap_enabled && !auto_shift_override && auto_shift(history)) return true;
    return false;
}


// Double-tap Space -> ". " state machine.
// Only EXPLICIT Space taps feed on_explicit_space(); programmatic spaces and any other key call reset().
class DoubleSpaceTracker {
public:
    int on_explicit_space(int64_t now_ms, int window_ms, bool enabled, const TypedHistory& history) {
        if (!enabled || window_ms <= 0) {
            reset();
            return 0;
        }
        const auto v = history.view();
        if (armed_ && (now_ms - last_space_ms_) >= 0 && (now_ms - last_space_ms_) <= window_ms) {
            if (pending_spaces_ == 1 && v.size() >= 2 &&
                v[v.size() - 1] == ' ' && is_word_tail(v[v.size() - 2])) {
                reset();
                return 1;
            }
            if (pending_spaces_ == 2 && v.size() >= 3 &&
                v[v.size() - 1] == ' ' && v[v.size() - 2] == ' ' && is_word_tail(v[v.size() - 3])) {
                reset();
                return 2;
            }
        }
        if (!v.empty() && is_word_tail(v.back())) {
            armed_ = true;
            pending_spaces_ = 1;
            last_space_ms_ = now_ms;
        } else if (v.size() >= 2 && v.back() == ' ' && is_word_tail(v[v.size() - 2])) {
            armed_ = true;
            pending_spaces_ = 2;
            last_space_ms_ = now_ms;
        } else {
            reset();
        }
        return 0;
    }

    void reset() {
        armed_ = false;
        pending_spaces_ = 0;
    }
    bool is_armed() const { return armed_; }

private:
    static bool is_word_tail(char c) {
        return c != ' ' && c != '.' && c != '!' && c != '?' && c != '\n' && c != '\t';
    }

    bool    armed_ = false;
    int     pending_spaces_ = 0;
    int64_t last_space_ms_ = 0;
};


// Replays a saved LastCommit undo: sends committed_len backspaces, then re-emits previous_text.
template <typename EmitFn>
inline void apply_commit_undo(LastCommit& commit, EmitFn&& emit_fn) {
    if (!commit.active) return;
    // emit_fn returns false to abort (queue dropped mid-composite); the
    // commit is cleared either way (enqueue-side drop already cleared it).
    bool ok = true;
    for (size_t i = 0; i < commit.committed_len && ok; ++i) {
        ok = emit_fn(KEY_BACKSPACE, false);
    }
    for (char ch : commit.previous_text) {
        if (!ok) break;
        uint16_t code = 0;
        bool shifted = false;
        if (ascii_to_key(ch, code, shifted) && code != 0) {
            ok = emit_fn(code, shifted);
        }
    }
    commit = {};
}

// Delivered history plus every queued command's history effect, in queue
// order. History-dependent transforms (auto-correct, double-space, prefix
// replacement, trailing-space checks) must read this snapshot while the
// retry queue is non-empty: the queued letters are already on their way to
// the field, so decisions made from delivered-only history corrupt text
// (e.g. correcting "te" + queued "h" would emit "tthe").
inline TypedHistory history_with_pending(const TypedHistory& base, const CmdRetryQueue& q) {
    TypedHistory h = base;
    for (size_t i = 0; i < q.size(); ++i) {
        const PendingCmd& p = q.at(i);
        if (p.history == PendingHistory::RecordKey)
            h.record_key(p.cmd.code, p.shifted, p.non_shift, p.ctrl);
        else if (p.history == PendingHistory::PopWord)
            h.pop_word();
    }
    return h;
}

} // namespace deckglide::osk

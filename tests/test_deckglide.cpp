// SPDX-License-Identifier: Apache-2.0
#include "../src/brightness.hpp"
#include "../src/double_tap.hpp"
#include "../src/pad_tracker.hpp"
#include "../src/osk/smart_bar.hpp"
#include "../src/osk/glide.hpp"
#include "../src/config.hpp"
#include "../src/osk_ipc.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <unistd.h>
#include <string>

namespace {

int g_failed = 0;
int g_passed = 0;

void check(bool cond, const std::string& name) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << name << "\n";
    }
}

void test_bug1_stationary_noise_no_haptics() {
    using Clock = deckglide::PadTracker::Clock;
    deckglide::PadTracker pad;
    const auto t0 = Clock::now();

    std::mt19937 rng(42);
    // Realistic capacitive sensor noise (~18 raw units std dev)
    std::normal_distribution<double> noise(0.0, 18.0);

    // 1. Stationary at pad edge saturating at +32767 / -32768 for 10s (2500 frames @ 250 Hz)
    int move_pulses = 0;
    int click_toggles = 0;
    bool prev_click = false;
    for (int f = 0; f < 2500; ++f) {
        const auto now = t0 + std::chrono::milliseconds(f * 4);
        int32_t rx = static_cast<int32_t>(std::lround(32767.0 + noise(rng)));
        int32_t ry = static_cast<int32_t>(std::lround(-32768.0 + noise(rng)));
        int16_t raw_x = static_cast<int16_t>(std::clamp(rx, -32768, 32767));
        int16_t raw_y = static_cast<int16_t>(std::clamp(ry, -32768, 32767));

        // Force hovering just below threshold with occasional 1-2 frame noise spikes above 0.06
        uint16_t raw_force = (f % 17 == 0) ? 2050 : 1850; // 2050/32767 = 0.0625 > 0.06, 1-frame spike
        bool clicked = pad.update_press(false, true, raw_force, 0.06, now);
        if (clicked != prev_click) ++click_toggles;
        prev_click = clicked;

        pad.update_linear(true, raw_x, raw_y, 1.0, 0.05, 0.08);
        double speed = std::hypot(pad.dx, pad.dy);
        if (pad.update_move_haptic(true, speed, 36.0, now)) {
            ++move_pulses;
        }
    }
    check(move_pulses == 0, "Bug1: stationary edge noise (10s @ 250Hz) emits ZERO movement pulses");
    check(click_toggles == 0, "Bug1: hovering force with 1-frame spikes emits ZERO click toggles");
}

void test_bug1_int16_min_clamp() {
    deckglide::PadTracker pad;
    pad.update_linear(true, -32768, -32768, 1.0, 0.05, 0.08);
    const double sx_min = pad.prev_sx;
    const double sy_min = pad.prev_sy;
    pad.update_linear(true, -32767, -32767, 1.0, 0.05, 0.08);
    // -32768 and -32767 both clamp to -1.0 -> zero delta
    check(std::abs(pad.prev_sx - sx_min) < 1e-9, "Bug1: int16_t min -32768 clamps identically to -32767 (X)");
    check(std::abs(pad.prev_sy - sy_min) < 1e-9, "Bug1: int16_t min -32768 clamps identically to -32767 (Y)");
}

void test_bug1_slow_drag_emits_pulses_and_rate_limits() {
    using Clock = deckglide::PadTracker::Clock;
    deckglide::PadTracker pad;
    const auto t0 = Clock::now();

    int pulses = 0;
    int64_t last_pulse_ms = -1000;
    bool rate_limit_ok = true;

    // Slow steady drag: 80 raw units/frame (~0.625 scaled units/frame) for 2s (500 frames)
    for (int f = 0; f < 500; ++f) {
        const auto now = t0 + std::chrono::milliseconds(f * 4);
        int16_t raw_x = static_cast<int16_t>(std::clamp(-20000 + f * 80, -32767, 32767));
        pad.update_linear(true, raw_x, 0, 1.0, 0.05, 0.08);
        double speed = std::hypot(pad.dx, pad.dy);
        if (pad.update_move_haptic(true, speed, 36.0, now)) {
            int64_t ms = f * 4;
            if (ms - last_pulse_ms < 40) rate_limit_ok = false;
            last_pulse_ms = ms;
            ++pulses;
        }
    }
    check(pulses >= 5, "Bug1: real slow drag emits movement haptic pulses");
    check(rate_limit_ok, "Bug1: movement haptic pulses respect >= 40ms rate limit");

    // Fast drag: verify >= 40ms rate limit holds even at high speed
    pad.reset();
    last_pulse_ms = -1000;
    int fast_pulses = 0;
    for (int f = 0; f < 100; ++f) {
        const auto now = t0 + std::chrono::milliseconds(f * 4);
        // Ping-pong large fast sweeps
        int16_t raw_x = static_cast<int16_t>((f % 2 == 0) ? -10000 : 10000);
        pad.update_linear(true, raw_x, 0, 1.0, 0.05, 0.08);
        double speed = std::hypot(pad.dx, pad.dy);
        if (pad.update_move_haptic(true, speed, 36.0, now)) {
            int64_t ms = f * 4;
            if (ms - last_pulse_ms < 40) rate_limit_ok = false;
            last_pulse_ms = ms;
            ++fast_pulses;
        }
    }
    check(fast_pulses > 0 && rate_limit_ok, "Bug1: fast drag respects >= 40ms rate limit");
}

void test_bug1_click_stability_and_hysteresis() {
    using Clock = deckglide::PadTracker::Clock;
    deckglide::PadTracker pad;
    const auto t0 = Clock::now();
    const double thresh = 0.06; // ~1966 raw

    // 2 frames above threshold -> should NOT trigger yet
    check(!pad.update_press(false, true, 2200, thresh, t0), "Bug1: press frame 1 does not trigger");
    check(!pad.update_press(false, true, 2200, thresh, t0 + std::chrono::milliseconds(4)), "Bug1: press frame 2 does not trigger");
    // 3rd consecutive frame -> triggers!
    check(pad.update_press(false, true, 2200, thresh, t0 + std::chrono::milliseconds(8)), "Bug1: press frame 3 triggers");

    // Drop to 0.55 * thresh (~1081): above 0.50 hysteresis -> must stay pressed
    for (int i = 0; i < 5; ++i) {
        check(pad.update_press(false, true, 1081, thresh, t0 + std::chrono::milliseconds(12 + i * 4)),
              "Bug1: stays pressed above 0.50 release hysteresis");
    }

    // Drop below 0.50 * thresh (~900): requires 3 frames to release
    check(pad.update_press(false, true, 900, thresh, t0 + std::chrono::milliseconds(40)), "Bug1: release frame 1 stays pressed");
    check(pad.update_press(false, true, 900, thresh, t0 + std::chrono::milliseconds(44)), "Bug1: release frame 2 stays pressed");
    check(!pad.update_press(false, true, 900, thresh, t0 + std::chrono::milliseconds(48)), "Bug1: release frame 3 releases");
}


void test_typed_history_and_smart_bar() {
    using namespace deckglide::osk;
    TypedHistory h;
    check(h.empty(), "TypedHistory: starts empty");
    h.record_key(KEY_H, true);
    h.record_key(KEY_I, false);
    check(h.view() == "Hi", "TypedHistory: records shifted and unshifted keys");
    h.record_key(KEY_BACKSPACE, false);
    check(h.view() == "H", "TypedHistory: backspace pops");
    // Overflow bound at 32 chars
    for (int i = 0; i < 40; ++i) h.push_char('a');
    check(h.size() == TypedHistory::kMaxChars, "TypedHistory: bounded to 32 chars");

    // SmartBar: empty history, no suggestions, no commits -> empty bar
    TypedHistory empty_h;
    LastCommit no_commit;
    auto empty_bar = compute_smart_bar(empty_h, {}, no_commit);
    check(empty_bar.empty(), "SmartBar: empty when no words or actions");

    // SmartBar: ranking order correction-undo > delete-word > undo-commit > language
    TypedHistory non_empty;
    non_empty.push_char('h');
    non_empty.push_char('i');
    LastCommit commit{true, 3, ""};
    CorrectionUndo corr{true, "teh", 4};
    auto items = compute_smart_bar(non_empty, {"hello", "help"}, commit, corr, "EN");
    check(items.size() == 6, "SmartBar: 2 WORD + 4 ACTION items");
    check(items[0].kind == BarKind::WORD && items[0].label == "hello", "SmartBar: word 0");
    check(items[1].kind == BarKind::WORD && items[1].label == "help", "SmartBar: word 1");
    check(items[2].kind == BarKind::ACTION && items[2].action == BarAction::KEEP_ORIGINAL && items[2].label == "keep teh",
          "SmartBar: rank 1 action is correction-undo");
    check(items[3].kind == BarKind::ACTION && items[3].action == BarAction::WORD_DELETE && items[3].label == "word",
          "SmartBar: rank 2 action is delete-word");
    check(items[4].kind == BarKind::ACTION && items[4].action == BarAction::UNDO_COMMIT && items[4].label == "undo",
          "SmartBar: rank 3 action is undo-commit");
    check(items[5].kind == BarKind::ACTION && items[5].action == BarAction::LANGUAGE && items[5].label == "EN",
          "SmartBar: rank 4 action is language");

    auto rects = compute_bar_rects(items, 1280);
    check(rects.size() == items.size(), "SmartBar: rect count matches item count");
    check(hit_bar_rects(rects, rects[2].x + 10.0, rects[2].y + 10.0) == 2, "SmartBar: hit_bar_rects hits action pill");
    check(hit_bar_rects(rects, 10.0, 200.0) == -1, "SmartBar: hit_bar_rects misses outside bar");

    // Split Mode SmartBar: WORD pills stay inside left_panel, ACTION pills inside right_panel,
    // nothing floats in the transparent center gap.
    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    compute_layout(1280, 360, true, lp, rp, gx, gy, gw, gh);
    auto split_rects = compute_bar_rects(items, 1280, true, lp.x, lp.w, rp.x, rp.w);
    check(split_rects.size() == items.size(), "SmartBar split: rect count matches item count");
    bool words_in_left = true, actions_in_right = true;
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& r = split_rects[i];
        if (items[i].kind == BarKind::WORD) {
            if (r.x < lp.x || r.x + r.w > lp.x + lp.w) words_in_left = false;
        } else {
            if (r.x < rp.x || r.x + r.w > rp.x + rp.w) actions_in_right = false;
        }
    }
    check(words_in_left, "SmartBar split: all WORD pills stay inside left panel");
    check(actions_in_right, "SmartBar split: all ACTION pills stay inside right panel");
}


void test_suggestion_accept_trailing_space_and_clear() {
    using namespace deckglide::osk;
    TypedHistory h;
    std::string emitted;
    auto emit = [&](uint16_t code, bool shifted) {
        h.record_key(code, shifted);
        if (code == KEY_BACKSPACE) {
            if (!emitted.empty()) emitted.pop_back();
        } else {
            char c = keycode_to_ascii(code, shifted);
            if (c) emitted.push_back(c);
        }
    };

    // Accept word -> word + exactly one space
    size_t n1 = emit_word_with_space("hello", false, false, h, emit);
    check(emitted == "hello ", "Suggestion accept: emits word + single space");
    check(n1 == 6, "Suggestion accept: emitted count is word.size() + 1");

    // Empty word after trailing space does not double-space
    size_t n2 = emit_word_with_space("", false, false, h, emit);
    check(emitted == "hello " && n2 == 0, "Suggestion accept: does not double-space if already ending with space");

    // Simulating accepting a suggestion and clearing the bar: second tap hits no WORD pill
    std::vector<std::string> suggestions = {"hello", "help"};
    size_t last_glide = n1;
    // Accept "help"
    for (size_t i = 0; i < last_glide; ++i) emit(KEY_BACKSPACE, false);
    emit_word_with_space(suggestions[1], false, false, h, emit);
    suggestions.clear();
    last_glide = 0;
    check(emitted == "help ", "Suggestion accept: replaces previous glide word cleanly with single space");
    auto bar_after = compute_smart_bar(h, suggestions, LastCommit{});
    bool has_word_pill = false;
    for (const auto& item : bar_after) {
        if (item.kind == BarKind::WORD) has_word_pill = true;
    }
    check(!has_word_pill, "Suggestion accept: clears WORD pills from SmartBar");
}


void test_auto_shift() {
    using namespace deckglide::osk;
    TypedHistory h;
    auto push_str = [&](const std::string& s) {
        h.clear();
        for (char c : s) h.push_char(c);
    };

    // Empty -> upper
    check(auto_shift(h), "AutoShift: empty history -> upper");

    // "hello " -> lower
    push_str("hello ");
    check(!auto_shift(h), "AutoShift: 'hello ' -> lower");

    // "hello. " -> upper
    push_str("hello. ");
    check(auto_shift(h), "AutoShift: 'hello. ' -> upper");

    // Backspace at sentence end: "hello. " -> "hello." (upper) -> "hello" (lower)
    h.pop();
    check(auto_shift(h), "AutoShift: 'hello.' after 1 backspace -> upper");
    h.pop();
    check(!auto_shift(h), "AutoShift: 'hello' after 2 backspaces -> lower");

    // Digits & mid-sentence punctuation -> lower
    push_str("123");
    check(!auto_shift(h), "AutoShift: '123' -> lower");
    push_str("hello, ");
    check(!auto_shift(h), "AutoShift: 'hello, ' -> lower");

    // Enter -> upper
    push_str("hello");
    h.record_key(KEY_ENTER, false);
    check(auto_shift(h), "AutoShift: after Enter -> upper");

    // Exclamation / question mark -> upper
    push_str("wow! ");
    check(auto_shift(h), "AutoShift: 'wow! ' -> upper");
    push_str("why? ");
    check(auto_shift(h), "AutoShift: 'why? ' -> upper");

    // Caps lock overrides; one-key override suppresses auto-shift
    push_str("hello ");
    check(is_effective_upper(false, true, true, false, h), "AutoShift: caps lock overrides lower");
    h.clear();
    check(!is_effective_upper(false, false, true, true, h), "AutoShift: one-key override suppresses auto-shift");
    check(is_effective_upper(false, false, true, false, h), "AutoShift: active when not overridden");
}


void test_double_space_period() {
    using namespace deckglide::osk;
    TypedHistory h;
    DoubleSpaceTracker ds;
    std::string out;
    auto emit_key = [&](uint16_t code, bool shifted) {
        h.record_key(code, shifted);
        if (code == KEY_BACKSPACE) { if (!out.empty()) out.pop_back(); }
        else { char c = keycode_to_ascii(code, shifted); if (c) out.push_back(c); }
    };
    auto tap_space = [&](int64_t ms) {
        if (int bs = ds.on_explicit_space(ms, 500, true, h); bs > 0) {
            for (int i = 0; i < bs; ++i) emit_key(KEY_BACKSPACE, false);
            emit_key(KEY_DOT, false);
            emit_key(KEY_SPACE, false);
        } else {
            emit_key(KEY_SPACE, false);
        }
    };

    // Fast double-space -> ". "
    for (char c : std::string("hello")) {
        uint16_t code = 0; bool sh = false; ascii_to_key(c, code, sh);
        ds.reset();
        emit_key(code, sh);
    }
    tap_space(1000);
    tap_space(1200);
    check(out == "hello. ", "DoubleSpace: fast double-tap emits '. '");

    // Slow double-space -> two spaces
    h.clear(); out.clear(); ds.reset();
    for (char c : std::string("hi")) {
        uint16_t code = 0; bool sh = false; ascii_to_key(c, code, sh);
        ds.reset();
        emit_key(code, sh);
    }
    tap_space(1000);
    tap_space(1600); // > 500ms
    check(out == "hi  ", "DoubleSpace: slow taps emit two spaces");

    // Interspersed key resets pending state
    h.clear(); out.clear(); ds.reset();
    emit_key(KEY_A, false);
    tap_space(1000);
    ds.reset();
    emit_key(KEY_B, false);
    tap_space(1100);
    check(out == "a b ", "DoubleSpace: interspersed key resets timer");

    // Programmatic space (reset) does NOT trigger on single explicit space,
    // but a fast explicit double-tap after glide/suggestion space converts to ". "
    h.clear(); out.clear(); ds.reset();
    emit_word_with_space("word", false, false, h, emit_key);
    ds.reset();
    tap_space(1100);
    check(out == "word  ", "DoubleSpace: programmatic space does not trigger on single explicit space");
    tap_space(1350);
    check(out == "word. ", "DoubleSpace: fast double-tap after glide/suggestion space emits '. '");
}


void test_auto_correct_and_keep() {
    using namespace deckglide::osk;
    GlideEngine eng;
    eng.load_words({"the", "hello", "world", "steam", "deck", "keyboard"});
    check(eng.contains("hello"), "AutoCorrect: dictionary contains 'hello'");
    check(!eng.contains("helo"), "AutoCorrect: dictionary does not contain 'helo'");
    check(eng.auto_correct("hello").empty(), "AutoCorrect: valid word is not altered");
    check(eng.auto_correct("teh") == "the", "AutoCorrect: transposition 'teh' -> 'the'");
    check(eng.auto_correct("helo") == "hello", "AutoCorrect: missing char 'helo' -> 'hello'");
    check(eng.auto_correct("wrold") == "world", "AutoCorrect: transposition 'wrold' -> 'world'");
    check(eng.auto_correct("zzzzzz").empty(), "AutoCorrect: distant nonsense is not altered");

    // Verify SmartBar surfaces 'keep teh' with highest action priority
    TypedHistory h;
    for (char c : std::string("the ")) h.push_char(c);
    CorrectionUndo cu{true, "teh", 4};
    auto items = compute_smart_bar(h, {}, LastCommit{}, cu);
    check(!items.empty() && items[0].action == BarAction::KEEP_ORIGINAL && items[0].label == "keep teh",
          "AutoCorrect: SmartBar surfaces 'keep teh' first");
}


void test_prefix_completion() {
    using namespace deckglide::osk;
    GlideEngine eng;
    eng.load_words({"the", "their", "there", "these", "them", "hello", "help", "helmet", "hero"});

    auto res = eng.prefix_complete("hel", 3);
    check(res.size() == 3, "Prefix: returns top 3 completions");
    check(res[0] == "hello" && res[1] == "help" && res[2] == "helmet",
          "Prefix: preserves frequency ordering");

    auto res_the = eng.prefix_complete("the", 3);
    check(res_the.size() == 3 && res_the[0] == "their" && res_the[1] == "there" && res_the[2] == "these",
          "Prefix: skips exact match and returns longer completions");

    check(eng.prefix_complete("h", 3).empty(), "Prefix: requires at least 2 characters");
    check(eng.prefix_complete("xyz", 3).empty(), "Prefix: returns empty when no match");
}


void test_undo_commit_pill() {
    using namespace deckglide::osk;
    TypedHistory h;
    std::string text;
    auto emit = [&](uint16_t code, bool shifted) {
        h.record_key(code, shifted);
        if (code == KEY_BACKSPACE) { if (!text.empty()) text.pop_back(); }
        else { char c = keycode_to_ascii(code, shifted); if (c) text.push_back(c); }
    };

    // Simulate prefix "Hel" accepted as "Hello "
    for (char c : std::string("Hel")) {
        uint16_t code = 0; bool sh = false; ascii_to_key(c, code, sh);
        emit(code, sh);
    }
    for (int i = 0; i < 3; ++i) emit(KEY_BACKSPACE, false);
    size_t n = emit_word_with_space("hello", true, false, h, emit);
    LastCommit commit{true, n, "Hel"};
    check(text == "Hello ", "Undo: text after prefix accept is 'Hello '");

    // Tap undo -> restores "Hel"
    apply_commit_undo(commit, emit);
    check(text == "Hel", "Undo: tapping undo restores previous text 'Hel'");
    check(!commit.active, "Undo: clears active flag after restoring");
}


void test_word_delete_and_config() {
    using namespace deckglide::osk;
    // WORD_DELETE pill appears only when history is non-empty
    TypedHistory h;
    auto empty_items = compute_smart_bar(h, {}, LastCommit{});
    check(empty_items.empty(), "WordDelete: hidden when history is empty");

    for (char c : std::string("hello world ")) h.push_char(c);
    auto items = compute_smart_bar(h, {}, LastCommit{});
    check(items.size() == 1 && items[0].action == BarAction::WORD_DELETE && items[0].label == "word",
          "WordDelete: shown when history is non-empty");
    h.pop_word();
    check(h.view() == "hello ", "WordDelete: pop_word trims trailing spaces and last word");

    // Verify IPC enum value exists
    deckglide::OskCommand cmd{};
    cmd.type = deckglide::OskCmdType::WORD_DELETE;
    check(cmd.type == deckglide::OskCmdType::WORD_DELETE, "WordDelete: IPC command type present");

    // Config round-trip & clamping
    const std::filesystem::path tmp_cfg =
        "/tmp/deckglide_test_config_" + std::to_string(::getpid()) + ".ini";
    std::filesystem::remove(tmp_cfg);
    deckglide::write_default_config(tmp_cfg);
    auto def_cfg = deckglide::load_config(tmp_cfg);
    check(def_cfg.osk_auto_capitalize == true, "Config: default osk_auto_capitalize is true");
    check(def_cfg.double_space_period == true, "Config: default double_space_period is true");
    check(def_cfg.double_space_ms == 500, "Config: default double_space_ms is 500");
    check(def_cfg.auto_correct == true, "Config: default auto_correct is true");
    check(def_cfg.bind.l3.kind == deckglide::ActionBinding::Kind::NONE, "Stock: l3 default none");
    check(def_cfg.bind.r3.kind == deckglide::ActionBinding::Kind::KEY && def_cfg.bind.r3.code == BTN_LEFT, "Stock: r3 default BTN_LEFT");
    check(def_cfg.bind.l4.kind == deckglide::ActionBinding::Kind::KEY && def_cfg.bind.l4.code == KEY_LEFTSHIFT, "Stock: l4 default KEY_LEFTSHIFT");
    check(def_cfg.bind.r4.kind == deckglide::ActionBinding::Kind::KEY && def_cfg.bind.r4.code == KEY_PAGEUP, "Stock: r4 default KEY_PAGEUP");
    check(def_cfg.bind.l5.kind == deckglide::ActionBinding::Kind::KEY && def_cfg.bind.l5.code == KEY_LEFTMETA, "Stock: l5 default KEY_LEFTMETA");
    check(def_cfg.bind.r5.kind == deckglide::ActionBinding::Kind::KEY && def_cfg.bind.r5.code == KEY_PAGEDOWN, "Stock: r5 default KEY_PAGEDOWN");
    check(def_cfg.brightness_remember == true, "Config: default brightness_remember is true");
    check(def_cfg.desktop_double_tap == true, "Config: default desktop_double_tap is true");
    check(def_cfg.desktop_double_tap_ms == 300, "Config: default desktop_double_tap_ms is 300");

    {
        std::ofstream out(tmp_cfg);
        out << "[General]\n"
            << "osk_auto_capitalize = false\n"
            << "double_space_period = false\n"
            << "double_space_ms = 5000\n"
            << "auto_correct = false\n";
    }
    auto custom_cfg = deckglide::load_config(tmp_cfg);
    check(!custom_cfg.osk_auto_capitalize, "Config: parses osk_auto_capitalize=false");
    check(!custom_cfg.double_space_period, "Config: parses double_space_period=false");
    check(custom_cfg.double_space_ms == 1000, "Config: clamps double_space_ms to [100, 1000]");
    check(!custom_cfg.auto_correct, "Config: parses auto_correct=false");
    {
        std::ofstream out(tmp_cfg);
        out << "[General]\n"
            << "brightness_remember = false\n"
            << "desktop_double_tap = false\n"
            << "desktop_double_tap_ms = 9999\n";
    }
    auto custom2 = deckglide::load_config(tmp_cfg);
    check(!custom2.brightness_remember, "Config: parses brightness_remember=false");
    check(!custom2.desktop_double_tap, "Config: parses desktop_double_tap=false");
    check(custom2.desktop_double_tap_ms == 600, "Config: clamps desktop_double_tap_ms to 600");
    {
        std::ofstream out(tmp_cfg);
        out << "[General]\ndesktop_double_tap_ms = 10\n";
    }
    check(deckglide::load_config(tmp_cfg).desktop_double_tap_ms == 150,
          "Config: clamps desktop_double_tap_ms to 150");
    std::filesystem::remove(tmp_cfg);
}

void test_regression_fixes() {
    using namespace deckglide::osk;

    // 1. TypedHistory::pop_word() handles trailing '\n' and '\t' without stalling
    {
        TypedHistory h;
        for (char c : std::string("hello world\n")) h.push_char(c);
        h.pop_word();
        check(h.view() == "hello ", "Regression: pop_word consumes trailing newline and last word");

        TypedHistory h2;
        for (char c : std::string("foo\tbar\t\t")) h2.push_char(c);
        h2.pop_word();
        check(h2.view() == "foo\t", "Regression: pop_word consumes trailing tabs and last word");
    }

    // 2. Case-insensitive parse_bool via load_config()
    {
        const std::filesystem::path tmp_cfg =
            "/tmp/deckglide_test_case_bool_" + std::to_string(::getpid()) + ".ini";
        std::filesystem::remove(tmp_cfg);
        {
            std::ofstream out(tmp_cfg);
            out << "[General]\n"
                << "auto_pause_steam = FALSE\n"
                << "osk_exclusive_zone = No\n"
                << "auto_correct = Off\n"
                << "osk_split = True\n";
        }
        auto cfg = deckglide::load_config(tmp_cfg);
        check(!cfg.auto_pause_steam, "Regression: parse_bool handles 'FALSE'");
        check(!cfg.osk_exclusive_zone, "Regression: parse_bool handles 'No'");
        check(!cfg.auto_correct, "Regression: parse_bool handles 'Off'");
        check(cfg.osk_split, "Regression: parse_bool handles 'True'");
        std::filesystem::remove(tmp_cfg);

        // Unreadable / non-directory parent path must not throw filesystem_error
        auto bad_cfg = deckglide::load_config("/dev/null/deckglide/config.ini");
        check(bad_cfg.double_space_ms == 500, "Regression: load_config handles ENOTDIR without throwing");
    }

    // 3. Real Unix SEQPACKET OskServer + OskClient connection & 30-command burst delivery
    {
        const char* prev_xdg = std::getenv("XDG_RUNTIME_DIR");
        const std::string saved_xdg = prev_xdg ? prev_xdg : "";
        const std::filesystem::path ipc_dir =
            "/tmp/deckglide_test_ipc_" + std::to_string(::getpid());
        std::error_code ec;
        std::filesystem::create_directories(ipc_dir, ec);
        ::setenv("XDG_RUNTIME_DIR", ipc_dir.c_str(), 1);

        deckglide::OskServer server;
        deckglide::OskClient client;
        check(server.start(), "Regression: OskServer starts on temp XDG_RUNTIME_DIR");
        check(client.connect_daemon(), "Regression: OskClient connects to OskServer");
        check(server.poll_accept(), "Regression: OskServer accepts OskClient");
        check(server.client_fd() >= 0, "Regression: OskServer exposes valid client_fd()");

        bool all_sent = true;
        for (int i = 0; i < 30; ++i) {
            deckglide::OskCommand cmd{};
            if (i == 15) {
                cmd.type = deckglide::OskCmdType::WORD_DELETE;
                cmd.code = 0;
            } else {
                cmd.type = deckglide::OskCmdType::KEY_TAP;
                cmd.code = static_cast<uint16_t>(KEY_A + (i % 26));
                cmd.flags = (i % 2 == 0) ? 1u : 0u;
            }
            if (!client.send_cmd(cmd)) all_sent = false;
        }
        check(all_sent, "Regression: OskClient sends 30-command burst without error");

        int received = 0;
        bool saw_word_delete = false;
        bool order_ok = true;
        deckglide::OskCommand rx{};
        while (server.recv_cmd(rx)) {
            if (received == 15) {
                if (rx.type == deckglide::OskCmdType::WORD_DELETE) saw_word_delete = true;
                else order_ok = false;
            } else {
                if (rx.type != deckglide::OskCmdType::KEY_TAP ||
                    rx.code != static_cast<uint16_t>(KEY_A + (received % 26))) {
                    order_ok = false;
                }
            }
            ++received;
        }
        check(received == 30, "Regression: OskServer receives all 30 burst commands with zero drops");
        check(saw_word_delete && order_ok, "Regression: burst commands preserve order and WORD_DELETE");

        client.disconnect();
        server.close_all();
        if (prev_xdg) {
            ::setenv("XDG_RUNTIME_DIR", saved_xdg.c_str(), 1);
        } else {
            ::unsetenv("XDG_RUNTIME_DIR");
        }
        std::filesystem::remove_all(ipc_dir, ec);
    }
}

void test_brightness_tracker() {
    const std::filesystem::path root =
        "/tmp/deckglide_test_bright_" + std::to_string(::getpid());
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    const auto dev = root / "sys" / "amdgpu_bl0";
    const auto state = root / "state" / "deckglide" / "brightness";
    std::filesystem::create_directories(dev, ec);
    auto write_file = [](const std::filesystem::path& p, const std::string& v) {
        std::ofstream o(p); o << v;
    };
    auto read_file = [](const std::filesystem::path& p) {
        std::ifstream i(p); std::string s; std::getline(i, s); return s;
    };
    write_file(dev / "brightness", "300000\n");
    write_file(dev / "max_brightness", "600000\n");

    deckglide::BacklightTracker t(root / "sys", state);
    check(t.device_name() == "amdgpu_bl0", "Brightness: discovers amdgpu_bl0");
    check(t.poll_and_save(), "Brightness: save-on-change persists");
    check(read_file(state) == "300000 600000", "Brightness: state format 'raw max'");
    check(!t.poll_and_save(), "Brightness: no rewrite when unchanged");

    write_file(dev / "brightness", "120000\n");
    check(t.poll_and_save(), "Brightness: saves changed value");
    check(read_file(state) == "120000 600000", "Brightness: updated state saved");

    // Restore with proportional scaling on max mismatch: 50% of new max.
    write_file(state, "300000 600000\n");
    write_file(dev / "max_brightness", "300000\n");
    write_file(dev / "brightness", "99999\n");
    deckglide::BacklightTracker t2(root / "sys", state);
    auto info = t2.restore();
    check(info && info->raw == 150000 && info->percent == 50, "Brightness: restore scales on max mismatch");
    check(read_file(dev / "brightness") == "150000", "Brightness: restore writes scaled value");

    // Saved 0 clamps to >=1% of current max (never black-screen).
    write_file(state, "0 600000\n");
    write_file(dev / "max_brightness", "600000\n");
    deckglide::BacklightTracker t3(root / "sys", state);
    auto info3 = t3.restore();
    check(info3 && info3->raw == 6000 && info3->percent == 1, "Brightness: restore clamps saved 0 to 1%");
    check(read_file(dev / "brightness") == "6000", "Brightness: 1% clamp value written to sysfs");

    // Saved raw above current max clamps to max.
    write_file(state, "900000 600000\n");
    write_file(dev / "brightness", "100000\n");
    deckglide::BacklightTracker t3b(root / "sys", state);
    auto info3b = t3b.restore();
    check(info3b && info3b->raw == 600000 && info3b->percent == 100, "Brightness: saved raw > max clamps to max");

    // Corrupt state variants are all rejected by load_saved.
    for (const char* bad : {"300000 garbage\n", "-5 600000\n", "300000 0\n", "300000\n"}) {
        write_file(state, bad);
        deckglide::BacklightTracker tb(root / "sys", state);
        check(!tb.load_saved(), "Brightness: corrupt state variant rejected");
    }

    // Corrupt / missing state: adopt current, no hardware write.
    write_file(state, "garbage\n");
    write_file(dev / "brightness", "200000\n");
    deckglide::BacklightTracker t4(root / "sys", state);
    check(!t4.restore() && read_file(dev / "brightness") == "200000",
          "Brightness: corrupt state = no restore write");
    check(t4.poll_and_save() && read_file(state) == "200000 600000",
          "Brightness: corrupt state adopts current on poll");
    std::filesystem::remove(state, ec);
    deckglide::BacklightTracker t5(root / "sys", state);
    check(!t5.restore() && read_file(dev / "brightness") == "200000",
          "Brightness: missing state = no restore write");

    // A zero-max amdgpu_bl0 must not shadow a working fallback device.
    const auto dev2 = root / "sys2" / "amdgpu_bl0";
    const auto dev3 = root / "sys2" / "zzz_bl";
    std::filesystem::create_directories(dev2, ec);
    std::filesystem::create_directories(dev3, ec);
    write_file(dev2 / "brightness", "0\n");
    write_file(dev2 / "max_brightness", "0\n");
    write_file(dev3 / "brightness", "500\n");
    write_file(dev3 / "max_brightness", "1000\n");
    deckglide::BacklightTracker t6(root / "sys2", state);
    check(t6.device_name() == "zzz_bl", "Brightness: zero-max preferred device falls back");

    // Default state path honours XDG_STATE_HOME.
    {
        const char* prev = std::getenv("XDG_STATE_HOME");
        const std::string saved_env = prev ? prev : "";
        ::setenv("XDG_STATE_HOME", (root / "xdgstate").c_str(), 1);
        deckglide::BacklightTracker t7(root / "sys");
        check(t7.state_path() == root / "xdgstate" / "deckglide" / "brightness",
              "Brightness: default state path uses XDG_STATE_HOME");
        if (prev) ::setenv("XDG_STATE_HOME", saved_env.c_str(), 1);
        else ::unsetenv("XDG_STATE_HOME");
    }
    // Cold-boot regression: panel starts at firmware default (192000) != saved (138001).
    // That must NOT count as user-won; restore must proceed and write the saved value.
    {
        check(!deckglide::brightness_user_won(192000, 192000),
              "BrightnessGate: cold-boot initial==current (firmware default) is not user-won");
        check(deckglide::brightness_user_won(138001, 150000),
              "BrightnessGate: change from startup baseline is user-won");
        check(!deckglide::brightness_user_won(138001, 138001),
              "BrightnessGate: unchanged from baseline is not user-won");
        check(!deckglide::brightness_user_won(std::nullopt, 150000),
              "BrightnessGate: unknown baseline is not user-won");
        write_file(dev / "max_brightness", "600000\n");
        write_file(state, "138001 600000\n");       // saved 23% from previous session
        write_file(dev / "brightness", "192000\n"); // cold boot: firmware default 32%
        deckglide::BacklightTracker tc(root / "sys", state);
        auto init_cur = tc.read_current();
        check(!deckglide::brightness_user_won(init_cur, tc.read_current()),
              "BrightnessGate: cold-boot sequence does not trigger user-won");
        auto infoc = tc.restore();
        check(infoc && infoc->raw == 138001 && read_file(dev / "brightness") == "138001",
              "BrightnessGate: cold-boot restore writes saved 23% over firmware default");
    }

    // User-won during startup grace / Steam pause: polling captures the change, so a
    // later restore writes the new value instead of clobbering it with the old saved one.
    {
        write_file(dev / "max_brightness", "600000\n");
        write_file(state, "300000 600000\n");       // value saved at previous shutdown
        write_file(dev / "brightness", "300000\n"); // boots at saved value
        deckglide::BacklightTracker tg(root / "sys", state);
        write_file(dev / "brightness", "200000\n"); // user changes it during grace (or in Gaming Mode)
        check(tg.poll_and_save(), "BrightnessGate: change during grace/pause is saved");
        check(read_file(state) == "200000 600000", "BrightnessGate: saved value follows the change");
        auto infog = tg.restore();
        check(infog && infog->raw == 200000 && read_file(dev / "brightness") == "200000",
              "BrightnessGate: restore after user-won change does not clobber user value");
    }
    std::filesystem::remove_all(root, ec);
}

void test_double_tap_detector() {
    auto tap = [](deckglide::DoubleTapDetector& d, int64_t down, int64_t up, bool clean, int64_t win = 300) {
        d.update(true, clean, down, win);
        d.update(true, clean, (down + up) / 2, win);
        return d.update(false, clean, up, win);
    };
    {   // clean double-tap fires on second release
        deckglide::DoubleTapDetector d;
        check(!tap(d, 0, 100, true), "DoubleTap: first clean tap arms only");
        check(tap(d, 200, 300, true), "DoubleTap: second clean tap fires");
    }
    {   // dirty second tap neither fires; dirty first does not arm
        deckglide::DoubleTapDetector d;
        tap(d, 0, 100, true);
        check(!tap(d, 200, 300, false), "DoubleTap: dirty tap does not fire");
        deckglide::DoubleTapDetector d2;
        tap(d2, 0, 100, false);
        check(!tap(d2, 200, 300, true), "DoubleTap: dirty tap does not arm");
    }
    {   // becoming dirty mid-hold spoils the tap
        deckglide::DoubleTapDetector d;
        d.update(true, true, 0, 300);
        d.update(true, false, 50, 300);
        check(!d.update(false, true, 100, 300), "DoubleTap: mid-hold dirty does not arm");
        check(!tap(d, 200, 300, true), "DoubleTap: tap after spoiled tap only arms");
    }
    {   // long hold doesn't arm
        deckglide::DoubleTapDetector d;
        check(!tap(d, 0, 500, true), "DoubleTap: long hold does not arm");
        check(!tap(d, 600, 700, true), "DoubleTap: tap after long hold only arms");
        check(tap(d, 800, 900, true), "DoubleTap: pair after long hold fires");
    }
    {   // window expiry, then re-arm
        deckglide::DoubleTapDetector d;
        tap(d, 0, 50, true);
        check(!tap(d, 1000, 1050, true), "DoubleTap: expired window does not fire");
        check(tap(d, 1200, 1250, true), "DoubleTap: re-armed tap fires");
    }
    {   // triple/quad rapid taps: exactly two fires, no double-fire
        deckglide::DoubleTapDetector d;
        int fires = 0;
        int64_t t = 0;
        for (int i = 0; i < 4; ++i) {
            if (tap(d, t, t + 50, true)) ++fires;
            t += 150;
        }
        check(fires == 2, "DoubleTap: rapid x4 taps = two switches");
    }
    {   // L/R independence + reset
        deckglide::DoubleTapDetector l, r;
        tap(l, 0, 50, true);
        tap(r, 0, 50, true);
        check(tap(l, 100, 150, true), "DoubleTap: L fires independently");
        check(tap(r, 100, 150, true), "DoubleTap: R fires independently");
        l.reset();
        check(!tap(l, 200, 250, true), "DoubleTap: reset clears armed state");
    }
    {   // dirty second tap disarms the first (third tap only re-arms)
        deckglide::DoubleTapDetector d;
        check(!tap(d, 0, 50, true), "DoubleTapDisarm: first clean arms");
        check(!tap(d, 100, 150, false), "DoubleTapDisarm: dirty tap no fire");
        check(!tap(d, 200, 250, true), "DoubleTapDisarm: dirty tap cleared the arm");
        check(tap(d, 300, 350, true), "DoubleTapDisarm: fresh pair fires");
    }
    {   // contamination on the release frame spoils the tap
        deckglide::DoubleTapDetector d;
        tap(d, 0, 50, true);
        d.update(true, true, 100, 300);
        check(!d.update(false, false, 150, 300), "DoubleTap: dirty release frame does not fire");
    }
    {   // boundaries: tap duration == window arms; release gap == window fires, 301 does not
        deckglide::DoubleTapDetector d;
        check(!tap(d, 0, 300, true, 300), "DoubleTapBoundary: dur==window arms only");
        check(tap(d, 350, 400, true, 300), "DoubleTapBoundary: second tap fires");
        deckglide::DoubleTapDetector d2;
        tap(d2, 0, 100, true, 300);
        check(tap(d2, 200, 400, true, 300), "DoubleTapBoundary: gap==window fires");
        deckglide::DoubleTapDetector d3;
        tap(d3, 0, 50, true, 300);
        check(!tap(d3, 300, 351, true, 300), "DoubleTapBoundary: gap==301 does not fire");
    }
    {   // reset while physically held must not synthesise a phantom tap
        deckglide::DoubleTapDetector d;
        d.update(true, true, 0, 300);
        d.update(true, true, 50, 300);
        d.reset();
        check(!d.update(false, true, 100, 300), "DoubleTapPhantom: release after reset no arm");
        check(!tap(d, 200, 250, true), "DoubleTapPhantom: first real tap only arms");
        check(tap(d, 300, 350, true), "DoubleTapPhantom: second real tap fires");
    }
}

void test_hold_both_detector() {
    constexpr int64_t kHold = 800;
    {   // fires at >=800ms clean hold, not at 799ms
        deckglide::HoldBothDetector d;
        check(!d.update(true, true, true, 0, kHold), "HoldBoth: press frame does not fire");
        check(!d.update(true, true, true, 799, kHold), "HoldBoth: 799ms does not fire");
        check(d.active(), "HoldBoth: active while clean hold pending");
        check(d.update(true, true, true, 800, kHold), "HoldBoth: fires at 800ms clean hold");
        check(!d.active(), "HoldBoth: inactive after firing (latched)");
    }
    {   // one bumper alone never fires
        deckglide::HoldBothDetector d;
        check(!d.update(true, false, true, 0, kHold), "HoldBoth: L1 alone no fire (start)");
        check(!d.update(true, false, true, 2000, kHold), "HoldBoth: L1 alone no fire (2s)");
        check(!d.update(false, true, true, 3000, kHold), "HoldBoth: R1 alone no fire");
    }
    {   // other input mid-hold cancels until both released
        deckglide::HoldBothDetector d;
        d.update(true, true, true, 0, kHold);
        d.update(true, true, false, 400, kHold);
        check(!d.active(), "HoldBoth: inactive once dirtied");
        check(!d.update(true, true, true, 900, kHold), "HoldBoth: cancelled hold stays cancelled");
        check(!d.update(true, true, true, 2000, kHold), "HoldBoth: still cancelled at 2s");
        d.update(true, false, true, 2100, kHold); // release one bumper
        d.update(true, true, true, 2200, kHold);  // fresh both-hold
        check(d.update(true, true, true, 3000, kHold), "HoldBoth: fresh hold after cancel fires");
    }
    {   // latch: holding 2s fires exactly once
        deckglide::HoldBothDetector d;
        int fires = 0;
        for (int64_t t = 0; t <= 2000; t += 100)
            if (d.update(true, true, true, t, kHold)) ++fires;
        check(fires == 1, "HoldBoth: 2s hold fires exactly once");
    }
    {   // releasing either bumper before 800ms resets the timer
        deckglide::HoldBothDetector d;
        d.update(true, true, true, 0, kHold);
        d.update(true, false, true, 500, kHold);
        d.update(true, true, true, 600, kHold);
        check(!d.update(true, true, true, 1000, kHold), "HoldBoth: early release resets timer");
        check(d.update(true, true, true, 1400, kHold), "HoldBoth: refires after full fresh hold");
    }
    {   // dirty from the first frame never fires
        deckglide::HoldBothDetector d;
        d.update(true, true, false, 0, kHold);
        check(!d.update(true, true, true, 1000, kHold), "HoldBoth: dirty start never fires");
    }
    {   // quick simultaneous tap: no hold fire AND leaves double-taps unarmed
        deckglide::HoldBothDetector hold;
        deckglide::DoubleTapDetector dt_l, dt_r;
        auto frame = [&](bool l1, bool r1, bool other, int64_t t) {
            // mirror main.cpp context computation: other bumper is other input
            dt_l.update(l1, !other && !r1, t, 300);
            dt_r.update(r1, !other && !l1, t, 300);
            return hold.update(l1, r1, !other, t, kHold);
        };
        check(!frame(true, true, false, 0), "HoldBoth: quick tap press no fire");
        check(!frame(false, false, false, 100), "HoldBoth: quick tap release no fire");
        // a following single clean tap must only arm, not fire (proves unarmed before)
        bool fired_l = false, fired_r = false;
        fired_l = dt_l.update(true, true, 200, 300) || dt_l.update(false, true, 300, 300);
        fired_r = dt_r.update(true, true, 400, 300) || dt_r.update(false, true, 500, 300);
        check(!fired_l && !fired_r, "HoldBoth: simultaneous tap leaves double-taps unarmed");
    }
    {   // reset clears a pending hold
        deckglide::HoldBothDetector d;
        d.update(true, true, true, 0, kHold);
        d.reset();
        check(!d.update(true, true, true, 900, kHold), "HoldBoth: reset cancels pending hold");
        d.update(true, false, true, 1000, kHold); // release one bumper (clears latch)
        d.update(true, true, true, 1100, kHold);
        check(d.update(true, true, true, 1900, kHold), "HoldBoth: fresh hold after reset fires");
    }
}

void test_config_hardening() {
    const std::filesystem::path tmp_cfg =
        "/tmp/deckglide_test_cfghard_" + std::to_string(::getpid()) + ".ini";
    auto write = [&](const std::string& s) { std::ofstream o(tmp_cfg); o << s; };
    using K = deckglide::ActionBinding::Kind;

    // Trailing comment mentioning cmd:/osk_command must not poison a normal line.
    write("[Bindings]\na = KEY_ENTER # see cmd: docs and osk_command\nb = KEY_ESC # cmd: nope\n");
    auto c1 = deckglide::load_config(tmp_cfg);
    check(c1.bind.a.kind == K::KEY && c1.bind.a.code == KEY_ENTER,
          "CfgHard: trailing comment with cmd: stripped on normal key");
    check(c1.bind.b.kind == K::KEY && c1.bind.b.code == KEY_ESC,
          "CfgHard: trailing comment stripped (b)");

    // cmd: value keeps '#' (shell comment is part of command), case-insensitive prefix.
    write("[Bindings]\nx = Cmd:echo hi # there\n");
    auto c2 = deckglide::load_config(tmp_cfg);
    check(c2.bind.x.kind == K::CMD && c2.bind.x.cmd == "echo hi # there",
          "CfgHard: Cmd: case-insensitive, # kept in cmd value");

    // Osk case variant + trailing comment stripped.
    write("[Bindings]\ny = Osk # toggle\n");
    auto c3 = deckglide::load_config(tmp_cfg);
    check(c3.bind.y.kind == K::OSK, "CfgHard: Osk case variant parses as OSK");

    // osk_command value keeps '#'.
    write("[General]\nosk_command = echo \"#x\"\n");
    auto c4 = deckglide::load_config(tmp_cfg);
    check(c4.osk_command.find("#x") != std::string::npos, "CfgHard: osk_command keeps # in value");

    // Unknown binding: retain previous on reload, struct default on first load.
    deckglide::Config prev_cfg;
    prev_cfg.bind.a = deckglide::parse_action("KEY_SPACE");
    write("[Bindings]\na = KEY_NOPE_NOT_A_KEY\n");
    auto c5 = deckglide::load_config(tmp_cfg, &prev_cfg);
    check(c5.bind.a.kind == K::KEY && c5.bind.a.code == KEY_SPACE,
          "CfgHard: invalid binding retains previous on hot-reload");
    auto c6 = deckglide::load_config(tmp_cfg);
    check(c6.bind.a.kind == K::KEY && c6.bind.a.code == KEY_ENTER,
          "CfgHard: invalid binding falls back to default on first load");

    // Invalid enums retain previous.
    deckglide::Config prev2;
    prev2.osk_backend = "plasma";
    prev2.lpad_scroll_mode = "linear";
    write("[General]\nosk_backend = bogus\nlpad_scroll_mode = sideways\n");
    auto c7 = deckglide::load_config(tmp_cfg, &prev2);
    check(c7.osk_backend == "plasma", "CfgHard: invalid osk_backend retains previous");
    check(c7.lpad_scroll_mode == "linear", "CfgHard: invalid lpad_scroll_mode retains previous");

    // Config version / migration: absent version loads as-is (no auto-edit).
    write("[Bindings]\nl3 = KEY_LEFTSHIFT\n");
    auto cv0 = deckglide::load_config(tmp_cfg);
    check(cv0.config_version == 0, "CfgVer: absent version reported as 0");
    check(cv0.bind.l3.code == KEY_LEFTSHIFT, "CfgVer: pre-stock value loaded as-is (never auto-edited)");
    write("[General]\nconfig_version = 2\n");
    check(deckglide::load_config(tmp_cfg).config_version == 2, "CfgVer: version 2 parsed");

    // Duplicate keys: later wins.
    write("[Bindings]\na = KEY_A\na = KEY_B\n");
    auto c8 = deckglide::load_config(tmp_cfg);
    check(c8.bind.a.code == KEY_B, "CfgHard: duplicate key, later value wins");

    std::filesystem::remove(tmp_cfg);
}

} // namespace

int main() {
    test_bug1_stationary_noise_no_haptics();
    test_bug1_int16_min_clamp();
    test_bug1_slow_drag_emits_pulses_and_rate_limits();
    test_bug1_click_stability_and_hysteresis();
    test_typed_history_and_smart_bar();
    test_suggestion_accept_trailing_space_and_clear();
    test_auto_shift();
    test_double_space_period();
    test_auto_correct_and_keep();
    test_prefix_completion();
    test_undo_commit_pill();
    test_word_delete_and_config();
    test_regression_fixes();
    test_brightness_tracker();
    test_double_tap_detector();
    test_hold_both_detector();
    test_config_hardening();

    std::cout << "Tests passed: " << g_passed << ", failed: " << g_failed << "\n";
    return g_failed == 0 ? 0 : 1;
}

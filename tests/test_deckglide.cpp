// SPDX-License-Identifier: Apache-2.0
#include "../src/pad_tracker.hpp"
#include "../src/osk/mod_state.hpp"
#include "../src/osk/pad_filter.hpp"
#include "../src/osk/repeat_curve.hpp"
#include "../src/osk/smart_bar.hpp"
#include "../src/osk/gamescope_x11.hpp"
#include "../src/osk/glide.hpp"
#include "../src/config.hpp"
#include "../src/osk_ipc.hpp"
#include "../src/uinput_device.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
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
    const std::filesystem::path tmp_cfg = "/tmp/deckglide_test_config.ini";
    std::filesystem::remove(tmp_cfg);
    deckglide::write_default_config(tmp_cfg);
    auto def_cfg = deckglide::load_config(tmp_cfg);
    check(def_cfg.osk_auto_capitalize == true, "Config: default osk_auto_capitalize is true");
    check(def_cfg.double_space_period == true, "Config: default double_space_period is true");
    check(def_cfg.double_space_ms == 500, "Config: default double_space_ms is 500");
    check(def_cfg.auto_correct == true, "Config: default auto_correct is true");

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
        const std::filesystem::path tmp_cfg = "/tmp/deckglide_test_case_bool.ini";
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

} // namespace


void test_pr1_mmap_dictionary_zero_anon() {
    using namespace deckglide::osk;
    const std::filesystem::path tmp_bin = "/tmp/deckglide_test_words_" + std::to_string(::getpid()) + ".bin";
    check(GlideEngine::compile_dictionary_file("data/words.txt", tmp_bin),
          "PR1: compile_dictionary_file builds words.bin from data/words.txt");

    GlideEngine eng;
    check(eng.mmap_dictionary_file(tmp_bin), "PR1: mmap_dictionary_file maps words.bin");
    check(eng.is_mmapped(), "PR1: GlideEngine reports is_mmapped() == true");
    check(eng.word_count() > 9000, "PR1: mapped dictionary contains >9000 valid words");
    check(eng.contains("keyboard") && eng.contains("steam") && !eng.contains("kyeboard"),
          "PR1: O(log N) binary search contains() works on mmapped arena");
    check(eng.auto_correct("kyeboard") == "keyboard",
          "PR1: bitmask-pruned auto_correct resolves 'kyeboard' -> 'keyboard'");
    auto prefs = eng.prefix_complete("stea", 3);
    check(!prefs.empty() && prefs[0] == "steam",
          "PR1: sorted-arena prefix_complete preserves top frequency rank");

    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    auto keys = compute_layout(1280, 360, false, lp, rp, gx, gy, gw, gh);
    eng.update_key_centers(keys);

    // Construct an exact synthetic swipe across h -> e -> l -> l -> o
    auto key_pt = [&](char c) -> Pt {
        for (const auto& kr : keys) {
            if (kr.def && kr.def->lower && kr.def->lower[0] == c && kr.def->lower[1] == '\0')
                return {kr.x + kr.w * 0.5, kr.y + kr.h * 0.5};
        }
        return {};
    };
    std::vector<Pt> hello_path = {key_pt('h'), key_pt('e'), key_pt('l'), key_pt('o')};
    auto m = eng.match(hello_path, 3);
    check(!m.empty() && m[0] == "hello", "PR1: bucket-pruned match() resolves 'hello' path");

    std::error_code ec;
    std::filesystem::remove(tmp_bin, ec);
}


void test_pr2_mod_latch_and_terminal_chords() {
    using namespace deckglide::osk;
    ModLatch m;
    check(!m.is_active(), "PR2: ModLatch starts OFF");

    m.on_keycap_tap(1000);
    check(m.mode == ModMode::ONE_SHOT && m.is_active(), "PR2: single keycap tap latches ONE_SHOT");
    m.on_key_emitted();
    check(!m.is_active(), "PR2: ONE_SHOT clears after one emitted key");

    m.on_keycap_tap(2000);
    m.on_keycap_tap(2200);
    check(m.is_locked(), "PR2: double tap <= 350ms enters LOCKED");
    m.on_key_emitted();
    m.on_key_emitted();
    check(m.is_locked(), "PR2: LOCKED persists across multiple emitted keys");
    m.on_keycap_tap(3000);
    check(!m.is_active(), "PR2: tapping LOCKED modifier clears to OFF");

    m.on_hw_press(4000);
    check(m.is_held(), "PR2: L1 press enters HELD");
    m.on_key_emitted();
    check(m.is_held(), "PR2: L1 HELD persists after key 1");
    m.on_key_emitted();
    m.on_key_emitted();
    check(m.is_held(), "PR2: L1 HELD persists after keys 2 & 3");
    m.on_hw_release(4500);
    check(!m.is_active(), "PR2: L1 release after chord drops cleanly to OFF");

    m.on_hw_press(5000);
    m.on_hw_release(5120);
    check(m.mode == ModMode::ONE_SHOT, "PR2: L1 quick tap with no chord latches ONE_SHOT");
    m.on_hw_press(5250);
    m.on_hw_release(5340);
    check(m.is_locked(), "PR2: L1 quick double-tap latches LOCKED (Caps Lock)");

    TypedHistory h;
    h.record_key(KEY_L, false, false);
    h.record_key(KEY_S, false, false);
    check(h.view() == "ls", "PR2: normal keys recorded");
    h.record_key(KEY_R, false, true);
    check(h.view() == "ls", "PR2: Ctrl+R does not append 'r' to TypedHistory");
    h.record_key(KEY_C, false, true);
    check(h.empty(), "PR2: Ctrl+C clears stale TypedHistory");

    auto idle_bar = compute_idle_macro_bar();
    check(idle_bar.size() == 6 && idle_bar[1].action == BarAction::MACRO_CTRL_C,
          "PR2: idle macro bar exposes 6 symmetric terminal quick-pills");
    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    compute_layout(1280, 360, true, lp, rp, gx, gy, gw, gh);
    auto split_idle = compute_bar_rects(idle_bar, 1280, true, lp.x, lp.w, rp.x, rp.w);
    check(split_idle.size() == 6 &&
          split_idle[0].x >= lp.x && (split_idle[2].x + split_idle[2].w) <= (lp.x + lp.w) &&
          split_idle[3].x >= rp.x && (split_idle[5].x + split_idle[5].w) <= (rp.x + rp.w),
          "PR2: Split Mode distributes idle terminal pills across left and right panels");
}


void test_pr3_pad_filter_voronoi_and_smartbar_reach() {
    using namespace deckglide::osk;
    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    auto keys = compute_layout(1280, 360, false, lp, rp, gx, gy, gw, gh);

    // 1. Both left and right trackpads comfortably reach center columns T/G/B and Y/H/N at overlap = 0.62
    auto find_letter = [&](char c) -> const KeyRect* {
        for (const auto& kr : keys) {
            if (kr.def && kr.def->lower && kr.def->lower[0] == c && kr.def->lower[1] == '\0') return &kr;
        }
        return nullptr;
    };
    const KeyRect* key_t = find_letter('t');
    const KeyRect* key_y = find_letter('y');
    const KeyRect* key_g = find_letter('g');
    const KeyRect* key_h = find_letter('h');
    check(key_t && key_y && key_g && key_h, "PR3: located center keys T, Y, G, H");

    PadHoverFilter lfilt, rfilt;
    double l_max_x = 0, l_cy = 0, r_min_x = 0, r_cy = 0;
    lfilt.update_raw(32767, 0);
    lfilt.project(true, false, 1.85, 0.62, 360, lp, rp, gx, gw, l_max_x, l_cy);
    rfilt.update_raw(-32767, 0);
    rfilt.project(false, false, 1.85, 0.62, 360, lp, rp, gx, gw, r_min_x, r_cy);

    check(l_max_x > (key_y->x + key_y->w * 0.5) && l_max_x > (key_h->x + key_h->w * 0.5),
          "PR3: left pad reaches past Y/H center column");
    check(r_min_x < (key_t->x + key_t->w * 0.5) && r_min_x < (key_g->x + key_g->w * 0.5),
          "PR3: right pad reaches past T/G center column");

    // 2. Top of trackpad reaches SmartBar pills (y ~ 8..36px)
    PadHoverFilter top_filt;
    double top_cx = 0, top_cy = 0;
    top_filt.update_raw(0, 32767);
    top_filt.project(true, false, 1.85, 0.62, 360, lp, rp, gx, gw, top_cx, top_cy);
    auto idle_rects = compute_bar_rects(compute_idle_macro_bar(), 1280);
    check(top_cy >= 8.0 && top_cy <= 36.0, "PR3: top of trackpad projects directly into SmartBar strip");
    check(resolve_key_hover(keys, top_cx, top_cy, -1, gy) == -1,
          "PR3: resolve_key_hover yields (-1) when cursor is inside SmartBar strip");

    // 3. Voronoi gap snapping + sticky hysteresis prevents chatter in 6px inter-key trench
    const double gap_mid_x = key_g->x + key_g->w + 3.0; // Dead center of 6px gap between G and H!
    const double gap_mid_y = key_g->y + key_g->h * 0.5;
    check(hit_test(keys, gap_mid_x, gap_mid_y) == -1, "PR3: legacy hit_test returns -1 in 6px trench");
    int snapped = resolve_key_hover(keys, gap_mid_x, gap_mid_y, -1, gy);
    check(snapped >= 0, "PR3: Voronoi resolve_key_hover snaps 6px trench to nearest key (never -1)");

    // Simulate 500 frames of Gaussian capacitive sensor noise right on the G/H border
    std::mt19937 rng(1337);
    std::normal_distribution<double> noise(0.0, 24.0);
    PadHoverFilter jitter_filt;
    int hover_key = -1;
    int flips = 0;
    for (int f = 0; f < 500; ++f) {
        int16_t rx = static_cast<int16_t>(std::clamp(std::lround(11500.0 + noise(rng)), -32767L, 32767L));
        int16_t ry = static_cast<int16_t>(std::clamp(std::lround(0.0 + noise(rng)), -32767L, 32767L));
        jitter_filt.update_raw(rx, ry);
        double cx = 0, cy = 0;
        jitter_filt.project(true, false, 1.85, 0.62, 360, lp, rp, gx, gw, cx, cy);
        int next_key = resolve_key_hover(keys, cx, cy, hover_key, gy);
        if (f > 0 && next_key != hover_key) ++flips;
        hover_key = next_key;
    }
    check(hover_key >= 0 && flips == 0,
          "PR3: 500 frames of capacitive border noise produce ZERO key-border chatter flips");
}


void test_pr4_compact_268px_ghost_and_autodock() {
    using namespace deckglide::osk;
    deckglide::Config def_cfg;
    check(def_cfg.osk_height == 268, "PR4: default osk_height is compact 268px (33.5% of 800p)");
    check(def_cfg.osk_opacity_mode == 0 && def_cfg.osk_auto_dock, "PR4: default opacity_mode=0 and auto_dock=true");

    // Verify 268px compact layout keeps >= 42px tall keycaps and zero overlap with SmartBar
    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    auto keys = compute_layout(1280, 268, false, lp, rp, gx, gy, gw, gh);
    auto bar = compute_bar_rects(compute_idle_macro_bar(), 1280, false, 0, 0, 0, 0, 268);
    check(!keys.empty() && keys[0].h >= 41.5, "PR4: 268px layout preserves >= 42px tall keycaps");
    check(!bar.empty() && (bar[0].y + bar[0].h) < gy,
          "PR4: compact SmartBar pills (5..29px) never overlap Row 0 keys (y >= 34px)");

    // Verify UinputDesktop virtual cursor auto-dock threshold
    deckglide::UinputDesktop udev;
    udev.set_estimated_cursor_y(320.0);
    check(!udev.should_auto_dock_top(false, 0), "PR4: cursor in top half docks OSK at bottom");
    udev.set_estimated_cursor_y(640.0);
    check(!udev.should_auto_dock_top(true, 0), "PR4: exclusive solid mode stays docked at bottom (KWin pushes window)");
    check(udev.should_auto_dock_top(false, 0), "PR4: non-exclusive overlay with low cursor auto-docks at top");
    check(udev.should_auto_dock_top(true, 2), "PR4: Ghost wireframe mode with low cursor auto-docks at top");
}


void test_pr5_backspace_curve_and_grip_ipc() {
    using namespace deckglide::osk;

    // 1. Verify OskBtnBit exposes L3..R5 & QUICK_ACCESS without bit collisions
    const uint32_t grips = deckglide::OSK_BTN_L3 | deckglide::OSK_BTN_R3 |
                           deckglide::OSK_BTN_L4 | deckglide::OSK_BTN_R4 |
                           deckglide::OSK_BTN_L5 | deckglide::OSK_BTN_R5 |
                           deckglide::OSK_BTN_QUICK_ACCESS;
    check(__builtin_popcount(grips) == 7, "PR5: all 7 grip/stick/QAC IPC bits are distinct");

    // 2. Verify seed_initial blocks immediate backspace when X was held to summon OSK
    BackspaceRepeater rep;
    rep.seed_initial(true, 1000);
    check(rep.update(true, 1050).emit == RepeatEmit::NONE, "PR5: wait_release blocks held X at summon");
    check(rep.update(true, 1500).emit == RepeatEmit::NONE, "PR5: wait_release holds until physical release");
    check(rep.update(false, 1520).emit == RepeatEmit::NONE, "PR5: release clears wait_release");

    // 3. Verify 3-stage repeat escalation: initial -> 72ms -> 36ms -> WORD_DELETE (95ms)
    auto s0 = rep.update(true, 2000);
    check(s0.emit == RepeatEmit::CHAR_DELETE && s0.haptic_us == 650, "PR5: initial press emits CHAR_DELETE (650us)");
    check(rep.update(true, 2310).emit == RepeatEmit::NONE, "PR5: silent before 320ms initial delay");
    auto s1 = rep.update(true, 2320);
    check(s1.emit == RepeatEmit::CHAR_DELETE && s1.haptic_us == 220, "PR5: stage 1 emits CHAR_DELETE (220us)");

    int64_t t = 2320;
    int stage2_seen = 0;
    int stage3_words = 0;
    for (int i = 0; i < 25; ++i) {
        t += 100; // Advance past next scheduled tick
        auto st = rep.update(true, t);
        if (st.emit == RepeatEmit::CHAR_DELETE && st.haptic_us == 130) ++stage2_seen;
        if (st.emit == RepeatEmit::WORD_DELETE) ++stage3_words;
    }
    check(stage2_seen == 14, "PR5: stage 2 emits 14 fast 36ms CHAR_DELETE ticks (steps 9..22)");
    check(stage3_words >= 3, "PR5: stage 3 escalates long holds (>22 steps) to WORD_DELETE");
}


void test_pr6_gamescope_xcb_loader_and_steam_mode() {
    using namespace deckglide::osk;

    // 1. Live dlopen probe of libxcb.so.1 & libxcb-shape.so.0 runtime symbols
    check(GamescopeX11Backend::probe_xcb_runtime(),
          "PR6: GamescopeX11Backend resolves libxcb.so.1 + libxcb-shape.so.0 via dlopen");

    // 2. Verify steam_mode & auto_pause_steam config compatibility
    const std::filesystem::path tmp_cfg = "/tmp/deckglide_test_steam_mode_" + std::to_string(::getpid()) + ".ini";
    {
        std::ofstream out(tmp_cfg);
        out << "[General]\nsteam_mode = osk_only\n";
    }
    auto c1 = deckglide::load_config(tmp_cfg);
    check(c1.steam_mode == "osk_only" && !c1.auto_pause_steam,
          "PR6: steam_mode=osk_only configures Gaming Mode OSK coexistence");

    {
        std::ofstream out(tmp_cfg);
        out << "[General]\nauto_pause_steam = false\n";
    }
    auto c2 = deckglide::load_config(tmp_cfg);
    check(c2.steam_mode == "ignore" && !c2.auto_pause_steam,
          "PR6: legacy auto_pause_steam=false maps cleanly to steam_mode=ignore");

    std::error_code ec;
    std::filesystem::remove(tmp_cfg, ec);
}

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
    test_pr1_mmap_dictionary_zero_anon();
    test_pr2_mod_latch_and_terminal_chords();
    test_pr3_pad_filter_voronoi_and_smartbar_reach();
    test_pr4_compact_268px_ghost_and_autodock();
    test_pr5_backspace_curve_and_grip_ipc();
    test_pr6_gamescope_xcb_loader_and_steam_mode();

    std::cout << "Tests passed: " << g_passed << ", failed: " << g_failed << "\n";
    return g_failed == 0 ? 0 : 1;
}

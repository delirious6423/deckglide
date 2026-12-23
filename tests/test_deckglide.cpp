// SPDX-License-Identifier: Apache-2.0
#include "../src/brightness.hpp"
#include "../src/steam_watch.hpp"
#include "../src/double_tap.hpp"
#include "../src/pad_tracker.hpp"
#include "../src/osk/cmd_queue.hpp"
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
#include <csignal>
#include <fcntl.h>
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

    // SmartBar: empty history, no suggestions, no commits -> only the persistent
    // WORD_DELETE pill (present for externally inserted text: dictation/paste)
    TypedHistory empty_h;
    LastCommit no_commit;
    auto empty_bar = compute_smart_bar(empty_h, {}, no_commit);
    check(empty_bar.size() == 1 && empty_bar[0].action == BarAction::WORD_DELETE && empty_bar[0].label == "del word",
          "SmartBar: persistent word-delete pill present even with empty history");

    // SmartBar: ranking order correction-undo > undo-commit > delete-word (trailing, pinned right)
    TypedHistory non_empty;
    non_empty.push_char('h');
    non_empty.push_char('i');
    LastCommit commit{true, 3, ""};
    CorrectionUndo corr{true, "teh", 4};
    auto items = compute_smart_bar(non_empty, {"hello", "help"}, commit, corr);
    check(items.size() == 5, "SmartBar: 2 WORD + 3 ACTION items (LANGUAGE pill removed)");
    check(items[0].kind == BarKind::WORD && items[0].label == "hello", "SmartBar: word 0");
    check(items[1].kind == BarKind::WORD && items[1].label == "help", "SmartBar: word 1");
    check(items[2].kind == BarKind::ACTION && items[2].action == BarAction::KEEP_ORIGINAL && items[2].label == "keep teh",
          "SmartBar: rank 1 action is correction-undo");
    check(items[3].kind == BarKind::ACTION && items[3].action == BarAction::UNDO_COMMIT && items[3].label == "undo",
          "SmartBar: rank 2 action is undo-commit");
    check(items[4].kind == BarKind::ACTION && items[4].action == BarAction::WORD_DELETE && items[4].label == "del word",
          "SmartBar: delete-word pill trails (pinned right, beside Backspace)");

    auto rects = compute_bar_rects(items, 1280);
    check(rects.size() == items.size(), "SmartBar: rect count matches item count");
    check(rects[4].x + rects[4].w >= 1280.0 - 15.0 && rects[4].x > rects[3].x + rects[3].w,
          "SmartBar: word-delete pill pinned to right edge, clear of the centered group");
    check(hit_bar_rects(rects, rects[2].x + 10.0, rects[2].y + 10.0) == 2, "SmartBar: hit_bar_rects hits action pill");
    check(rects[0].h >= 40.0, "SmartBar: pill height is a phone-sized touch target");
    check(hit_bar_rects(rects, rects[0].x + 10.0, rects[0].y + rects[0].h + 5.0) == 0,
          "SmartBar: tap just below pill still hits pill (gap tolerance)");
    check(hit_bar_rects(rects, 10.0, 200.0) == -1, "SmartBar: hit_bar_rects misses outside bar");
    {
        auto backfill = compute_smart_bar(TypedHistory{}, {"", "alpha", "beta", "gamma"}, LastCommit{});
        size_t words = 0;
        for (const auto& it : backfill) if (it.kind == BarKind::WORD) ++words;
        check(words == 3, "SmartBar: empty suggestion entries do not waste pill slots");
    }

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
    check(rects[0].y + rects[0].h + 6.0 < gy, "SmartBar: pill hit area ends above number row (grid_y)");

    // hit_test grid-edge tolerance: clamped cursor at exact right edge hits last key (PgDn on Full v5).
    {
        PanelRect lp2{}, rp2{};
        double gx2 = 0, gy2 = 0, gw2 = 0, gh2 = 0;
        auto lrects = compute_layout(1280, 360, false, lp2, rp2, gx2, gy2, gw2, gh2);
        const double ymid = lrects[0].y + lrects[0].h * 0.5;
        const int edge_idx = hit_test(lrects, gx2 + gw2, ymid);
        check(edge_idx >= 0 && lrects[edge_idx].def && lrects[edge_idx].def->code == KEY_PAGEDOWN,
              "HitTest: exact right grid edge hits last key in row (PgDn)");
        check(hit_test(lrects, gx2 + gw2 + 5.0, ymid) == -1,
              "HitTest: beyond right edge (outside tolerance) misses");

        // Verify v5 Full asymmetric rails, ANSI uniform pitch, arrows, TKL nav cluster, Super, Close, and Macro slots
        double q_w = 0, a_w = 0, z_w = 0, left_arrow_w = 0, pgup_w = 0, home_w = 0;
        bool has_home = false, has_end = false, has_del = false, has_pgup = false, has_pgdn = false, has_super = false;
        int close_row = -1, bksp_row = -1;
        int macro_count = 0;
        for (const auto& kr : lrects) {
            if (!kr.def) continue;
            if (kr.def->code == KEY_Q) q_w = kr.w;
            if (kr.def->code == KEY_A) a_w = kr.w;
            if (kr.def->code == KEY_Z) z_w = kr.w;
            if (kr.def->code == KEY_LEFT) left_arrow_w = kr.w;
            if (kr.def->code == KEY_PAGEUP) { has_pgup = true; pgup_w = kr.w; }
            if (kr.def->code == KEY_PAGEDOWN) has_pgdn = true;
            if (kr.def->code == KEY_HOME) { has_home = true; home_w = kr.w; }
            if (kr.def->code == KEY_END) has_end = true;
            if (kr.def->code == KEY_DELETE) has_del = true;
            if (kr.def->code == KEY_BACKSPACE) bksp_row = kr.row;
            if (kr.def->special == SpecialKey::SUPER) has_super = true;
            if (kr.def->special == SpecialKey::CLOSE) close_row = kr.row;
            if (kr.def->special == SpecialKey::MACRO_1 ||
                kr.def->special == SpecialKey::MACRO_2 ||
                kr.def->special == SpecialKey::MACRO_3) ++macro_count;
        }
        check(std::abs(q_w - a_w) < 0.05 && std::abs(a_w - z_w) < 0.05 && q_w > 65.0 && q_w < 68.0,
              "FullV5: uniform ANSI 1u key width across q/a/z rows (~66.7px)");
        check(left_arrow_w >= 46.5, "FullV5: right-rail arrow width widened to >= 46.5px");
        check(has_pgup && has_pgdn && std::abs(pgup_w - home_w) < 0.05 &&
              has_home && has_end && has_del && has_super && close_row == 4 && bksp_row == 0 && macro_count == 3,
              "FullV5: PgUp/PgDn match Home/End on nav rail; Super + Close sit on Row 4 away from Bksp");
        auto slots = parse_macro_slots("copy, refresh, bogus");
        check(slots[0] == "copy" && slots[1] == "refresh" && slots[2] == "copy",
              "FullV5: parse_macro_slots trims whitespace and falls back cleanly");

        // Verify persist_config_key replaces key even if placed outside [General]
        const std::filesystem::path pcfg =
            "/tmp/deckglide_persist_test_" + std::to_string(::getpid()) + ".ini";
        {
            std::ofstream out(pcfg);
            out << "[General]\nosk_height = 360\n[Bindings]\nosk_macros = copy,undo,paste\n";
        }
        check(deckglide::persist_config_key(pcfg, "osk_macros", "copy,sel_all,paste"),
              "PersistConfig: updates existing key atomically");
        check(deckglide::load_config(pcfg).osk_macros == "copy,sel_all,paste",
              "PersistConfig: updated key outside [General] wins on reload");
        check(deckglide::load_config(pcfg).osk_height == 360,
              "PersistConfig: preserves unrelated keys");
        std::error_code ec_rm;
        std::filesystem::remove(pcfg, ec_rm);

        // Verify KEY_ESC clears TypedHistory
        TypedHistory eh;
        eh.push_char('h');
        eh.push_char('i');
        eh.record_key(KEY_ESC, false);
        check(eh.empty(), "TypedHistory: KEY_ESC clears typed history");
    }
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
        return true;
    };

    // Accept word -> word + exactly one space
    size_t n1 = emit_word_with_space("hello", false, false, h, emit);
    {
        // Production passes a snapshot copy the emit lambda never mutates:
        // space-terminated snapshot must still append the separator when a
        // word was emitted (last emitted char is a letter, not the space).
        TypedHistory snap;
        for (char c : std::string("hi ")) snap.push_char(c);
        int calls = 0;
        emit_word_with_space("hello", false, false, snap,
                             [&](uint16_t, bool) { ++calls; return true; });
        check(calls == 6, "Suggestion accept: snapshot history still gets trailing space");
    }
    check(emitted == "hello ", "Suggestion accept: emits word + single space");
    check(n1 == 6, "Suggestion accept: emitted count is word.size() + 1");

    {
        TypedHistory he;
        std::string out;
        auto emit2 = [&](uint16_t code, bool shifted) {
            char c = keycode_to_ascii(code, shifted);
            if (c) out.push_back(c);
            return true;
        };
        emit_word_with_space("1st", true, false, he, emit2);
        check(out == "1st ", "Emit: digit consumes capitalize eligibility");
        out.clear();
        emit_word_with_space("!hi", true, false, he, emit2);
        check(out == "!Hi ", "Emit: shifted symbol does not consume capitalize");
        out.clear();
        emit_word_with_space("don't", false, true, he, emit2);
        check(out == "DON'T ", "Emit: all-caps applies to letters only");
    }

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

    // Fresh/unknown context (reopen mid-text) -> no auto upper; known-empty -> upper.
    check(!auto_shift(h), "AutoShift: fresh unknown context -> lower");
    h.note_field_empty();
    check(auto_shift(h), "AutoShift: known-empty history -> upper");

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
    h.note_field_empty();
    check(!is_effective_upper(false, false, true, true, h), "AutoShift: one-key override suppresses auto-shift");
    check(is_effective_upper(false, false, true, false, h), "AutoShift: active when not overridden");

    // Regression: non-empty then cleared (reopen-mid-text) -> unknown -> lower
    push_str("hello");
    h.clear();
    check(!auto_shift(h), "AutoShiftReg: non-empty-then-cleared -> lower");
    // Arrow-then-letter: cursor movement makes context unknown
    push_str("hi");
    h.record_key(KEY_LEFT, false);
    check(!auto_shift(h), "AutoShiftReg: after cursor arrow -> lower");
    h.record_key(KEY_A, false);
    check(!auto_shift(h), "AutoShiftReg: arrow-then-letter known tail 'a' -> lower");
    // Backspace to empty from non-empty -> unknown -> lower
    push_str("a");
    h.record_key(KEY_BACKSPACE, false);
    check(h.empty() && !auto_shift(h), "AutoShiftReg: backspace-to-empty -> lower");
    // All-spaces tail carries no sentence-start evidence
    push_str("  ");
    check(h.context_known() && !auto_shift(h), "AutoShiftReg: all-spaces tail -> lower");
    // KEY_DELETE clears/invalidates like cursor keys
    push_str("hi. ");
    check(auto_shift(h), "AutoShiftReg: known sentence end -> upper (pre-delete)");
    h.record_key(KEY_DELETE, false);
    check(h.empty() && !auto_shift(h), "AutoShiftReg: KEY_DELETE clears history/context");

    // Caps/Shift scoping helper: only printable keys transform.
    check(is_printable_key(KEY_A) && is_printable_key(KEY_1) && is_printable_key(KEY_MINUS),
          "ShiftScope: letters/digits/punct are printable");
    check(!is_printable_key(KEY_TAB) && !is_printable_key(KEY_LEFT) && !is_printable_key(KEY_BACKSPACE) &&
          !is_printable_key(KEY_ENTER) && !is_printable_key(KEY_DELETE) && !is_printable_key(KEY_SPACE),
          "ShiftScope: Tab/arrows/Backspace/Enter/Delete/Space not printable");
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
        return true;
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
    check(eng.auto_correct("jellow").empty(),
          "AutoCorrect: first-letter change is never applied (tap typing is deliberate)");
    check(eng.auto_correct("hellos").empty(),
          "AutoCorrect: plural inflection of a dictionary word is not stripped");

    GlideEngine eng2;
    eng2.load_words({"jump", "blowing", "flow"});
    check(eng2.auto_correct("jumps").empty(),
          "AutoCorrect: 'jumps' (inflection not in dict) is not 'corrected' to 'jump'");
    check(eng2.auto_correct("flowing").empty(),
          "AutoCorrect: 'flowing' is not 'corrected' to 'blowing'");
    check(eng2.auto_correct("blowing").empty(), "AutoCorrect: valid word 'blowing' unaltered");
    check(eng2.auto_correct("jumped").empty(),
          "AutoCorrect: 'jumped' inflection is not stripped to 'jump'");
    check(eng2.contains("jumps") && eng2.contains("flowing") && eng2.contains("jumped"),
          "AutoCorrect: inflection-aware contains() recognises valid inflected forms");
    check(!eng2.contains("jumpz"), "AutoCorrect: contains() rejects non-inflections");
    GlideEngine eng_ie;
    eng_ie.load_words({"die", "tie", "happy"});
    check(eng_ie.contains("dying") && eng_ie.contains("tying"),
          "AutoCorrect: -ie verbs' -ying forms are recognised (die->dying, tie->tying)");
    check(eng_ie.contains("happily"), "AutoCorrect: -ily adverb of -y adjective recognised");
    check(eng_ie.auto_correct("dying").empty() && eng_ie.auto_correct("tying").empty(),
          "AutoCorrect: -ying forms are not 'corrected' to neighbours");
    GlideEngine eng_comp;
    eng_comp.load_words({"happy", "early", "baggy", "dry"});
    check(eng_comp.contains("happier") && eng_comp.contains("happiest") &&
              eng_comp.contains("earlier") && eng_comp.contains("baggier") &&
              eng_comp.contains("driest"),
          "AutoCorrect: -ier/-iest comparatives recognised");
    check(eng_comp.auto_correct("happier").empty() && eng_comp.auto_correct("driest").empty(),
          "AutoCorrect: comparatives are not 'corrected'");

    GlideEngine eng3;
    eng3.load_words({"steam"});
    check(eng3.auto_correct("steax").empty(),
          "AutoCorrect: non-adjacent substitution (steax->steam) is not applied");
    check(eng3.auto_correct("stean") == "steam",
          "AutoCorrect: adjacent-key substitution (stean->steam) is corrected");

    // Verify SmartBar surfaces 'keep teh' with highest action priority
    TypedHistory h;
    for (char c : std::string("the ")) h.push_char(c);
    CorrectionUndo cu{true, "teh", 4};
    auto items = compute_smart_bar(h, {}, LastCommit{}, cu);
    check(!items.empty() && items[0].action == BarAction::KEEP_ORIGINAL && items[0].label == "keep teh",
          "AutoCorrect: SmartBar surfaces 'keep teh' first");

    // Contraction expansion + standalone "i" -> "I" + user-learned override
    GlideEngine eng_c;
    eng_c.load_words({"dont", "cant", "im", "the", "happy", "move", "use", "help", "create", "fear"});
    check(eng_c.auto_correct("dont") == "don't", "AutoCorrect: 'dont' -> \"don't\"");
    check(eng_c.auto_correct("cant") == "can't", "AutoCorrect: 'cant' -> \"can't\"");
    check(eng_c.auto_correct("im") == "I'm", "AutoCorrect: 'im' -> \"I'm\"");
    check(eng_c.auto_correct("i") == "I", "AutoCorrect: standalone 'i' -> \"I\"");
    check(eng_c.learn_word("dont"), "AutoCorrect: learn_word('dont') accepts new word");
    check(eng_c.auto_correct("dont").empty(), "AutoCorrect: learned word overrides contraction");

    // Extended suffix stems in contains()
    check(eng_c.contains("happiness"), "Contains: -ness suffix (happiness->happy)");
    check(eng_c.contains("movement"), "Contains: -ment suffix (movement->move)");
    check(eng_c.contains("usable"), "Contains: -able suffix (usable->use)");
    check(eng_c.contains("helpful"), "Contains: -ful suffix (helpful->help)");
    check(eng_c.contains("creation"), "Contains: -tion suffix (creation->create)");
    check(eng_c.contains("fearless"), "Contains: -less suffix (fearless->fear)");

    // Shell / path / URL suppression
    check(GlideEngine::should_suppress_autocorrect("/usr/bin/gti"), "Suppress: path component");
    check(GlideEngine::should_suppress_autocorrect("ls --hel"), "Suppress: CLI flag");
    check(GlideEngine::should_suppress_autocorrect("sudo sytemctl"), "Suppress: shell command arg");
    check(GlideEngine::should_suppress_autocorrect("https://exmple"), "Suppress: URL");
    check(!GlideEngine::should_suppress_autocorrect("hello teh"), "Suppress: normal prose allowed");

    // Bigram next-word suggestions
    auto b_thank = GlideEngine::next_word_suggestions("thank", 3);
    check(b_thank.size() == 1 && b_thank[0] == "you", "Bigram: 'thank' -> {'you'}");
    auto b_going = GlideEngine::next_word_suggestions("going", 3);
    check(b_going.size() == 3 && b_going[0] == "to", "Bigram: 'going' -> starts with 'to'");
    check(GlideEngine::next_word_suggestions("zzzzz", 3).empty(), "Bigram: unknown -> empty");

    // Pinned left macro pills + centered suggestions + pinned right word-delete
    {
        std::vector<BarItem> pinned = {
            {BarKind::ACTION, BarAction::MACRO_CTRL_C, "Ctrl+C", {}},
            {BarKind::ACTION, BarAction::MACRO_CTRL_R, "Ctrl+R", {}},
            {BarKind::ACTION, BarAction::MACRO_PASTE,  "Paste",  {}},
            {BarKind::WORD,   BarAction::NONE,         "hello",  "hello"},
            {BarKind::WORD,   BarAction::NONE,         "help",   "help"},
            {BarKind::ACTION, BarAction::WORD_DELETE,  "word",   {}},
        };
        auto pr = compute_bar_rects(pinned, 1280, false, 0, 0, 0, 0, 360, true);
        check(pr[0].x == 14.0 && pr[1].x > pr[0].x && pr[2].x > pr[1].x,
              "SmartBar: pinned macros sit left-to-right at left edge");
        check(pr[3].x > pr[2].x + pr[2].w && pr[4].x + pr[4].w < pr[5].x,
              "SmartBar: word suggestions stay centered between left and right pins");
        check(std::abs((pr[5].x + pr[5].w) - (1280.0 - 14.0)) < 0.5,
              "SmartBar: WORD_DELETE stays pinned to right edge");
    }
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
        return true;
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
    // WORD_DELETE pill is persistent: shown regardless of TypedHistory, so it
    // can delete externally inserted (dictated/pasted) text too.
    TypedHistory h;
    auto empty_items = compute_smart_bar(h, {}, LastCommit{});
    check(empty_items.size() == 1 && empty_items[0].action == BarAction::WORD_DELETE && empty_items[0].label == "del word",
          "WordDelete: shown even when history is empty (dictation-safe)");

    for (char c : std::string("hello world ")) h.push_char(c);
    auto items = compute_smart_bar(h, {}, LastCommit{});
    check(items.size() == 1 && items[0].action == BarAction::WORD_DELETE && items[0].label == "del word",
          "WordDelete: shown when history is non-empty");
    h.pop_word();
    check(h.view() == "hello ", "WordDelete: pop_word trims trailing spaces and last word");

    // WORD_DELETE IPC delivery is covered by the 30-command burst round-trip in
    // test_regression_fixes (saw_word_delete + order preservation).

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

    // Absurd saved values are rejected before any scaling cast (UB guard).
    write_file(state, "9000000000000000000 1\n");
    {
        deckglide::BacklightTracker th(root / "sys", state);
        check(!th.load_saved(), "Brightness: absurd saved raw rejected by load_saved");
    }
    // Percent rounds to nearest (599999/600000 reports 100%, not truncated 99%).
    write_file(state, "599999 600000\n");
    write_file(dev / "max_brightness", "600000\n");
    write_file(dev / "brightness", "100000\n");
    {
        deckglide::BacklightTracker tr(root / "sys", state);
        auto infor = tr.restore();
        check(infor && infor->raw == 599999 && infor->percent == 100,
              "Brightness: percent rounds to nearest");
    }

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

        // Cold-boot monotonic uptime regression: at 12s uptime (CLOCK_MONOTONIC < 30s)
        // with last_try_ms == 0, the first startup restore attempt must fire immediately
        // instead of stalling until uptime hits 30s.
        check(deckglide::startup_brightness_restore_due(false, false, 0, 12000, 0),
              "BrightnessStartup: first try fires immediately at 12s cold-boot uptime");
        check(deckglide::startup_brightness_restore_due(false, false, 0, 500, 0),
              "BrightnessStartup: first try fires immediately even at 0.5s uptime");
        check(!deckglide::startup_brightness_restore_due(true, false, 0, 12000, 0),
              "BrightnessStartup: already done never re-fires");
        check(!deckglide::startup_brightness_restore_due(false, true, 0, 12000, 0),
              "BrightnessStartup: paused/gated for Steam does not fire");
        // Retry backoff after transient failure: 2s -> 5s -> 15s -> 30s, capped at max_tries.
        check(!deckglide::startup_brightness_restore_due(false, false, 1, 13500, 12000),
              "BrightnessStartup: retry #1 waits 2s");
        check(deckglide::startup_brightness_restore_due(false, false, 1, 14000, 12000),
              "BrightnessStartup: retry #1 due at +2s");
        check(!deckglide::startup_brightness_restore_due(false, false, 2, 18999, 14000),
              "BrightnessStartup: retry #2 waits 5s");
        check(deckglide::startup_brightness_restore_due(false, false, 2, 19000, 14000),
              "BrightnessStartup: retry #2 due at +5s");
        check(!deckglide::startup_brightness_restore_due(false, false, 3, 33999, 19000),
              "BrightnessStartup: retry #3 waits 15s");
        check(deckglide::startup_brightness_restore_due(false, false, 3, 34000, 19000),
              "BrightnessStartup: retry #3 due at +15s");
        check(!deckglide::startup_brightness_restore_due(false, false, 4, 63999, 34000),
              "BrightnessStartup: retry #4 waits 30s");
        check(deckglide::startup_brightness_restore_due(false, false, 4, 64000, 34000),
              "BrightnessStartup: retry #4 due at +30s");
        check(!deckglide::startup_brightness_restore_due(false, false, 12, 999999, 0),
              "BrightnessStartup: stops after max_tries");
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

    // Steam-entry settle gate (the Game Mode regression): Desktop value A is
    // saved, Steam auto-applies its own entry value (231940, the observed
    // 39%-raw quantum) shortly after entering Game Mode. That apply must NOT
    // be adopted over A; a deliberate Quick Access change after the settle
    // window MUST be adopted (last-change-wins across modes).
    {
        write_file(dev / "max_brightness", "600000\n");
        write_file(state, "480000 600000\n");       // Desktop A = 80% saved
        write_file(dev / "brightness", "480000\n"); // panel still at A
        deckglide::BacklightTracker ts(root / "sys", state);
        deckglide::BrightnessSettleGate gate;
        const long long t0 = 100000; // pause entry (monotonic ms)
        gate.enter_pause(t0);
        check(gate.active(), "SettleGate: active after pause entry");
        write_file(dev / "brightness", "231940\n"); // Steam entry auto-apply
        check(!gate.adoptable(t0 + 3000, ts.read_current()),
              "SettleGate: Steam entry apply during settle is not adoptable");
        check(!gate.seed_baseline(t0 + 3000, ts.read_current()),
              "SettleGate: no baseline seeding during settle");
        check(ts.load_saved() && ts.load_saved()->raw == 480000,
              "SettleGate: saved Desktop value untouched during settle");
        const long long t_settled = t0 + deckglide::BrightnessSettleGate::kSettleMs;
        check(gate.seed_baseline(t_settled, ts.read_current()),
              "SettleGate: baseline seeded from entry value at settle end");
        check(!gate.seed_baseline(t_settled + 1000, ts.read_current()),
              "SettleGate: baseline seeds only once");
        check(!gate.adoptable(t_settled + 1000, ts.read_current()),
              "SettleGate: seeded entry value itself is not a user change");
        check(ts.load_saved() && ts.load_saved()->raw == 480000,
              "SettleGate: saved Desktop value still intact after seeding");
        write_file(dev / "brightness", "300000\n"); // deliberate QAM change, post-settle
        check(gate.adoptable(t_settled + 2000, ts.read_current()),
              "SettleGate: deliberate post-settle change is adoptable");
        check(ts.poll_and_save() && read_file(state) == "300000 600000",
              "SettleGate: post-settle deliberate change is saved");
        gate.exit_pause();
        check(!gate.active() && gate.adoptable(t_settled + 3000, ts.read_current()),
              "SettleGate: inactive gate never blocks adoption");
        // Entry-apply reseed: at settle end the memorised value is written to
        // the panel and becomes the baseline, so Steam's entry value no
        // longer counts and a later deliberate change is measured vs applied.
        {
            deckglide::BrightnessSettleGate g2;
            const long long u0 = 500000;
            g2.enter_pause(u0);
            check(g2.seed_baseline(u0 + deckglide::BrightnessSettleGate::kSettleMs,
                                   std::optional<long long>(231940)),
                  "SettleGate: entry value seeded before apply");
            g2.reseed_baseline(std::optional<long long>(480000)); // saved value applied
            const long long u1 = u0 + deckglide::BrightnessSettleGate::kSettleMs + 1000;
            check(!g2.adoptable(u1, std::optional<long long>(480000)),
                  "SettleGate: applied saved value is not itself a change");
            check(g2.adoptable(u1, std::optional<long long>(231940)),
                  "SettleGate: change away from applied value is adoptable");
            g2.exit_pause();
        }
        // Short pause (< settle) followed by exit: entry apply never adoptable.
        gate.enter_pause(t_settled + 10000);
        check(!gate.elapsed(t_settled + 11000) &&
                  !gate.adoptable(t_settled + 11000, std::optional<long long>(231940)),
              "SettleGate: short-pause exit cannot claim the entry value");
        gate.exit_pause();

        // Delayed Steam UI launch (e.g. Steam self-update taking 51s before
        // steamwebhelper starts): gate stays blocked while ui_ready == false,
        // then runs the full 12s countdown from when steamwebhelper appears so
        // Steam's late brightness apply cannot expire past the gate.
        {
            write_file(state, "72001 600000\n");       // Desktop 12% saved
            write_file(dev / "brightness", "72001\n"); // panel still at 12%
            deckglide::BacklightTracker tu(root / "sys", state);
            deckglide::BrightnessSettleGate g3;
            const long long u0 = 200000;
            g3.enter_pause(u0, false); // only steam updater / gamescope up
            check(g3.active() && !g3.ui_ready(),
                  "SettleGate: delayed UI starts inactive-countdown");
            check(!g3.elapsed(u0 + 50000),
                  "SettleGate: stays blocked past 12s while waiting for steamwebhelper");
            check(!g3.seed_baseline(u0 + 50000, tu.read_current()),
                  "SettleGate: never seeds baseline while waiting for steamwebhelper");
            check(!g3.adoptable(u0 + 50000, std::optional<long long>(600000)),
                  "SettleGate: never adopts while waiting for steamwebhelper");
            check(!g3.update_ui_ready(false, u0 + 50000),
                  "SettleGate: false->false does not arm countdown");
            const long long t_ui = u0 + 51000;
            check(g3.update_ui_ready(true, t_ui),
                  "SettleGate: steamwebhelper appearance arms countdown");
            check(!g3.update_ui_ready(true, t_ui + 5000),
                  "SettleGate: true->true does not reset countdown");
            write_file(dev / "brightness", "600000\n"); // Steam applies 100% after update
            check(!g3.elapsed(t_ui + 5000) && !g3.adoptable(t_ui + 5000, tu.read_current()),
                  "SettleGate: Steam 100% apply after update is blocked during settle");
            check(g3.seed_baseline(t_ui + deckglide::BrightnessSettleGate::kSettleMs,
                                   tu.read_current()),
                  "SettleGate: seeds 100% at settle end after delayed UI");
            g3.reseed_baseline(std::optional<long long>(72001));
            const long long t_post = t_ui + deckglide::BrightnessSettleGate::kSettleMs + 1000;
            check(!g3.adoptable(t_post, std::optional<long long>(72001)),
                  "SettleGate: applied Desktop value is not treated as user change");
            check(g3.adoptable(t_post, std::optional<long long>(300000)),
                  "SettleGate: post-settle QAM drag is adoptable after delayed UI");
            check(tu.load_saved() && tu.load_saved()->raw == 72001,
                  "SettleGate: saved Desktop value preserved across Steam update");
            // Steam restart mid-pause: true -> false -> true re-arms cleanly
            check(!g3.update_ui_ready(false, t_post + 1000),
                  "SettleGate: UI drop clears ui_ready without arming");
            check(!g3.elapsed(t_post + 2000),
                  "SettleGate: elapsed false while Steam UI restarting");
            const long long t_re = t_post + 3000;
            check(g3.update_ui_ready(true, t_re),
                  "SettleGate: Steam UI restart re-arms settle window");
            check(!g3.elapsed(t_re + 5000),
                  "SettleGate: settle active again after Steam UI restart");
            check(g3.seed_baseline(t_re + deckglide::BrightnessSettleGate::kSettleMs,
                                   std::optional<long long>(600000)),
                  "SettleGate: restart clears prior baseline so new settle seeds cleanly");
            g3.exit_pause();
            check(!g3.update_ui_ready(true, t_re + 20000),
                  "SettleGate: update_ui_ready is a no-op while inactive");
        }
    }
    std::filesystem::remove_all(root, ec);
}

void test_steam_watcher() {
    const std::filesystem::path proc_root =
        "/tmp/deckglide_test_proc_" + std::to_string(::getpid());
    std::error_code ec;
    std::filesystem::remove_all(proc_root, ec);
    auto set_proc = [&](int pid, const std::string& comm) {
        std::filesystem::create_directories(proc_root / std::to_string(pid), ec);
        std::ofstream(proc_root / std::to_string(pid) / "comm") << comm << "\n";
    };
    auto rm_proc = [&](int pid) {
        std::filesystem::remove_all(proc_root / std::to_string(pid), ec);
    };

    deckglide::SteamWatcher w(proc_root);
    std::filesystem::create_directories(proc_root, ec);
    check(!w.is_running(), "SteamWatcher: empty proc -> not running");
    check(!w.is_webhelper_running(), "SteamWatcher: empty proc -> no webhelper");

    // Updater-only phase (matches Dec 21 Steam self-update)
    set_proc(100, "steam");
    deckglide::SteamWatcher w2(proc_root);
    check(w2.is_running(), "SteamWatcher: updater steam comm -> running");
    check(!w2.is_webhelper_running(), "SteamWatcher: updater steam comm -> no webhelper yet");

    // Real Steam UI spawns multiple steamwebhelper processes (unthrottled)
    set_proc(201, "steamwebhelper");
    set_proc(202, "steamwebhelper");
    check(w2.is_webhelper_running(), "SteamWatcher: steamwebhelper detected");

    // Cached PID exits while sibling survives -> stays true
    rm_proc(201);
    rm_proc(202);
    set_proc(203, "steamwebhelper");
    check(w2.is_webhelper_running(), "SteamWatcher: surviving sibling keeps webhelper true");

    // All webhelpers exit (restart/shutdown) -> false
    rm_proc(203);
    check(!w2.is_webhelper_running(), "SteamWatcher: all webhelpers gone -> false");

    std::filesystem::remove_all(proc_root, ec);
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

void test_ipc_edge_drain() {
    using namespace deckglide;
    // Pure first-frame masking: held-at-open masked, completed tap preserved.
    check(first_frame_effective_rising(OSK_BTN_A, 0) == OSK_BTN_A,
          "IpcDrain: first-frame completed tap (level up) preserved");
    check(first_frame_effective_rising(OSK_BTN_X, OSK_BTN_X) == 0,
          "IpcDrain: first-frame held-at-open button masked");
    check((first_frame_effective_rising(OSK_BTN_A | OSK_BTN_X, OSK_BTN_X) == OSK_BTN_A),
          "IpcDrain: first-frame tap fires while held opening button masked");

    const char* prev_xdg = std::getenv("XDG_RUNTIME_DIR");
    const std::string saved_xdg = prev_xdg ? prev_xdg : "";
    const std::filesystem::path ipc_dir =
        "/tmp/deckglide_test_drain_" + std::to_string(::getpid());
    std::error_code ec;
    std::filesystem::create_directories(ipc_dir, ec);
    ::setenv("XDG_RUNTIME_DIR", ipc_dir.c_str(), 1);
    OskServer server;
    OskClient client;
    check(server.start() && client.connect_daemon() && server.poll_accept(),
          "IpcDrain: socket setup");
    auto send = [&](uint32_t btns) {
        OskInputFrame f{};
        f.buttons = btns;
        server.send_frame(f);
    };
    // Tap fully inside intermediate queued frames: A down/up, B down/up, A down/up.
    send(0);
    send(OSK_BTN_A);
    send(0);
    send(OSK_BTN_B);
    send(0);
    send(OSK_BTN_A);
    send(OSK_BTN_LPAD_PRESS | OSK_BTN_LPAD_TOUCH);
    send(0);
    OskInputFrame out{};
    uint32_t rising = 0;
    int rc = client.recv_drain(out, rising);
    check(rc == 1 && out.buttons == 0, "IpcDrain: latest levels returned");
    check((rising & OSK_BTN_A) != 0, "IpcDrain: tap in intermediate frames accumulated (A)");
    check((rising & OSK_BTN_B) != 0, "IpcDrain: rapid rollover tap accumulated (B)");
    check((rising & OSK_BTN_LPAD_PRESS) != 0, "IpcDrain: pad press+release in one drain accumulated");

    // Sequential frames API: order preserved, repeated taps each present.
    {
        OskInputFrame seq[8]{};
        send(OSK_BTN_A); send(0); send(OSK_BTN_A); send(0);
        int n = client.recv_drain_frames(seq, 8);
        check(n == 4 && seq[0].buttons == OSK_BTN_A && seq[1].buttons == 0 &&
              seq[2].buttons == OSK_BTN_A && seq[3].buttons == 0,
              "IpcDrain: sequential frames preserve repeated taps in order");
    }

    // Cap: 80 frames alternating; drain caps at 64, overflow counted, rest follows.
    for (int i = 0; i < 80; ++i) send((i % 2) ? 0u : static_cast<uint32_t>(OSK_BTN_A));
    uint32_t r1 = 0;
    check(client.recv_drain(out, r1) == 1 && (r1 & OSK_BTN_A), "IpcDrain: capped drain still accumulates");
    check(client.overflow_drains() >= 1, "IpcDrain: overflow counted when cap hit with frames pending");
    uint32_t r2 = 0;
    check(client.recv_drain(out, r2) == 1, "IpcDrain: leftover frames delivered next drain");

    // Identical-frame equality covers buttons+axes+forces.
    {
        OskInputFrame x{}; x.buttons = OSK_BTN_A; x.lpad_x = 5; x.rpad_force = 9;
        OskInputFrame y = x;
        check(osk_frame_equal(x, y), "FrameEq: identical frames equal");
        y.rpad_force = 10;
        check(!osk_frame_equal(x, y), "FrameEq: force difference detected");
        y = x; y.lstick_y = -1;
        check(!osk_frame_equal(x, y), "FrameEq: axis difference detected");
        // Suppressable: small axis noise suppressable, button/force/large-axis not.
        y = x; y.lstick_y = static_cast<int16_t>(x.lstick_y + 32);
        check(osk_frame_suppressable(x, y), "FrameEq: small stick noise suppressable");
        y = x; y.buttons ^= OSK_BTN_A;
        check(!osk_frame_suppressable(x, y), "FrameEq: button change never suppressable");
        y = x; y.rpad_force = static_cast<uint16_t>(x.rpad_force + 1);
        check(!osk_frame_suppressable(x, y), "FrameEq: force change never suppressable");
        y = x; y.lpad_x = static_cast<int16_t>(x.lpad_x + 65);
        check(!osk_frame_suppressable(x, y), "FrameEq: large axis change not suppressable");
    }

    // Opening ring: replay preserves order; overflow overwrites oldest + counts.
    {
        FrameRing ring;
        OskInputFrame f{};
        f.buttons = OSK_BTN_X; ring.push(f);
        f.buttons = 0; ring.push(f);
        f.buttons = OSK_BTN_A; ring.push(f);
        check(ring.size() == 3, "Ring: holds opening frames");
        check(ring.pop_front(f) && f.buttons == OSK_BTN_X, "Ring: replay order 1 (opening button down)");
        check(ring.pop_front(f) && f.buttons == 0, "Ring: replay order 2 (release)");
        check(ring.pop_front(f) && f.buttons == OSK_BTN_A, "Ring: replay order 3 (tap after connect window)");
        check(!ring.pop_front(f), "Ring: empty after replay");
        FrameRing small;
        for (size_t i = 0; i < FrameRing::kCapacity + 5; ++i) { f.buttons = static_cast<uint32_t>(i); small.push(f); }
        check(small.size() == FrameRing::kCapacity && small.overwritten() == 5,
              "Ring: overflow overwrites oldest and counts");
        check(small.pop_front(f) && f.buttons == 5, "Ring: oldest surviving frame is correct after overflow");
        small.clear();
        check(small.empty() && small.overwritten() == 0, "Ring: clear() resets buffer and overwritten counter");
    }

    // Partial drain on disconnect: queued frames are delivered before the EOF surfaces.
    {
        OskInputFrame seq[4]{};
        send(OSK_BTN_A);
        send(0);
        server.close_client(); // peer goes away after queueing
        int n = client.recv_drain_frames(seq, 4);
        check(n == 2 && seq[0].buttons == OSK_BTN_A && seq[1].buttons == 0,
              "IpcDrain: valid prefix delivered when peer disconnects mid-drain");
        check(client.recv_drain_frames(seq, 4) == -1, "IpcDrain: disconnect surfaces on next call");
    }

    client.disconnect();
    server.close_all();
    if (prev_xdg) ::setenv("XDG_RUNTIME_DIR", saved_xdg.c_str(), 1);
    else ::unsetenv("XDG_RUNTIME_DIR");
    std::filesystem::remove_all(ipc_dir, ec);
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

    // Invalid numeric/bool/int values retain previous on hot-reload (not defaults).
    {
        deckglide::Config prevn;
        prevn.rpad_sensitivity = 2.0;
        prevn.brightness_remember = false;
        prevn.osk_height = 500;
        write("[Trackpads]\nrpad_sensitivity = bogus\n[General]\nbrightness_remember = tru\nosk_height = bogus\n");
        auto cn = deckglide::load_config(tmp_cfg, &prevn);
        check(cn.rpad_sensitivity == 2.0, "CfgHard: invalid double retains previous");
        check(!cn.brightness_remember, "CfgHard: invalid bool retains previous (no flip to default)");
        check(cn.osk_height == 500, "CfgHard: invalid int retains previous");
    }
    // Empty/truncated binding values retain previous (a = none is the intentional clear).
    {
        deckglide::Config prevb;
        prevb.bind.a = deckglide::parse_action("KEY_SPACE");
        write("[Bindings]\na =\n");
        auto cb = deckglide::load_config(tmp_cfg, &prevb);
        check(cb.bind.a.code == KEY_SPACE, "CfgHard: empty binding retains previous");
        auto cb2 = deckglide::load_config(tmp_cfg);
        check(cb2.bind.a.code == KEY_ENTER, "CfgHard: empty binding falls back to default on first load");
        write("[Bindings]\na = cmd:\n");
        auto cb3 = deckglide::load_config(tmp_cfg, &prevb);
        check(cb3.bind.a.code == KEY_SPACE, "CfgHard: empty cmd: retains previous");
    }
    // Migration warning contents (stderr captured): stale list + paste block.
    {
        write("[Bindings]\nl3 = KEY_LEFTSHIFT\nr3 = BTN_LEFT\n");
        const std::string warn_path = tmp_cfg.string() + ".warn";
        int saved_err = ::dup(2);
        int wfd = ::open(warn_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        ::dup2(wfd, 2);
        auto cwv = deckglide::load_config(tmp_cfg);
        ::dup2(saved_err, 2);
        ::close(saved_err);
        ::close(wfd);
        std::ifstream win(warn_path);
        std::string wtext((std::istreambuf_iterator<char>(win)), std::istreambuf_iterator<char>());
        check(cwv.bind.l3.code == KEY_LEFTSHIFT, "CfgWarn: stale value loaded as-is");
        check(wtext.find("l3") != std::string::npos && wtext.find("l3 = none") != std::string::npos,
              "CfgWarn: warning lists stale l3 with paste snippet");
        check(wtext.find("r3,") == std::string::npos && wtext.find("defaults: l3.") != std::string::npos,
              "CfgWarn: non-stale keys not listed as stale");
        std::filesystem::remove(warn_path);
    }

    // One-hand mode config: valid values, invalid retains previous, dims clamp.
    {
        deckglide::Config prevh;
        prevh.osk_one_hand = "right";
        write("[General]\nosk_one_hand = left\nosk_one_hand_width = 9999\nosk_one_hand_height = 10\n");
        auto ch = deckglide::load_config(tmp_cfg, &prevh);
        check(ch.osk_one_hand == "left", "CfgHard: osk_one_hand=left parses");
        check(ch.osk_one_hand_width == 1000, "CfgHard: one-hand width clamps to 1000");
        check(ch.osk_one_hand_height == 300, "CfgHard: one-hand height clamps to 300");
        write("[General]\nosk_one_hand = sideways\n");
        auto ch2 = deckglide::load_config(tmp_cfg, &prevh);
        check(ch2.osk_one_hand == "right", "CfgHard: invalid osk_one_hand retains previous");
    }
    // One-hand panel geometry: narrow v5 layout keeps every key inside the panel
    // and mirrors the Macro Rail to the inner edge when Left-docked.
    {
        deckglide::osk::PanelRect lp3{}, rp3{};
        double gx3 = 0, gy3 = 0, gw3 = 0, gh3 = 0;
        auto prects = deckglide::osk::compute_layout(640, 360, false, lp3, rp3, gx3, gy3, gw3, gh3, false);
        bool inside = !prects.empty();
        for (const auto& r : prects) {
            if (r.x < gx3 || r.y < gy3 || r.x + r.w > gx3 + gw3 + 1.0 || r.y + r.h > gy3 + gh3 + 1.0) inside = false;
        }
        check(inside, "OneHand: all keys inside 640x360 panel grid");
        const double ymid = prects[0].y + prects[0].h * 0.5;
        const int edge_idx = deckglide::osk::hit_test(prects, gx3 + gw3, ymid);
        check(edge_idx >= 0 && prects[edge_idx].def && prects[edge_idx].def->code == KEY_BACKSPACE,
              "OneHand: right edge of right-docked panel hits Bksp");

        auto lrects = deckglide::osk::compute_layout(640, 360, false, lp3, rp3, gx3, gy3, gw3, gh3, true);
        const int ledge_idx = deckglide::osk::hit_test(lrects, gx3 + gw3, ymid);
        check(ledge_idx >= 0 && lrects[ledge_idx].def && lrects[ledge_idx].def->code == KEY_ESC,
              "OneHand: left-docked panel mirrors Macro Rail (Esc) to inner right edge");
        double q_w = 0;
        for (const auto& r : prects) if (r.def && r.def->code == KEY_Q) q_w = r.w;
        check(q_w >= 48.0, "OneHand: 10-col QWERTY keys are >= 48px wide");
    }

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

    // Duplicate valid-then-invalid: the invalid line retains the earlier
    // valid line from THIS file, not the previous config's value.
    {
        deckglide::Config prevd;
        prevd.rpad_sensitivity = 1.25;
        prevd.bind.a = deckglide::ActionBinding{deckglide::ActionBinding::Kind::KEY, KEY_C};
        { std::ofstream out(tmp_cfg); out << "[General]\n"
            "rpad_sensitivity = 2.5\n"
            "rpad_sensitivity = bogus\n"
            "a = KEY_B\n"
            "a = KEY_NOPE_NOT_A_KEY\n"; }
        auto cd = deckglide::load_config(tmp_cfg, &prevd);
        check(cd.rpad_sensitivity == 2.5,
              "CfgHard: duplicate valid-then-invalid numeric keeps earlier valid line");
        check(cd.bind.a.code == KEY_B,
              "CfgHard: duplicate valid-then-invalid binding keeps earlier valid line");
    }
    {
        // steam_mode valid-then-invalid must retain the valid token, not reset to previous.
        deckglide::Config prevs;
        prevs.steam_mode = "yield";
        prevs.auto_pause_steam = true;
        write("[General]\nsteam_mode = ignore\nsteam_mode = bogus\n");
        auto cs = deckglide::load_config(tmp_cfg, &prevs);
        check(cs.steam_mode == "ignore" && !cs.auto_pause_steam,
              "CfgHard: steam_mode valid-then-invalid keeps valid token");
        // auto_pause valid-then-invalid retains earlier valid line.
        write("[General]\nauto_pause_steam = false\nauto_pause_steam = bogus\n");
        auto cs2 = deckglide::load_config(tmp_cfg, &prevs);
        check(!cs2.auto_pause_steam && cs2.steam_mode == "ignore",
              "CfgHard: auto_pause valid-then-invalid keeps earlier valid line");
        // Valid auto_pause + bogus steam_mode: auto_pause mapping applies.
        write("[General]\nauto_pause_steam = false\nsteam_mode = bogus\n");
        auto cs3 = deckglide::load_config(tmp_cfg, &prevs);
        check(!cs3.auto_pause_steam && cs3.steam_mode == "ignore",
              "CfgHard: bogus steam_mode does not discard valid auto_pause line");
        // Partial numerics are invalid (trailing junk not silently accepted).
        write("[General]\nrpad_sensitivity = 2garbage\nmode_hold_ms = 1000junk\n");
        auto cs4 = deckglide::load_config(tmp_cfg, &prevs);
        check(cs4.mode_hold_ms == prevs.mode_hold_ms,
              "CfgHard: trailing-junk integer retains previous value");
        deckglide::Config prevdj;
        prevdj.rpad_sensitivity = 1.25;
        write("[General]\nrpad_sensitivity = 2garbage\n");
        auto csd = deckglide::load_config(tmp_cfg, &prevdj);
        check(csd.rpad_sensitivity == 1.25,
              "CfgHard: trailing-junk double retains previous value");
        // Invalid config_version retains previous instead of resetting to 0.
        deckglide::Config prevv;
        prevv.config_version = 2;
        write("[General]\nconfig_version = garbage\n");
        auto cs5 = deckglide::load_config(tmp_cfg, &prevv);
        check(cs5.config_version == 2, "CfgHard: invalid config_version retains previous");
        deckglide::Config prev7;
        prev7.config_version = 7;
        write("[General]\nconfig_version = garbage\n");
        check(deckglide::load_config(tmp_cfg, &prev7).config_version == 7,
              "CfgHard: invalid config_version retains previous > 2");
        write("[General]\nconfig_version = 5\nconfig_version = garbage\n");
        check(deckglide::load_config(tmp_cfg, &prev7).config_version == 5,
              "CfgHard: valid-then-invalid config_version keeps valid line");
    }

    std::filesystem::remove(tmp_cfg);
}

void test_uinput_batching() {
    std::signal(SIGPIPE, SIG_IGN); // failure path writes to a broken pipe on purpose
    int fds[2];
    check(::pipe(fds) == 0, "Uinput: pipe created");
    deckglide::UinputDesktop dev;
    check(dev.attach_fd(fds[1]), "Uinput: attach test fd");
    ::fcntl(fds[0], F_SETFL, O_NONBLOCK);
    char buf[8192];
    dev.set_key(KEY_A, true);
    dev.set_key(KEY_B, true);
    ssize_t pre = ::read(fds[0], buf, sizeof(buf));
    check(pre <= 0, "Uinput: events batched, nothing written before sync");
    check(dev.sync(), "Uinput: sync succeeds");
    ssize_t n = ::read(fds[0], buf, sizeof(buf));
    check(n == static_cast<ssize_t>(3 * sizeof(input_event)),
          "Uinput: one batched write carries A-down, B-down, SYN");
    if (n == static_cast<ssize_t>(3 * sizeof(input_event))) {
        auto* evs = reinterpret_cast<input_event*>(buf);
        check(evs[0].code == KEY_A && evs[0].value == 1 && evs[1].code == KEY_B,
              "Uinput: batched event order preserved");
        check(evs[2].type == EV_SYN, "Uinput: batch ends with SYN");
    }
    dev.set_key(KEY_A, false);
    dev.set_key(KEY_B, false);
    check(dev.sync(), "Uinput: release sync succeeds");
    (void)::read(fds[0], buf, sizeof(buf)); // drain
    // Failure path: peer gone -> sync fails and device desync-closes (no stuck keys).
    ::close(fds[0]);
    dev.set_key(KEY_C, true);
    check(!dev.sync(), "Uinput: failed sync reports failure");
    check(!dev.is_open(), "Uinput: failed sync closes device for reopen");
    dev.tap_key(KEY_A); // must be a safe no-op on the closed device
    check(!dev.is_open(), "Uinput: tap on closed device is a safe no-op");

    // close_device drops a pending REL-only batch (no sync with no keys down)
    int fds2[2];
    check(::pipe(fds2) == 0, "Uinput: second pipe created");
    deckglide::UinputDesktop dev2;
    check(dev2.attach_fd(fds2[1]), "Uinput: attach second fd");
    dev2.add_rel(REL_X, 5.0);
    dev2.close_device();
    check(dev2.sync(), "Uinput: sync after close is a clean no-op (stale batch dropped)");
    ::close(fds2[0]);
    ::close(fds2[1]);
}

} // namespace


void test_pr1_mmap_dictionary_zero_anon() {
    using namespace deckglide::osk;
    const std::filesystem::path tmp_bin = "/tmp/deckglide_test_words_" + std::to_string(::getpid()) + ".bin";
    // Locate data/words.txt independent of cwd (make test runs in repo root, but be robust).
    std::filesystem::path dict_txt_path = "data/words.txt";
    if (!std::filesystem::exists(dict_txt_path)) {
        auto via_file = std::filesystem::path(__FILE__).parent_path().parent_path() / "data/words.txt";
        if (std::filesystem::exists(via_file)) dict_txt_path = via_file;
    }
    check(GlideEngine::compile_dictionary_file(dict_txt_path.string(), tmp_bin),
          "PR1: compile_dictionary_file builds words.bin from data/words.txt");

    GlideEngine eng;
    check(eng.mmap_dictionary_file(tmp_bin), "PR1: mmap_dictionary_file maps words.bin");
    check(eng.is_mmapped(), "PR1: GlideEngine reports is_mmapped() == true");
    check(eng.word_count() >= 10200, "PR1: mapped dictionary contains expanded wordlist (>=10200 words)");
    check(eng.contains("systemd") && eng.contains("steamos") && eng.contains("deckglide"),
          "PR1: expanded dictionary includes Linux/SteamOS terms");
    check(eng.contains("keyboard") && eng.contains("steam") && !eng.contains("kyeboard"),
          "PR1: O(log N) binary search contains() works on mmapped arena");
    check(eng.auto_correct("kyeboard") == "keyboard",
          "PR1: bitmask-pruned auto_correct resolves 'kyeboard' -> 'keyboard'");
    auto prefs = eng.prefix_complete("stea", 3);
    check(!prefs.empty() && prefs[0] == "steam",
          "PR1: sorted-arena prefix_complete preserves top frequency rank");

    // Tampered arena: shifting bucket 'b' empty must be rejected at bind time.
    {
        const std::filesystem::path tmp_txt =
            "/tmp/deckglide_test_words_" + std::to_string(::getpid()) + ".txt";
        const std::filesystem::path tmp_bin2 =
            "/tmp/deckglide_test_words_tamper_" + std::to_string(::getpid()) + ".bin";
        { std::ofstream out(tmp_txt); out << "apple\nbanana\ncherry\nzebra\n"; }
        check(GlideEngine::compile_dictionary_file(tmp_txt.string(), tmp_bin2),
              "PR1: small dictionary compiles for tamper test");
        std::vector<char> bytes;
        {
            std::ifstream in(tmp_bin2, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        check(bytes.size() > 24, "PR1: compiled dictionary readable for tampering");
        if (bytes.size() > 24) {
            uint32_t off_b = 0;
            std::memcpy(&off_b, bytes.data() + 20, sizeof(off_b)); // alpha_offsets[1]
            off_b += 1; // 'banana' now falls outside its bucket
            std::memcpy(bytes.data() + 20, &off_b, sizeof(off_b));
            { std::ofstream out(tmp_bin2, std::ios::binary); out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); }
            GlideEngine tampered;
            check(!tampered.mmap_dictionary_file(tmp_bin2),
                  "PR1: bind_blob rejects bucket-invariant-violating dictionary");
        }
        std::error_code ec2;
        std::filesystem::remove(tmp_txt, ec2);
        std::filesystem::remove(tmp_bin2, ec2);
        // Non-a-z arena byte (mask/last_char/bucket all still consistent) must reject.
        { std::ofstream out(tmp_txt); out << "hello\n"; }
        check(GlideEngine::compile_dictionary_file(tmp_txt.string(), tmp_bin2),
              "PR1: single-word dictionary compiles for charset tamper test");
        {
            std::ifstream in(tmp_bin2, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            std::string arena(bytes.begin(), bytes.end());
            const size_t at = arena.find("hello");
            check(at != std::string::npos, "PR1: word found in compiled arena");
            if (at != std::string::npos) {
                bytes[at + 3] = '1'; // second 'l' -> '1': mask/last_char unchanged
                { std::ofstream out(tmp_bin2, std::ios::binary); out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); }
                GlideEngine tampered2;
                check(!tampered2.mmap_dictionary_file(tmp_bin2),
                      "PR1: bind_blob rejects non-a-z arena characters");
            }
        }
        std::filesystem::remove(tmp_txt, ec2);
        std::filesystem::remove(tmp_bin2, ec2);
    }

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

    // Auto-shift-suppressed taps: first tap is swallowed (mode stays OFF,
    // caller records last_suppressed_tap_ms); a second tap within 350ms
    // must still be able to reach LOCKED (double-tap Caps under auto-cap).
    ModLatch s;
    check(!s.suppressed_tap_recent(1000), "PR2: no suppressed tap recorded yet");
    s.last_suppressed_tap_ms = 6100;
    check(s.suppressed_tap_recent(6100) && s.suppressed_tap_recent(6450),
          "PR2: suppressed tap recent within [0,350]ms window");
    check(!s.suppressed_tap_recent(6451) && !s.suppressed_tap_recent(6000),
          "PR2: suppressed tap expires after 350ms / before it happened");
    s.reset();
    check(s.suppressed_tap_recent(6200) && !s.is_active(),
          "PR2: reset() preserves suppressed-tap timestamp, clears mode");

    TypedHistory h;
    h.record_key(KEY_L, false, false);
    h.record_key(KEY_S, false, false);
    check(h.view() == "ls", "PR2: normal keys recorded");
    h.record_key(KEY_R, false, true);
    check(h.empty(), "PR2: Ctrl+R clears TypedHistory (reverse-search prompt)");
    h.record_key(KEY_C, false, true);
    check(h.empty(), "PR2: Ctrl+C clears stale TypedHistory");
    h.record_key(KEY_H, false, false);
    h.record_key(KEY_I, false, false);
    h.record_key(KEY_B, false, true); // Alt+B: cursor motion chord
    check(h.empty(), "PR2: Alt+B (motion chord) clears stale TypedHistory");
    h.record_key(KEY_H, false, false);
    h.record_key(KEY_I, false, false);
    h.record_key(KEY_BACKSPACE, false, true, true); // Ctrl+Bksp
    check(h.empty() && !h.context_known(), "PR2: Ctrl+Bksp pops word from TypedHistory");
    h.record_key(KEY_H, false, false);
    h.record_key(KEY_I, false, false);
    h.record_key(KEY_H, false, true, true); // Ctrl+H = Backspace
    check(h.view() == "h", "PR2: Ctrl+H pops one char from TypedHistory");
    h.record_key(KEY_M, false, true, true); // Ctrl+M = Enter
    check(h.view() == "h\n", "PR2: Ctrl+M pushes newline into TypedHistory");
    check(auto_shift(h), "PR2: Ctrl+M newline tail auto-shifts like Enter");
    h.record_key(KEY_H, false, true, true);
    h.record_key(KEY_I, false, true, true); // Ctrl+I = Tab
    check(h.empty(), "PR2: Ctrl+I (Tab) clears TypedHistory");
    h.record_key(KEY_H, false, false);
    h.record_key(KEY_I, false, false);
    h.record_key(KEY_J, false, true, true); // Ctrl+J = Enter
    check(h.view() == "hi\n", "PR2: Ctrl+J pushes newline into TypedHistory");
    h.record_key(KEY_N, false, true); // Ctrl+N: next-history motion chord (any mod)
    check(h.empty(), "PR2: Ctrl+N clears TypedHistory");
    for (char c : std::string("hi there")) { uint16_t code = 0; bool sh = false;
        deckglide::osk::ascii_to_key(c, code, sh); h.record_key(code, sh); }
    h.record_key(KEY_BACKSPACE, false, true); // Alt+Bksp (ctrl=false)
    check(h.view() == "hi ", "PR2: Alt+Bksp pops word from TypedHistory");
    h.record_key(KEY_ENTER, false, true, true); // Ctrl+Enter
    check(h.empty(), "PR2: Ctrl+Enter clears TypedHistory");
    h.record_key(KEY_A, false, false);
    h.record_key(KEY_B, false, true);
    check(h.empty(), "PR2: Alt+B clears after Ctrl+H/M/J sequence");
    h.record_key(KEY_A, false, false);
    h.record_key(KEY_B, false, false);
    h.record_key(KEY_Y, false, true, true); // Ctrl+Y yank: unknown text inserted
    check(h.empty(), "PR2: Ctrl+Y clears history (yanked text unknown)");
    h.record_key(KEY_A, false, false);
    h.record_key(KEY_D, false, true); // Alt+D delete-word forward
    check(h.empty(), "PR2: Alt+D clears history");

    auto idle_bar = compute_idle_macro_bar();
    check(idle_bar.size() == 7 && idle_bar[6].action == BarAction::WORD_DELETE && idle_bar[1].action == BarAction::MACRO_CTRL_C,
          "PR2: idle macro bar trails with persistent word-delete (pinned right) + 6 terminal quick-pills");
    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    compute_layout(1280, 360, true, lp, rp, gx, gy, gw, gh);
    auto split_idle = compute_bar_rects(idle_bar, 1280, true, lp.x, lp.w, rp.x, rp.w);
    check(split_idle.size() == 7 &&
          split_idle[0].x >= lp.x && (split_idle[2].x + split_idle[2].w) <= (lp.x + lp.w) &&
          split_idle[3].x >= rp.x && (split_idle[5].x + split_idle[5].w) <= (rp.x + rp.w) &&
          split_idle[6].x > split_idle[5].x && split_idle[6].x + split_idle[6].w >= rp.x + rp.w - 11.0 &&
          split_idle[6].x + split_idle[6].w <= rp.x + rp.w + 1.0,
          "PR2: Split Mode distributes idle pills; word-delete pinned to right panel far edge");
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

    // Verify 268px compact layout keeps >= 41.5px tall keycaps and zero overlap with SmartBar
    PanelRect lp{}, rp{};
    double gx = 0, gy = 0, gw = 0, gh = 0;
    auto keys = compute_layout(1280, 268, false, lp, rp, gx, gy, gw, gh);
    auto bar = compute_bar_rects(compute_idle_macro_bar(), 1280, false, 0, 0, 0, 0, 268);
    check(!keys.empty() && keys[0].h >= 41.5, "PR4: 268px layout preserves >= 42px tall keycaps");
    check(!bar.empty() && (bar[0].y + bar[0].h) < gy,
          "PR4: compact SmartBar pills (5..29px) never overlap Row 0 keys (y >= 34px)");
    check(hit_bar_rects(bar, bar[0].x + 5.0, gy + 1.0, gy) == -1,
          "PR4: compact pill hit tolerance stops above Row 0 (no 1px steal)");
    check(hit_bar_rects(bar, bar[0].x + 5.0, gy - 2.0, gy) == 0,
          "PR4: compact pill still tappable just above Row 0");
    {
        auto tiny = compute_layout(100, 50, false, lp, rp, gx, gy, gw, gh);
        bool nonneg = gw >= 0.0 && gh >= 0.0;
        for (const auto& k : tiny) nonneg = nonneg && k.w >= 0.0 && k.h >= 0.0;
        check(nonneg, "PR4: tiny-surface layout never yields negative key geometry");
        check(lp.w >= 0.0 && lp.h >= 0.0 && rp.w >= 0.0 && rp.h >= 0.0,
              "PR4: tiny-surface layout never yields negative panel geometry");
        auto tiny2 = compute_layout(1280, 0, true, lp, rp, gx, gy, gw, gh);
        check(lp.h >= 0.0 && rp.h >= 0.0 && lp.w >= 0.0 && rp.w >= 0.0,
              "PR4: zero-height split layout panels stay non-negative");
        {
            auto tiny3 = compute_layout(0, 0, false, lp, rp, gx, gy, gw, gh);
            bool inside = true;
            for (const auto& k : tiny3)
                inside = inside && k.x >= 0.0 && k.y >= 0.0 && k.x + k.w <= 0.0 + 1.0 && k.y + k.h <= 0.0 + 1.0 + 34.0;
            check(inside, "PR4: zero-size layout keys stay within degenerate bounds");
            auto tiny4 = compute_layout(1280, 0, false, lp, rp, gx, gy, gw, gh);
            bool inside2 = true;
            for (const auto& k : tiny4) inside2 = inside2 && k.y + k.h <= 34.0 + 1.0;
            check(inside2, "PR4: zero-height layout keys do not extend below grid top + tolerance");
            auto tiny5 = compute_layout(500, 0, true, lp, rp, gx, gy, gw, gh);
            bool inside3 = true;
            for (const auto& k : tiny5) inside3 = inside3 && k.y + k.h <= 1.0 && k.x >= 0.0;
            check(inside3, "PR4: zero-height split keys stay within surface bounds");
        }
    }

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

    // 4. WordDeleteRepeater (SmartBar word-pill touch hold): silent through
    //    the 320ms gate, then one word delete every 180ms while held.
    WordDeleteRepeater wrep;
    check(!wrep.update(true, 1000), "PR5: word-pill hold silent on press (arm only)");
    check(!wrep.update(true, 1319), "PR5: word-pill hold silent before 320ms gate");
    check(wrep.update(true, 1320), "PR5: word-pill first repeat fires at 320ms");
    check(!wrep.update(true, 1499), "PR5: word-pill next repeat not before 180ms interval");
    check(wrep.update(true, 1500), "PR5: word-pill second repeat fires at +180ms");
    check(wrep.update(true, 2000), "PR5: word-pill hold keeps repeating while held");
    check(!wrep.update(false, 2100), "PR5: word-pill release emits nothing and resets");
    check(!wrep.holding, "PR5: word-pill repeater cleared on release");
    check(!wrep.update(true, 3000), "PR5: word-pill re-press re-arms (silent)");
    check(!wrep.update(true, 3319), "PR5: word-pill re-press pays full 320ms gate again");
    check(wrep.update(true, 3320), "PR5: word-pill re-press fires after the gate");
    wrep.reset();
    check(!wrep.update(true, 5000) && !wrep.update(true, 5319),
          "PR5: word-pill reset() re-arms the full delay");
}


void test_pr6_gamescope_xcb_loader_and_steam_mode() {
    using namespace deckglide::osk;

    // 1. Live dlopen probe of libxcb.so.1 & libxcb-shape.so.0 runtime symbols.
    //    Only a test failure if the libraries are actually present on this
    //    host (otherwise the probe legitimately cannot succeed).
    {
        const bool shape_present =
            std::filesystem::exists("/usr/lib/libxcb-shape.so.0") ||
            std::filesystem::exists("/usr/lib64/libxcb-shape.so.0") ||
            std::filesystem::exists("/usr/lib/x86_64-linux-gnu/libxcb-shape.so.0");
        if (shape_present) {
            check(GamescopeX11Backend::probe_xcb_runtime(),
                  "PR6: GamescopeX11Backend resolves libxcb.so.1 + libxcb-shape.so.0 via dlopen");
        } else {
            check(true, "PR6: XCB probe skipped (libxcb-shape absent on test host)");
        }
    }

    // One-sided panel geometry must be a no-op (not a crash) when inactive.
    {
        GamescopeX11Backend inactive;
        check(!inactive.is_active() &&
                  !inactive.set_panel_geometry(true, 640, 360, 268, true, false),
              "PR6: set_panel_geometry no-ops on inactive X11 backend");
        check(GamescopeX11Backend::clamp_size(-1.0) == 0 &&
                  GamescopeX11Backend::clamp_size(70000.0) == 65535 &&
                  GamescopeX11Backend::clamp_size(std::numeric_limits<double>::infinity()) == 65535 &&
                  GamescopeX11Backend::clamp_size(std::nan("")) == 0,
              "PR6: clamp_size saturates incl. infinities, NaN -> 0");
        check(GamescopeX11Backend::clamp_coord(std::numeric_limits<double>::infinity()) == 32767 &&
                  GamescopeX11Backend::clamp_coord(-std::numeric_limits<double>::infinity()) == -32768,
              "PR6: clamp_coord saturates infinities");
        check(GamescopeX11Backend::clamp_coord(40000.0) == 32767 &&
                  GamescopeX11Backend::clamp_coord(-40000.0) == -32768 &&
                  GamescopeX11Backend::clamp_coord(std::nan("")) == 0,
              "PR6: clamp_coord saturates incl. infinities, NaN -> 0");
    }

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

    // Invalid steam_mode retains previous with warning; steam_mode wins over
    // auto_pause_steam regardless of file order.
    {
        deckglide::Config prevm;
        prevm.steam_mode = "osk_only";
        prevm.auto_pause_steam = false;
        { std::ofstream out(tmp_cfg); out << "[General]\nsteam_mode = bogus\n"; }
        auto c3 = deckglide::load_config(tmp_cfg, &prevm);
        check(c3.steam_mode == "osk_only" && !c3.auto_pause_steam,
              "PR6: invalid steam_mode retains previous on reload");
        { std::ofstream out(tmp_cfg); out << "[General]\nsteam_mode = yield\nauto_pause_steam = false\n"; }
        auto c4 = deckglide::load_config(tmp_cfg, &prevm);
        check(c4.steam_mode == "yield" && c4.auto_pause_steam,
              "PR6: steam_mode is authoritative over auto_pause_steam regardless of order");
    }

    std::error_code ec;
    std::filesystem::remove(tmp_cfg, ec);
}

void test_cmd_retry_queue() {
    using namespace deckglide::osk;
    auto mk = [](uint16_t code, bool shifted = false) {
        PendingCmd p;
        p.cmd.type = deckglide::OskCmdType::KEY_TAP;
        p.cmd.code = code;
        p.history = PendingHistory::RecordKey;
        p.shifted = shifted;
        return p;
    };

    // 1. While the link is down nothing delivers and no history is recorded;
    //    after reconnect the queue drains in order, history exactly once.
    {
        CmdRetryQueue q;
        TypedHistory h;
        bool link_up = false;
        std::vector<uint16_t> sent;
        auto send = [&](const deckglide::OskCommand& c) {
            if (!link_up) return false;
            sent.push_back(c.code);
            return true;
        };
        auto apply = [&](const PendingCmd& p) {
            if (p.history == PendingHistory::RecordKey)
                h.record_key(p.cmd.code, p.shifted, p.non_shift, p.ctrl);
            else if (p.history == PendingHistory::PopWord)
                h.pop_word();
        };
        q.push(mk(KEY_H, true));
        q.push(mk(KEY_I));
        check(flush_pending_cmds(q, send, apply) == 0 && h.empty() && sent.empty(),
              "retry queue: no delivery or history while link is down");
        link_up = true;
        check(flush_pending_cmds(q, send, apply) == 2 &&
                  sent == std::vector<uint16_t>{KEY_H, KEY_I} && h.view() == "Hi",
              "retry queue: in-order delivery after reconnect, history applied once");
        check(flush_pending_cmds(q, send, apply) == 0 && h.view() == "Hi",
              "retry queue: second flush does not re-apply history");
    }

    // 2. Flush stops at the first failure; a newer key queued behind the
    //    stuck head is delivered only after it (ordering preserved).
    {
        CmdRetryQueue q;
        TypedHistory h;
        int budget = 0; // successful sends remaining before the link drops
        std::vector<uint16_t> sent;
        auto send = [&](const deckglide::OskCommand& c) {
            if (budget <= 0) return false;
            --budget;
            sent.push_back(c.code);
            return true;
        };
        auto apply = [&](const PendingCmd& p) { h.record_key(p.cmd.code, p.shifted, p.non_shift, p.ctrl); };
        q.push(mk(KEY_A));
        q.push(mk(KEY_B));
        budget = 1;
        check(flush_pending_cmds(q, send, apply) == 1 && q.size() == 1 && h.view() == "a",
              "retry queue: flush stops at first failure, head stays queued");
        q.push(mk(KEY_C)); // typed while link still down: waits behind KEY_B
        check(flush_pending_cmds(q, send, apply) == 0 && h.view() == "a",
              "retry queue: newer key not delivered ahead of stuck head");
        budget = 8;
        check(flush_pending_cmds(q, send, apply) == 2 &&
                  sent == std::vector<uint16_t>{KEY_A, KEY_B, KEY_C} && h.view() == "abc",
              "retry queue: backlog drains in original order after reconnect");
    }

    // 3. Typed-then-backspaced sequence stays consistent when delivered late.
    {
        CmdRetryQueue q;
        TypedHistory h;
        std::vector<uint16_t> sent;
        auto send = [&](const deckglide::OskCommand& c) { sent.push_back(c.code); return true; };
        auto apply = [&](const PendingCmd& p) { h.record_key(p.cmd.code, p.shifted, p.non_shift, p.ctrl); };
        q.push(mk(KEY_X));
        q.push(mk(KEY_Y));
        q.push(mk(KEY_BACKSPACE));
        check(flush_pending_cmds(q, send, apply, 2) == 2 && q.size() == 1 && h.view() == "xy",
              "retry queue: max_deliver caps one flush");
        check(flush_pending_cmds(q, send, apply) == 1 && h.view() == "x",
              "retry queue: late backspace pops the right character");
    }

    // 4. Deferred WORD_DELETE pops history only on delivery, in queue order.
    {
        CmdRetryQueue q;
        TypedHistory h;
        bool link_up = false;
        auto send = [&](const deckglide::OskCommand&) { return link_up; };
        auto apply = [&](const PendingCmd& p) {
            if (p.history == PendingHistory::RecordKey)
                h.record_key(p.cmd.code, p.shifted, p.non_shift, p.ctrl);
            else if (p.history == PendingHistory::PopWord)
                h.pop_word();
        };
        for (uint16_t c : {KEY_H, KEY_I, KEY_SPACE, KEY_T, KEY_H, KEY_E, KEY_R, KEY_E})
            q.push(mk(c));
        PendingCmd wd;
        wd.cmd.type = deckglide::OskCmdType::WORD_DELETE;
        wd.history = PendingHistory::PopWord;
        q.push(wd);
        check(flush_pending_cmds(q, send, apply) == 0 && h.empty(),
              "retry queue: WORD_DELETE deferred while link is down");
        link_up = true;
        check(flush_pending_cmds(q, send, apply) == 9 && h.view() == "hi ",
              "retry queue: WORD_DELETE pops word at delivery time");
    }

    // 5. Overflow drops the oldest entries and counts them.
    {
        CmdRetryQueue q;
        for (uint32_t i = 1; i <= CmdRetryQueue::kCapacity + 2; ++i) {
            PendingCmd p;
            p.cmd.code = static_cast<uint16_t>(i);
            q.push(p);
        }
        check(q.size() == CmdRetryQueue::kCapacity && q.dropped() == 2 && q.front().cmd.code == 3,
              "retry queue: overflow drops oldest, counts drops");
    }

    // 6. Shadow history: delivered + queued effects in order, so readers
    //    (auto-correct etc.) decide against the text as it will land.
    {
        TypedHistory base;
        base.record_key(KEY_T, false);
        base.record_key(KEY_E, false);
        CmdRetryQueue q;
        PendingCmd h;
        h.cmd.type = deckglide::OskCmdType::KEY_TAP;
        h.cmd.code = KEY_H;
        h.history = PendingHistory::RecordKey;
        q.push(h);
        const TypedHistory shadow = history_with_pending(base, q);
        check(shadow.view() == "teh" && shadow.current_word() == "teh" && base.view() == "te",
              "shadow history: queued letters applied in order, base untouched");
        PendingCmd wd;
        wd.cmd.type = deckglide::OskCmdType::WORD_DELETE;
        wd.history = PendingHistory::PopWord;
        q.push(wd);
        check(history_with_pending(base, q).empty(),
              "shadow history: queued WORD_DELETE pops the shadow word");
    }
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
    test_brightness_tracker();
    test_steam_watcher();
    test_double_tap_detector();
    test_hold_both_detector();
    test_config_hardening();
    test_pr1_mmap_dictionary_zero_anon();
    test_pr2_mod_latch_and_terminal_chords();
    test_pr3_pad_filter_voronoi_and_smartbar_reach();
    test_pr4_compact_268px_ghost_and_autodock();
    test_pr5_backspace_curve_and_grip_ipc();
    test_pr6_gamescope_xcb_loader_and_steam_mode();
    test_ipc_edge_drain();
    test_cmd_retry_queue();
    test_uinput_batching();

    std::cout << "Tests passed: " << g_passed << ", failed: " << g_failed << "\n";
    return g_failed == 0 ? 0 : 1;
}

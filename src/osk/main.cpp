// SPDX-License-Identifier: Apache-2.0
#include "../config.hpp"
#include "../osk_ipc.hpp"
#include "cmd_queue.hpp"
#include "gamescope_x11.hpp"
#include "glide.hpp"
#include "layout.hpp"
#include "mod_state.hpp"
#include "pad_filter.hpp"
#include "repeat_curve.hpp"
#include "smart_bar.hpp"

#include <cairo/cairo.h>
#include <wayland-client.h>
#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::atomic<bool> g_running{true};

// CLOCK_BOOTTIME ms (includes suspend time) for OSK suspend-gap detection.
inline int64_t osk_boottime_ms() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}
static_assert(std::atomic<bool>::is_always_lock_free);

void on_signal(int) {
    g_running = false;
}

void install_signals() {
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // Interrupt poll() promptly on SIGINT/SIGTERM
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
}

struct DamageBox {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
    void include_rect(double rx, double ry, double rw, double rh, int max_w, int max_h, int pad = 3) {
        if (rw <= 0.0 || rh <= 0.0) return;
        int nx0 = std::clamp(static_cast<int>(std::floor(rx)) - pad, 0, max_w);
        int ny0 = std::clamp(static_cast<int>(std::floor(ry)) - pad, 0, max_h);
        int nx1 = std::clamp(static_cast<int>(std::ceil(rx + rw)) + pad, 0, max_w);
        int ny1 = std::clamp(static_cast<int>(std::ceil(ry + rh)) + pad, 0, max_h);
        if (nx1 <= nx0 || ny1 <= ny0) return;
        if (empty()) { x0 = nx0; y0 = ny0; x1 = nx1; y1 = ny1; }
        else { x0 = std::min(x0, nx0); y0 = std::min(y0, ny0); x1 = std::max(x1, nx1); y1 = std::max(y1, ny1); }
    }
};

struct ShmBuffer {
    wl_buffer* buffer = nullptr;
    void*      data   = nullptr;
    size_t     size   = 0;
    int        width  = 0;
    int        height = 0;
    bool       busy   = false;

    // Per-buffer static-plate generation & previous dynamic overlay positions (0-byte RssAnon dirty-rect engine)
    uint64_t   plate_gen   = 0;
    bool       had_lpad    = false, had_rpad = false;
    double     prev_lcx    = 0.0,   prev_lcy = 0.0;
    double     prev_rcx    = 0.0,   prev_rcy = 0.0;
    int        prev_lkey   = -1,    prev_rkey = -1;
    int        prev_lbar   = -1,    prev_rbar = -1;
    int        prev_focus  = -1,    prev_flash = -1;
    bool       had_glide   = false;
    DamageBox  prev_glide_dmg{};

    void destroy() {
        if (buffer) { wl_buffer_destroy(buffer); buffer = nullptr; }
        if (data && data != MAP_FAILED) { munmap(data, size); data = nullptr; }
        size = 0;
        width = height = 0;
        busy = false;
        plate_gen = 0;
    }
};

void wl_buf_release(void* data, wl_buffer*) {
    static_cast<ShmBuffer*>(data)->busy = false;
}

const wl_buffer_listener kBufferListener = { wl_buf_release };

bool alloc_shm_buffer(wl_shm* shm, ShmBuffer& sb, int w, int h) {
    sb.destroy();
    if (w <= 0 || h <= 0) return false;
    const int stride = w * 4;
    const size_t size = static_cast<size_t>(stride) * static_cast<size_t>(h);

    int fd = ::memfd_create("deckglide-osk", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (::ftruncate(fd, static_cast<off_t>(size)) < 0) {
        ::close(fd);
        return false;
    }
    void* mem = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        ::close(fd);
        return false;
    }

    wl_shm_pool* pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(size));
    ::close(fd);
    if (!pool) {
        ::munmap(mem, size);
        return false;
    }
    sb.buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!sb.buffer) {
        ::munmap(mem, size);
        return false;
    }

    sb.data = mem;
    sb.size = size;
    sb.width = w;
    sb.height = h;
    sb.busy = false;
    wl_buffer_add_listener(sb.buffer, &kBufferListener, &sb);
    return true;
}

void draw_rounded_rect(cairo_t* cr, double x, double y, double w, double h, double r) {
    constexpr double PI = 3.14159265358979323846;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r,     r, -PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0,       PI / 2);
    cairo_arc(cr, x + r,     y + h - r, r, PI / 2,  PI);
    cairo_arc(cr, x + r,     y + r,     r, PI,      3 * PI / 2);
    cairo_close_path(cr);
}

struct OskApp {
    // Wayland globals
    wl_display*           display     = nullptr;
    wl_registry*          registry    = nullptr;
    wl_compositor*        compositor  = nullptr;
    wl_shm*               shm         = nullptr;
    wl_seat*              seat        = nullptr;
    wl_touch*             touch       = nullptr;
    wl_pointer*           pointer     = nullptr;
    zwlr_layer_shell_v1*  layer_shell = nullptr;
    wl_surface*           surface     = nullptr;
    zwlr_layer_surface_v1* layer_surf = nullptr;
    uint32_t              compositor_ver = 0;
    uint32_t              seat_ver       = 0;

    ShmBuffer buffers[2];
    deckglide::osk::GamescopeX11Backend x11_backend;
    bool use_x11 = false;
    int width  = 1280;
    int height = 268;
    int opacity_mode = 0;
    bool exclusive_zone = true;
    uint64_t plate_gen = 1;
    bool split_mode = false;
    enum class OneHandSide { Off, Left, Right };
    OneHandSide one_hand = OneHandSide::Off;
    int one_hand_w = 640, one_hand_h = 360;
    int full_height = 360; // configured full-width bar height (restored when one-hand off)
    int full_width = 0;  // last compositor-assigned full-mode width (0 = unknown yet)
    bool one_hand_active() const { return one_hand != OneHandSide::Off; }
    double pad_dpi = 1.85;
    double pad_overlap = 0.62;
    double lpad_click_force = 0.06;
    double rpad_click_force = 0.06;
    bool configured = false;
    bool top_anchored = false;
    bool needs_redraw = true;
    Clock::time_point last_render_time{};

    // Pointer hover/drag & touchscreen glide state
    enum class GlideSource : uint8_t { NONE, TOUCH, POINTER, PAD, TRIG_L, TRIG_R };
    double ptr_x = -1, ptr_y = -1;
    bool   ptr_dragging = false;
    int32_t active_touch_id = -1;
    bool   glide_active = false;
    GlideSource glide_source = GlideSource::NONE;
    double glide_len = 0.0;
    int    glide_last_key = -1;
    std::vector<deckglide::osk::Pt> glide_trail;
    deckglide::osk::GlideEngine glide_engine;
    std::vector<std::string> suggestions;
    size_t last_glide_chars = 0; // Length of last committed word + space (for suggestion replacement)
    bool   suggestions_from_prefix = false;
    bool   suggestions_from_preview = false;
    int64_t last_glide_preview_ms = -1;
    deckglide::osk::TypedHistory history;
    deckglide::osk::LastCommit last_commit;
    deckglide::osk::CorrectionUndo correction_undo;
    std::vector<deckglide::osk::BarItem> bar_items;
    std::vector<deckglide::osk::BarRect> bar_rects;

    enum class BarMode : uint8_t { Normal, LayoutStrip, MacroPicker };
    BarMode bar_mode = BarMode::Normal;
    std::array<std::string, 3> macro_ids = {"copy", "sel_all", "paste"};
    int macro_picker_slot = -1;
    static constexpr int64_t kMacroHoldMs = 420;
    int64_t macro_hold_since_ms = -1;
    int macro_hold_slot = -1;
    bool macro_hold_fired = false;

    static int macro_slot_of(deckglide::osk::SpecialKey sp) {
        if (sp == deckglide::osk::SpecialKey::MACRO_1) return 0;
        if (sp == deckglide::osk::SpecialKey::MACRO_2) return 1;
        if (sp == deckglide::osk::SpecialKey::MACRO_3) return 2;
        return -1;
    }

    bool using_v5_rails() const { return !effective_split(); }
    void layout_btn_geom(double& x, double& w) const {
        if (width >= 920) { x = 12.0; w = 104.0; return; }
        const bool rail_on_right = (one_hand == OneHandSide::Left);
        w = 76.0;
        x = rail_on_right ? (static_cast<double>(width) - 10.0 - w) : 10.0;
    }

    // Layout & keyboard state
    std::vector<deckglide::osk::KeyRect> keys;
    deckglide::osk::PanelRect left_panel{}, right_panel{};
    double grid_x = 0, grid_y = 0, grid_w = 0, grid_h = 0;

    int  focus_row = 1;
    int  focus_col = 5;
    deckglide::osk::ModLatch shift_mod;
    deckglide::osk::ModLatch ctrl_mod;
    deckglide::osk::ModLatch alt_mod;
    deckglide::osk::ModLatch meta_mod;
    bool ext_capslock = false;
    bool symbols    = false;
    bool auto_capitalize = true;
    bool auto_shift_override = false;
    bool double_space_period = true;
    int  double_space_ms = 500;
    bool auto_correct = true;
    deckglide::osk::DoubleSpaceTracker double_space;

    static int64_t now_ms_of(Clock::time_point tp) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
    }

    // Replay-aware timestamp: drained batches carry synthetic per-frame
    // times (batch_base + i*4ms) so double-tap/repeat windows behave as if
    // frames arrived continuously, not all within the same real millisecond.
    int64_t replay_now_ms(Clock::time_point tp) const {
        return replaying ? replay_frame_ms_ : now_ms_of(tp);
    }

    // Delivered history + queued effects in order (see smart_bar.hpp).
    deckglide::osk::TypedHistory shadow_history() const {
        return deckglide::osk::history_with_pending(history, cmd_queue);
    }

    // Dual trackpad cursors, click-freeze stabilization, & press-and-glide state
    bool   lpad_active = false, rpad_active = false;
    double lpad_cx = 0, lpad_cy = 0;
    double rpad_cx = 0, rpad_cy = 0;
    int    lpad_key = -1, rpad_key = -1;
    int    lpad_bar = -1, rpad_bar = -1;
    deckglide::osk::PadHoverFilter lpad_filter, rpad_filter;
    uint16_t lpad_prev_force = 0, rpad_prev_force = 0;
    int16_t  lpad_prev_raw_x = 0, lpad_prev_raw_y = 0;
    int16_t  rpad_prev_raw_x = 0, rpad_prev_raw_y = 0;
    bool   lpad_had_press = false, rpad_had_press = false;
    Clock::time_point lpad_press_time{}, rpad_press_time{};
    int    pad_glide_side = -1; // -1 = none, 0 = right pad, 1 = left pad
    bool   pending_lpad_press = false, pending_rpad_press = false; // dual-press same-frame deferral
    int64_t pending_lpad_since_ms_ = -1, pending_rpad_since_ms_ = -1; // boottime stamps (1s dwell cap)
    bool   trig_l_armed = false, trig_r_armed = false; // set by real rising edges; gates re-touch re-begin
    int64_t last_type_ms_ = -1; // last key emission (delivery/enqueue) for idle history invalidation
    bool   pad_glide_locked = false; // Once dragged >= 24px, stays gliding until thumb lifts
    int16_t pad_glide_prev_x = 0, pad_glide_prev_y = 0;
    double pad_glide_cx = 0, pad_glide_cy = 0;
    double pad_glide_vx = 0, pad_glide_vy = 0;

    // Key press visual flash
    int flash_key = -1;
    Clock::time_point flash_until{};

    // Gamepad edge & repeat state
    uint32_t prev_btns = 0;
    bool     first_frame = true;
    bool     replaying = false; // true while processing a multi-frame drained batch (compressed time)
    int64_t  replay_frame_ms_ = 0; // virtual timestamp of the frame being processed during replay
    bool     debug = false; // DECKGLIDE_OSK_DEBUG=1: pad tap path diagnostics
    int      nav_dir_x = 0, nav_dir_y = 0;
    bool     nav_wait_release = false;
    int64_t nav_next_repeat_ms = 0; // replay-aware deadline (latch_ms clock)
    deckglide::osk::BackspaceRepeater bs_repeater;
    // Hold-to-repeat for the on-screen Bksp key (touch/pad/pointer hold):
    // a stationary hold past kTouchBsHoldMs feeds the same accelerated
    // curve as gamepad X; shorter presses stay plain release-taps.
    static constexpr int64_t kTouchBsHoldMs = 320;
    int bksp_key_idx = -1;
    deckglide::osk::BackspaceRepeater touch_bs_repeater;
    int64_t touch_bs_since_ms = -1; // steady-clock ms when Bksp hold began (<0 = none)
    bool touch_bs_fired = false;    // repeats emitted; suppresses release tap
    // Hold-to-repeat for the SmartBar word-delete pill (touch/pointer
    // only): a stationary hold past WordDeleteRepeater's delay keeps
    // deleting words; shorter presses stay plain release-taps handled by
    // activate_bar_item. Mirrors touch_bs_* above.
    deckglide::osk::WordDeleteRepeater touch_word_repeater;
    bool touch_word_fired = false; // repeats emitted; suppresses release tap

    deckglide::OskClient ipc;

    // OSK->daemon commands that failed their immediate send (daemon
    // busy/restarting/reconnect gap), retried in order before newer keys.
    deckglide::osk::CmdRetryQueue cmd_queue;
    bool cmd_drop_logged = false;
    bool cmd_drop_happened_ = false; // set on queue drop; consumed by composite emitters

    bool effective_split() const { return !one_hand_active() && split_mode && width >= 500; }

    void apply_surface_mode(bool commit_now = true) {
        ++plate_gen;
        if (use_x11) {
            // One-sided mode resizes the window itself (not just pad mapping):
            // full width normally, configured panel anchored left/right when
            // one-hand is active. Layout callers rebuild against the new
            // width/height synced here.
            if (x11_backend.set_panel_geometry(one_hand_active(), one_hand_w, one_hand_h,
                                               full_height, one_hand == OneHandSide::Left,
                                               top_anchored)) {
                width  = x11_backend.width();
                height = x11_backend.height();
            } else {
                x11_backend.set_anchor(top_anchored);
            }
            needs_redraw = true;
            return;
        }
        if (!layer_surf) return;
        uint32_t anchor = top_anchored ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                                       : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
        const int zone_h = one_hand_active() ? one_hand_h : full_height;
        const int zone = (exclusive_zone && opacity_mode == 0) ? zone_h : 0;
        // Optimistically adopt the requested geometry so the immediate
        // rebuild_layout() (one-hand cycle / Split) uses the new panel size
        // instead of the stale pre-resize one; layer_configure confirms it.
        if (one_hand_active()) {
            width = one_hand_w;
            height = one_hand_h;
            zwlr_layer_surface_v1_set_size(layer_surf, static_cast<uint32_t>(one_hand_w),
                                           static_cast<uint32_t>(one_hand_h));
            anchor |= (one_hand == OneHandSide::Left
                           ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
                           : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        } else {
            if (full_width > 0) width = full_width;
            height = full_height;
            zwlr_layer_surface_v1_set_size(layer_surf, 0, static_cast<uint32_t>(full_height));
            anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        }
        zwlr_layer_surface_v1_set_anchor(layer_surf, anchor);
        zwlr_layer_surface_v1_set_exclusive_zone(layer_surf, zone);
        if (commit_now) wl_surface_commit(surface);
        needs_redraw = true;
    }

    void cycle_one_hand() {
        one_hand = one_hand == OneHandSide::Off ? OneHandSide::Right
                   : one_hand == OneHandSide::Right ? OneHandSide::Left
                                                     : OneHandSide::Off;
        if (one_hand_active()) split_mode = false; // modes are exclusive; Off returns to Full
        pad_glide_side = -1;
        pad_glide_locked = false;
        active_touch_id = -1;
        ptr_dragging = false;
        glide_active = false;
        glide_source = GlideSource::NONE;
        glide_len = 0.0;
        glide_last_key = -1;
        last_glide_preview_ms = -1;
        if (suggestions_from_preview) {
            suggestions.clear();
            suggestions_from_preview = false;
            refresh_smart_bar();
        }
        glide_trail.clear();
        apply_surface_mode();
        rebuild_layout();
    }

    // Apply (reloaded) config scalars; returns true when geometry-relevant
    // fields changed in the FILE (vs previous cfg snapshot) and the caller
    // must re-apply surface mode + layout. Runtime toggles (1Hand/Split/
    // ghost cycles) are not in the file snapshot, so an unrelated edit
    // must not clobber them.
    bool apply_config(const deckglide::Config& prev, const deckglide::Config& c) {
        bool geom = false;
        const OneHandSide oh = c.osk_one_hand == "left" ? OneHandSide::Left
                               : c.osk_one_hand == "right" ? OneHandSide::Right
                                                           : OneHandSide::Off;
        if (c.osk_opacity_mode != prev.osk_opacity_mode) { opacity_mode = c.osk_opacity_mode; geom = true; }
        if (c.osk_exclusive_zone != prev.osk_exclusive_zone) { exclusive_zone = c.osk_exclusive_zone; geom = true; }
        if (oh != (prev.osk_one_hand == "left" ? OneHandSide::Left
                                              : prev.osk_one_hand == "right" ? OneHandSide::Right
                                                                             : OneHandSide::Off)) {
            one_hand = oh;
            geom = true;
        }
        if (c.osk_split != prev.osk_split) { split_mode = c.osk_split; geom = true; }
        if (c.osk_one_hand_width != prev.osk_one_hand_width) { one_hand_w = c.osk_one_hand_width; geom = true; }
        if (c.osk_one_hand_height != prev.osk_one_hand_height) { one_hand_h = c.osk_one_hand_height; geom = true; }
        if (c.osk_height != prev.osk_height) { full_height = c.osk_height; geom = true; }
        if (one_hand_active()) split_mode = false; // modes are exclusive (Off returns to Full)
        if (c.osk_pad_dpi != prev.osk_pad_dpi) pad_dpi = c.osk_pad_dpi;
        if (c.osk_pad_overlap != prev.osk_pad_overlap) pad_overlap = c.osk_pad_overlap;
        if (c.lpad_click_force != prev.lpad_click_force) lpad_click_force = c.lpad_click_force;
        if (c.rpad_click_force != prev.rpad_click_force) rpad_click_force = c.rpad_click_force;
        if (c.osk_auto_capitalize != prev.osk_auto_capitalize) auto_capitalize = c.osk_auto_capitalize;
        if (c.double_space_period != prev.double_space_period) double_space_period = c.double_space_period;
        if (c.double_space_ms != prev.double_space_ms) double_space_ms = c.double_space_ms;
        if (c.auto_correct != prev.auto_correct) auto_correct = c.auto_correct;
        if (c.osk_macros != prev.osk_macros) {
            macro_ids = deckglide::osk::parse_macro_slots(c.osk_macros);
            ++plate_gen;
            needs_redraw = true;
        }
        return geom;
    }

    bool has_chord_mods() const {
        return ctrl_mod.is_active() || alt_mod.is_active() || meta_mod.is_active();
    }

    bool effective_upper() const {
        if (has_chord_mods()) return shift_mod.is_active();
        return deckglide::osk::is_effective_upper(
            shift_mod.is_active(), shift_mod.is_locked(), auto_capitalize, auto_shift_override,
            shadow_history());
    }

    static bool is_ascii_letter_key(const deckglide::osk::KeyDef* kd) {
        return kd && kd->lower && kd->lower[0] >= 'a' && kd->lower[0] <= 'z' && kd->lower[1] == '\0';
    }

    void toggle_shift(Clock::time_point now) {
        const int64_t ms = replaying ? replay_frame_ms_ : now_ms_of(now);
        const auto hist = shadow_history();
        if (shift_mod.is_locked()) {
            shift_mod.reset();
            auto_shift_override = auto_capitalize && deckglide::osk::auto_shift(hist);
        } else if (!shift_mod.is_active() && auto_capitalize &&
                   !has_chord_mods() && deckglide::osk::auto_shift(hist)) {
            if (auto_shift_override && shift_mod.suppressed_tap_recent(ms)) {
                // Second quick tap while auto-shift is suppressed: Caps Lock.
                // (Previously the first tap reset last_tap_ms, so a keycap
                // double-tap could never reach LOCKED under auto-capitalise.)
                shift_mod.mode = deckglide::osk::ModMode::LOCKED;
                shift_mod.last_suppressed_tap_ms = ms;
                auto_shift_override = false;
            } else {
                // Swallow this tap: suppress auto-shift for one character,
                // but remember it so an immediate second tap can lock.
                shift_mod.last_suppressed_tap_ms = ms;
                auto_shift_override = true;
            }
        } else {
            shift_mod.on_keycap_tap(ms, true);
            auto_shift_override = false;
        }
    }

    // Plain (non-chord) commits: Space, glide words, SmartBar suggestions.
    // Consume every latch so a one-shot Ctrl/Alt/Meta cannot leak past the
    // commit into the next letter (Ctrl+Space must not become Ctrl+letter).
    void consume_all_latches() {
        shift_mod.on_key_emitted();
        ctrl_mod.on_key_emitted();
        alt_mod.on_key_emitted();
        meta_mod.on_key_emitted();
    }

    // Non-printable keys (arrows etc.): chord latches apply and consume
    // (HELD marks chord_used so release is not misread as a tap), but the
    // Shift latch is preserved (Shift+Arrow selection is decided behaviour).
    void consume_chord_latches() {
        ctrl_mod.on_key_emitted();
        alt_mod.on_key_emitted();
        meta_mod.on_key_emitted();
    }

    uint8_t consume_chord_mod_flags(bool shifted, bool is_letter,
                                    bool* intended_shift_out = nullptr) {
        if (intended_shift_out) *intended_shift_out = shifted;
        if (is_letter) ext_capslock = deckglide::osk::read_system_capslock_led();
        bool eff_shift = shifted;
        if (is_letter && ext_capslock) eff_shift = !eff_shift;
        uint8_t flags = eff_shift ? static_cast<uint8_t>(deckglide::OSK_MOD_SHIFT) : uint8_t{0};
        if (ctrl_mod.is_active()) flags |= deckglide::OSK_MOD_CTRL;
        if (alt_mod.is_active())  flags |= deckglide::OSK_MOD_ALT;
        if (meta_mod.is_active()) flags |= deckglide::OSK_MOD_META;
        shift_mod.on_key_emitted();
        ctrl_mod.on_key_emitted();
        alt_mod.on_key_emitted();
        meta_mod.on_key_emitted();
        return flags;
    }

    void refresh_smart_bar() {
        const bool pin_layout = using_v5_rails();
        double lx = 0.0, lw = 0.0;
        if (pin_layout) layout_btn_geom(lx, lw);

        if (bar_mode == BarMode::LayoutStrip) {
            bar_items.clear();
            bar_items.reserve(9);
            if (pin_layout)
                bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::OPEN_LAYOUT, "Layout", {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_FULL,     "Full",     {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_SPLIT,    "Split",    {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_1H_LEFT,  "1H Left",  {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_1H_RIGHT, "1H Right", {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_MOVE,     top_anchored ? "Bottom" : "Top", {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::TOGGLE_GHOST,    "Ghost",    {}});
            if (one_hand_active())
                bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_CLOSE, "Close", {}});
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_DONE,     "Done",     {}});
            bar_rects = deckglide::osk::compute_bar_rects(
                bar_items, width, false, 0, 0, 0, 0, height, false, pin_layout, lx, lw);
            ++plate_gen;
            update_input_region();
            needs_redraw = true;
            return;
        }

        if (bar_mode == BarMode::MacroPicker) {
            bar_items.clear();
            bar_items.reserve(10);
            if (pin_layout)
                bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::OPEN_LAYOUT, "Layout", {}});
            for (const auto& m : deckglide::osk::macro_catalog()) {
                bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::MACRO_PICK, m.label, m.id});
            }
            bar_items.push_back({deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::LAYOUT_DONE, "Done", {}});
            bar_rects = deckglide::osk::compute_bar_rects(
                bar_items, width, false, 0, 0, 0, 0, height, false, pin_layout, lx, lw);
            ++plate_gen;
            update_input_region();
            needs_redraw = true;
            return;
        }

        bar_items = deckglide::osk::compute_smart_bar(shadow_history(), suggestions, last_commit, correction_undo);
        // compute_smart_bar always yields at least the persistent WORD_DELETE
        // pill; a lone "del word" means no typing context, so fall back to the
        // idle quick bar. In v5 side-rail modes the Left Macro Rail already
        // holds Copy / Sel All / Paste, so the idle bar omits duplicates.
        if (bar_items.size() == 1 && bar_items[0].action == deckglide::osk::BarAction::WORD_DELETE) {
            if (pin_layout) {
                bar_items = {
                    {deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::MACRO_TAB,    "Tab",      {}},
                    {deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::MACRO_SLASH,  "/",        {}},
                    {deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::MACRO_TILDE,  "~",        {}},
                    {deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::TOGGLE_GHOST, "Ghost",    {}},
                    {deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::WORD_DELETE,  "del word", {}},
                };
            } else {
                bar_items = deckglide::osk::compute_idle_macro_bar();
            }
        }
        if (pin_layout) {
            bar_items.insert(bar_items.begin(),
                {deckglide::osk::BarKind::ACTION, deckglide::osk::BarAction::OPEN_LAYOUT, "Layout", {}});
        }
        bar_rects = deckglide::osk::compute_bar_rects(
            bar_items, width, effective_split(),
            left_panel.x, left_panel.w, right_panel.x, right_panel.w, height, false,
            pin_layout, lx, lw);
        ++plate_gen;
        update_input_region();
        needs_redraw = true;
    }

    void clear_suggestions() {
        if (!suggestions.empty() || last_glide_chars != 0 || suggestions_from_prefix) {
            suggestions.clear();
            last_glide_chars = 0;
            suggestions_from_prefix = false;
        }
        refresh_smart_bar();
    }

    void update_prefix_suggestions() {
        const auto hist = shadow_history();
        const std::string partial(hist.current_word());
        if (partial.size() >= 2) {
            std::string lower = partial;
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            suggestions = glide_engine.prefix_complete(lower, 3);
            suggestions_from_prefix = !suggestions.empty();
            last_glide_chars = suggestions_from_prefix ? partial.size() : 0;
        } else if (suggestions_from_prefix) {
            suggestions.clear();
            last_glide_chars = 0;
            suggestions_from_prefix = false;
        }
    }

    void rebuild_layout() {
        const bool rail_on_right = (one_hand == OneHandSide::Left);
        keys = deckglide::osk::compute_layout(width, height, effective_split(), left_panel, right_panel,
                                              grid_x, grid_y, grid_w, grid_h, rail_on_right);
        bksp_key_idx = -1;
        for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
            if (keys[i].def && keys[i].def->code == KEY_BACKSPACE &&
                keys[i].def->special == deckglide::osk::SpecialKey::NONE) {
                bksp_key_idx = i;
                break;
            }
        }
        glide_engine.update_key_centers(keys);
        refresh_smart_bar();
    }

    void update_input_region() {
        if (use_x11) {
            x11_backend.update_input_region(effective_split(), left_panel, right_panel);
            return;
        }
        if (!compositor || !surface) return;
        wl_region* reg = wl_compositor_create_region(compositor);
        if (!reg) return;
        if (effective_split()) {
            wl_region_add(reg, static_cast<int32_t>(left_panel.x), static_cast<int32_t>(left_panel.y),
                          static_cast<int32_t>(left_panel.w), static_cast<int32_t>(left_panel.h));
            wl_region_add(reg, static_cast<int32_t>(right_panel.x), static_cast<int32_t>(right_panel.y),
                          static_cast<int32_t>(right_panel.w), static_cast<int32_t>(right_panel.h));
        } else {
            wl_region_add(reg, 0, 0, width, height);
        }
        wl_surface_set_input_region(surface, reg);
        wl_region_destroy(reg);
    }

    size_t type_word(const std::string& word, bool capitalize_first, bool all_caps) {
        double_space.reset();
        const auto hist = shadow_history();
        size_t emitted = deckglide::osk::emit_word_with_space(
            word, capitalize_first, all_caps, hist,
            [this](uint16_t code, bool shifted) { return !send_key(code, shifted); });
        last_glide_chars = cmd_drop_happened_ ? 0 : emitted;
        return emitted;
    }

    int hit_bar(double x, double y) const {
        return deckglide::osk::hit_bar_rects(bar_rects, x, y, grid_y);
    }

    void activate_bar_item(int idx, uint8_t haptic_pad, bool emit_haptic) {
        if (idx < 0 || idx >= static_cast<int>(bar_items.size())) return;
        const auto item = bar_items[idx]; // Copy since actions mutate bar_items
        if (emit_haptic) send_haptic(haptic_pad, 500); // Crisp haptic tick on pill press

        if (item.kind == deckglide::osk::BarKind::WORD) {
            flush_cmd_queue(0); // drop stale entries before counting from shadow
            if (cmd_drop_happened_) {
                // Stale entries were dropped (counts zeroed): abort rather than
                // inserting the word on top of the unreplaced glide text.
                cmd_drop_happened_ = false;
                refresh_smart_bar();
                return;
            }
            cmd_drop_happened_ = false;
            const auto hist = shadow_history();
            bool cap = false;
            bool all_caps = shift_mod.is_locked();
            size_t del_count = last_glide_chars;
            std::string prev_text;
            if (suggestions_from_prefix) {
                const std::string partial(hist.current_word());
                prev_text = partial;
                del_count = partial.size();
                if (!partial.empty() && std::isupper(static_cast<unsigned char>(partial[0]))) {
                    cap = true;
                }
                if (partial.size() > 1) {
                    bool all_up = true;
                    for (char ch : partial) {
                        if (!std::isupper(static_cast<unsigned char>(ch))) { all_up = false; break; }
                    }
                    if (all_up) all_caps = true;
                }
            } else if (del_count > 0 && del_count <= hist.size()) {
                auto v = hist.view();
                prev_text = std::string(v.substr(v.size() - del_count));
            }
            for (size_t i = 0; i < del_count; ++i) {
                if (send_key(KEY_BACKSPACE, false)) {
                    // Queue dropped mid-composite: abort (counts cleared in enqueue)
                    cmd_drop_happened_ = false;
                    refresh_smart_bar();
                    return;
                }
            }
            if (!suggestions_from_prefix) {
                std::string prev_word = prev_text;
                while (!prev_word.empty() && std::isspace(static_cast<unsigned char>(prev_word.back()))) {
                    prev_word.pop_back();
                }
                if (!prev_word.empty()) {
                    cap = std::isupper(static_cast<unsigned char>(prev_word[0])) != 0;
                    if (prev_word.size() > 1) {
                        bool all_up = true;
                        for (char ch : prev_word) {
                            if (!std::isupper(static_cast<unsigned char>(ch))) { all_up = false; break; }
                        }
                        if (all_up) all_caps = true;
                    }
                } else {
                    cap = effective_upper();
                }
            }
            ext_capslock = deckglide::osk::read_system_capslock_led();
            const size_t emitted = type_word(item.payload, cap, all_caps);
            if (cmd_drop_happened_) {
                cmd_drop_happened_ = false;
                last_commit = {};
            } else {
                last_commit = {true, emitted, std::move(prev_text)};
            }
            correction_undo = {};
            consume_all_latches();
            auto_shift_override = false;
            // Clear suggestion bar & stale replacement count so a second tap cannot eat text
            suggestions.clear();
            last_glide_chars = 0;
            suggestions_from_prefix = false;
        } else if (item.kind == deckglide::osk::BarKind::ACTION &&
                   item.action == deckglide::osk::BarAction::KEEP_ORIGINAL) {
            // Undo counts assume the field ends with the corrected text; while
            // commands are queued that no longer holds. Skip (bar refreshes
            // after the queue flushes at the top of the main loop).
            if (correction_undo.active && cmd_queue.empty()) {
                cmd_drop_happened_ = false;
                bool aborted = false;
                for (size_t i = 0; i < correction_undo.replaced_len; ++i) {
                    if (send_key(KEY_BACKSPACE, false)) { aborted = true; break; }
                }
                if (aborted) { cmd_drop_happened_ = false; refresh_smart_bar(); return; }
                const std::string orig = correction_undo.original;
                correction_undo = {};
                // Auto-learn kept word so future sessions don't re-correct it.
                glide_engine.learn_word(orig, deckglide::osk::GlideEngine::default_user_words_path());
                ext_capslock = deckglide::osk::read_system_capslock_led();
                consume_all_latches();
                type_word(orig, false, false);
                last_glide_chars = 0;
            }
        } else if (item.kind == deckglide::osk::BarKind::ACTION &&
                   item.action == deckglide::osk::BarAction::UNDO_COMMIT) {
            if (last_commit.active && cmd_queue.empty()) {
                cmd_drop_happened_ = false;
                ext_capslock = deckglide::osk::read_system_capslock_led();
                consume_all_latches();
                double_space.reset();
                deckglide::osk::apply_commit_undo(
                    last_commit, [this](uint16_t code, bool shifted) { return !send_key(code, shifted); });
                suggestions.clear();
                last_glide_chars = 0;
                suggestions_from_prefix = false;
                update_prefix_suggestions();
            }
        } else if (item.kind == deckglide::osk::BarKind::ACTION &&
                   item.action == deckglide::osk::BarAction::WORD_DELETE) {
            consume_all_latches();
            send_word_delete(); // history pop rides the delivery (immediate or queued)
            double_space.reset();
            correction_undo = {};
            last_commit = {};
            suggestions.clear();
            last_glide_chars = 0;
            suggestions_from_prefix = false;
            update_prefix_suggestions();
        } else if (item.kind == deckglide::osk::BarKind::ACTION) {
            switch (item.action) {
                case deckglide::osk::BarAction::OPEN_LAYOUT:
                    bar_mode = (bar_mode == BarMode::LayoutStrip) ? BarMode::Normal : BarMode::LayoutStrip;
                    macro_picker_slot = -1;
                    refresh_smart_bar();
                    return;
                case deckglide::osk::BarAction::LAYOUT_DONE:
                    bar_mode = BarMode::Normal;
                    macro_picker_slot = -1;
                    refresh_smart_bar();
                    return;
                case deckglide::osk::BarAction::LAYOUT_FULL:
                    bar_mode = BarMode::Normal;
                    cancel_all_gestures();
                    one_hand = OneHandSide::Off;
                    split_mode = false;
                    apply_surface_mode();
                    rebuild_layout();
                    return;
                case deckglide::osk::BarAction::LAYOUT_SPLIT:
                    bar_mode = BarMode::Normal;
                    cancel_all_gestures();
                    one_hand = OneHandSide::Off;
                    split_mode = true;
                    apply_surface_mode();
                    rebuild_layout();
                    return;
                case deckglide::osk::BarAction::LAYOUT_1H_LEFT:
                    bar_mode = BarMode::Normal;
                    cancel_all_gestures();
                    split_mode = false;
                    one_hand = OneHandSide::Left;
                    apply_surface_mode();
                    rebuild_layout();
                    return;
                case deckglide::osk::BarAction::LAYOUT_1H_RIGHT:
                    bar_mode = BarMode::Normal;
                    cancel_all_gestures();
                    split_mode = false;
                    one_hand = OneHandSide::Right;
                    apply_surface_mode();
                    rebuild_layout();
                    return;
                case deckglide::osk::BarAction::LAYOUT_MOVE:
                    toggle_anchor();
                    refresh_smart_bar();
                    return;
                case deckglide::osk::BarAction::LAYOUT_CLOSE:
                    std::cerr << "[deckglide-osk] closing: Layout strip Close\n";
                    g_running = false;
                    return;
                case deckglide::osk::BarAction::MACRO_PICK:
                    if (macro_picker_slot >= 0 && macro_picker_slot < 3 && !item.payload.empty()) {
                        const auto& m = deckglide::osk::find_macro_by_id(item.payload);
                        macro_ids[static_cast<size_t>(macro_picker_slot)] = m.id;
                        deckglide::persist_config_key(
                            deckglide::default_config_path(), "osk_macros",
                            deckglide::osk::join_macro_slots(macro_ids));
                    }
                    bar_mode = BarMode::Normal;
                    macro_picker_slot = -1;
                    refresh_smart_bar();
                    return;
                case deckglide::osk::BarAction::MACRO_TAB:
                    consume_all_latches();
                    send_key_flags(KEY_TAB, 0);
                    break;
                case deckglide::osk::BarAction::MACRO_CTRL_C:
                    consume_all_latches();
                    send_key_flags(KEY_C, deckglide::OSK_MOD_CTRL);
                    break;
                case deckglide::osk::BarAction::MACRO_CTRL_R:
                    consume_all_latches();
                    send_key_flags(KEY_R, deckglide::OSK_MOD_CTRL);
                    break;
                case deckglide::osk::BarAction::MACRO_PASTE:
                    if (ctrl_mod.is_active()) {
                        ctrl_mod.on_key_emitted();
                        send_key_flags(KEY_V, deckglide::OSK_MOD_CTRL);
                    } else {
                        send_key_flags(KEY_V, deckglide::OSK_MOD_CTRL | deckglide::OSK_MOD_SHIFT);
                    }
                    alt_mod.on_key_emitted();
                    meta_mod.on_key_emitted();
                    shift_mod.on_key_emitted();
                    break;
                case deckglide::osk::BarAction::MACRO_SLASH:
                    consume_all_latches();
                    send_key(KEY_SLASH, false);
                    break;
                case deckglide::osk::BarAction::MACRO_TILDE:
                    consume_all_latches();
                    send_key(KEY_GRAVE, true);
                    break;
                case deckglide::osk::BarAction::TOGGLE_GHOST:
                    cycle_opacity_mode();
                    break;
                default:
                    break;
            }
        }
        refresh_smart_bar();
    }

    // Returns false when another source owns the active glide; callers must
    // not latch per-source state (e.g. pad_glide_side) on failure.
    bool begin_glide(double x, double y, GlideSource src) {
        if (debug) std::cerr << "[oskdbg] begin_glide src=" << (int)src << " x=" << x << " y=" << y << "\n";
        if (glide_active && glide_source != src) return false;
        glide_trail.clear();
        glide_trail.push_back({x, y});
        glide_len = 0.0;
        glide_active = true;
        glide_source = src;
        glide_last_key = deckglide::osk::hit_test(keys, x, y);
        touch_bs_repeater = deckglide::osk::BackspaceRepeater{};
        touch_bs_since_ms = -1;
        touch_bs_fired = false;
        touch_word_repeater.reset();
        touch_word_fired = false;
        macro_hold_since_ms = -1;
        macro_hold_slot = -1;
        macro_hold_fired = false;
        return true;
    }

    void update_glide(double x, double y, GlideSource src, uint8_t haptic_pad = 0) {
        if (!glide_active || glide_source != src || glide_trail.empty()) return;
        const auto& prev = glide_trail.back();
        double d = std::hypot(x - prev.x, y - prev.y);
        if (d < 3.0) return;
        glide_len += d;
        if (glide_trail.size() >= 2048) {
            // Decimate in place (keep every second point) rather than
            // truncating, so very long swipes retain their endpoint shape.
            size_t w = 0;
            for (size_t i = 0; i < glide_trail.size(); i += 2) glide_trail[w++] = glide_trail[i];
            glide_trail.resize(w);
        }
        glide_trail.push_back({x, y});
        // Resolve hover on every move (not just past 28px): Bksp hold-repeat
        // keys off glide_last_key and must track the finger within 28px too.
        {
            int hit = deckglide::osk::resolve_key_hover(keys, x, y, glide_last_key, grid_y, 2.5);
            if (hit != glide_last_key && hit >= 0) {
                if (glide_len >= 28.0) send_haptic(haptic_pad, 150);
                glide_last_key = hit;
            }
            if (glide_len >= 28.0) {
                needs_redraw = true;
                // Live glide preview: show top candidates while dragging (throttled ~70ms).
                const int64_t pnow = now_ms_of(Clock::now());
                if (last_glide_preview_ms < 0 || pnow - last_glide_preview_ms >= 70) {
                    last_glide_preview_ms = pnow;
                    auto preview = glide_engine.match(glide_trail, 3);
                    if (!preview.empty() && preview != suggestions) {
                        suggestions = std::move(preview);
                        suggestions_from_prefix = false;
                        suggestions_from_preview = true;
                        last_glide_chars = 0;
                        refresh_smart_bar();
                    }
                }
            }
        }
    }

    void cancel_glide(GlideSource src) {
        if (!glide_active || glide_source != src) return;
        glide_active = false;
        glide_source = GlideSource::NONE;
        glide_trail.clear();
        glide_len = 0.0;
        glide_last_key = -1;
        last_glide_preview_ms = -1;
        if (suggestions_from_preview) {
            suggestions.clear();
            suggestions_from_preview = false;
            refresh_smart_bar();
        }
        touch_bs_repeater = deckglide::osk::BackspaceRepeater{};
        touch_bs_since_ms = -1;
        touch_bs_fired = false;
        touch_word_repeater.reset();
        touch_word_fired = false;
        pending_lpad_press = pending_rpad_press = false;
        pending_lpad_since_ms_ = pending_rpad_since_ms_ = -1;
        needs_redraw = true;
    }

    void end_glide(double x, double y, GlideSource src, uint8_t haptic_pad = 0, bool emit_haptic = true) {
        if (debug) std::cerr << "[oskdbg] end_glide src=" << (int)src << " x=" << x << " y=" << y
                             << " len=" << glide_len << " active=" << glide_active << "\n";
        if (!glide_active || glide_source != src) return;
        update_glide(x, y, src, haptic_pad);
        glide_active = false;
        glide_source = GlideSource::NONE;

        if (glide_len < 28.0) {
            // Normal tap: check SmartBar pills first, then Voronoi-snapped keys
            int bar_idx = hit_bar(x, y);
            // Word-pill hold-repeats already deleted during this hold;
            // firing the release tap too would over-delete by one word.
            const bool word_repeat_fired = touch_word_fired && bar_idx >= 0 &&
                bar_idx < static_cast<int>(bar_items.size()) &&
                bar_items[bar_idx].action == deckglide::osk::BarAction::WORD_DELETE;
            if (bar_idx >= 0 && !word_repeat_fired) {
                activate_bar_item(bar_idx, haptic_pad, emit_haptic);
            } else if (bar_idx < 0) {
                int hit = deckglide::osk::resolve_key_hover(keys, x, y, -1, grid_y, 0.0);
                const bool macro_long_fired = macro_hold_fired && hit >= 0 && keys[hit].def &&
                    macro_slot_of(keys[hit].def->special) == macro_hold_slot;
                if (hit >= 0 && !(hit == bksp_key_idx && touch_bs_fired) && !macro_long_fired) {
                    // Bksp hold-repeats / macro long-press picker already fired;
                    // firing the release tap too would over-delete or send the old macro.
                    trigger_key(hit, haptic_pad, emit_haptic);
                }
            }
        } else {
            flush_cmd_queue(0); // drop stale entries before cap/shadow decisions
            // Glide swipe: match top candidate words
            auto matches = glide_engine.match(glide_trail, 3);
            last_glide_preview_ms = -1;
            if (!matches.empty()) {
                suggestions_from_preview = false;
                if (bar_mode != BarMode::Normal) {
                    bar_mode = BarMode::Normal;
                    macro_picker_slot = -1;
                }
                correction_undo = {};
                cmd_drop_happened_ = false;
                suggestions_from_prefix = false;
                suggestions = matches;
                ext_capslock = deckglide::osk::read_system_capslock_led();
                const bool cap = effective_upper();
                const size_t emitted = type_word(matches[0], cap, shift_mod.is_locked());
                if (cmd_drop_happened_) {
                    cmd_drop_happened_ = false;
                    last_commit = {};
                } else {
                    last_commit = {true, emitted, ""};
                }
                consume_all_latches();
                auto_shift_override = false;
                if (emit_haptic) send_haptic(haptic_pad, 0);
            }
        }
        glide_trail.clear();
        glide_len = 0.0;
        glide_last_key = -1;
        last_glide_preview_ms = -1;
        if (suggestions_from_preview) {
            suggestions.clear();
            suggestions_from_preview = false;
            refresh_smart_bar();
        }
        touch_bs_repeater = deckglide::osk::BackspaceRepeater{};
        touch_bs_since_ms = -1;
        touch_bs_fired = false;
        touch_word_repeater.reset();
        touch_word_fired = false;
        macro_hold_since_ms = -1;
        macro_hold_slot = -1;
        macro_hold_fired = false;
        refresh_smart_bar();
    }

    // Main-loop tick for long-pressing a left/inner-rail macro key (420ms)
    // to open the inline SmartBar MacroPicker for that slot.
    void tick_touch_macro_hold() {
        int slot = -1;
        if (glide_active && glide_len < 28.0 && glide_last_key >= 0 &&
            glide_last_key < static_cast<int>(keys.size()) && keys[glide_last_key].def) {
            slot = macro_slot_of(keys[glide_last_key].def->special);
        }
        if (slot < 0) {
            macro_hold_since_ms = -1;
            macro_hold_slot = -1;
            return;
        }
        const int64_t now = now_ms_of(Clock::now());
        if (slot != macro_hold_slot || macro_hold_since_ms < 0) {
            macro_hold_slot = slot;
            macro_hold_since_ms = now;
            return;
        }
        if (!macro_hold_fired && now - macro_hold_since_ms >= kMacroHoldMs) {
            macro_hold_fired = true;
            macro_picker_slot = slot;
            bar_mode = BarMode::MacroPicker;
            send_haptic((glide_source == GlideSource::TRIG_L ||
                         (glide_source == GlideSource::PAD && pad_glide_side == 1)) ? 1 : 0, 420);
            refresh_smart_bar();
        }
    }

    // Main-loop tick for on-screen Bksp hold-to-repeat. Active only while a
    // touch/pad/pointer glide sits stationary on Bksp (len < 28px, so glide
    // swipes starting there are unaffected); after a 320ms hold delay it
    // feeds the shared accelerated curve (char repeats, then WORD_DELETE).
    void tick_touch_backspace() {
        const bool on_bksp = glide_active && bksp_key_idx >= 0 &&
                             glide_last_key == bksp_key_idx && glide_len < 28.0;
        const int64_t now = now_ms_of(Clock::now());
        if (!on_bksp) {
            touch_bs_since_ms = -1;
            if (touch_bs_repeater.holding)
                touch_bs_repeater = deckglide::osk::BackspaceRepeater{};
            return;
        }
        if (touch_bs_since_ms < 0) {
            touch_bs_since_ms = now;
            // Pre-seed the curve so the 320ms hold gate IS the initial delay:
            // the first post-gate update emits stage-1 immediately (no stacking).
            touch_bs_repeater.holding = true;
            touch_bs_repeater.steps = 0;
            touch_bs_repeater.next_ms = now + kTouchBsHoldMs;
            return;
        }
        if (now - touch_bs_since_ms < kTouchBsHoldMs) return;
        const auto step = touch_bs_repeater.update(true, now);
        if (step.emit == deckglide::osk::RepeatEmit::NONE) return;
        touch_bs_fired = true;
        clear_suggestions();
        double_space.reset();
        correction_undo = {};
        last_commit = {};
        if (step.emit == deckglide::osk::RepeatEmit::CHAR_DELETE) {
            send_chord_key(KEY_BACKSPACE);
        } else {
            send_word_delete(); // history pop rides the delivery
        }
        send_haptic((glide_source == GlideSource::TRIG_L ||
                     (glide_source == GlideSource::PAD && pad_glide_side == 1))
                        ? 1 : 0,
                    step.haptic_us);
        update_prefix_suggestions();
        refresh_smart_bar();
    }

    // True while a touch/pointer glide sits stationary on the SmartBar
    // word-delete pill. Matched by action, not index: refresh_smart_bar()
    // rebuilds items after every delete, so the pill's index can shift
    // while its pinned rect (and the finger) stay put.
    bool on_word_pill() const {
        if (!glide_active || glide_trail.empty() || glide_len >= 28.0) return false;
        if (glide_source != GlideSource::TOUCH && glide_source != GlideSource::POINTER)
            return false;
        const auto& pt = glide_trail.back();
        const int idx = hit_bar(pt.x, pt.y);
        return idx >= 0 && idx < static_cast<int>(bar_items.size()) &&
               bar_items[idx].action == deckglide::osk::BarAction::WORD_DELETE;
    }

    // Main-loop tick for word-pill hold-to-repeat (touch/pointer only, so
    // pad/trigger pill taps stay single-shot). Mirrors tick_touch_backspace:
    // stationary hold past the repeater's 320ms gate deletes one word, then
    // repeats every 180ms; shorter presses delete once on release and
    // sliding off (or accumulating glide) cancels the hold.
    void tick_touch_word_delete() {
        if (!on_word_pill()) {
            touch_word_repeater.reset();
            return;
        }
        if (!touch_word_repeater.update(true, now_ms_of(Clock::now()))) return;
        if (!touch_word_fired) consume_all_latches();
        touch_word_fired = true;
        clear_suggestions();
        double_space.reset();
        correction_undo = {};
        last_commit = {};
        send_word_delete(); // history pop rides the delivery
        send_haptic(0, 300);
        update_prefix_suggestions();
        refresh_smart_bar();
    }

    int find_key_idx(int row, int col) const {
        for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
            if (keys[i].row == row && keys[i].col == col) return i;
        }
        return 0;
    }

    int effective_exclusive_zone() const {
        return (exclusive_zone && opacity_mode == 0) ? (one_hand_active() ? one_hand_h : height) : 0;
    }

    void cycle_opacity_mode() {
        opacity_mode = (opacity_mode + 1) % 3;
        ++plate_gen;
        if (layer_surf && surface) {
            zwlr_layer_surface_v1_set_exclusive_zone(layer_surf, effective_exclusive_zone());
            wl_surface_commit(surface);
        }
        needs_redraw = true;
    }

    void toggle_anchor() {
        top_anchored = !top_anchored;
        apply_surface_mode();
    }

    // Drop all history-derived edit state. Used on idle timeout, pointer
    // leave, and touch cancel: destructive transforms (auto-correct
    // backspaces, pill replacement counts, undo) must only fire within a
    // continuous typing burst in the same field.
    void invalidate_history_state() {
        history.clear();
        suggestions.clear();
        last_glide_chars = 0;
        suggestions_from_prefix = false;
        last_commit = {};
        correction_undo = {};
        double_space.reset();
        auto_shift_override = false;
        refresh_smart_bar();
    }

    void tick_idle_invalidation() {
        // Keep word suggestions, autocorrect "keep", and "undo" pills visible
        // permanently while the OSK stays open and idle: casual Steam Deck
        // users can step away mid-sentence and still pick or undo when back.
        // Real context changes (cursor moves, Esc/Enter, pointer leave,
        // suspend, reconnect, or closing the OSK) still clear state.
        last_type_ms_ = -1;
    }

    // Tear down every in-progress gesture (layout/mode switches, config
    // geometry reload): trail/cursor coordinates belong to the old layout.
    void cancel_all_gestures() {
        glide_active = false;
        glide_source = GlideSource::NONE;
        glide_trail.clear();
        glide_len = 0.0;
        glide_last_key = -1;
        last_glide_preview_ms = -1;
        if (suggestions_from_preview) {
            suggestions.clear();
            suggestions_from_preview = false;
            refresh_smart_bar();
        }
        pad_glide_side = -1;
        pad_glide_locked = false;
        pad_glide_vx = pad_glide_vy = 0.0;
        pending_lpad_press = pending_rpad_press = false;
        active_touch_id = -1;
        ptr_dragging = false;
        lpad_bar = rpad_bar = -1;
        lpad_key = rpad_key = -1;
        bs_repeater = deckglide::osk::BackspaceRepeater{};
        touch_word_repeater.reset();
        touch_word_fired = false;
        macro_hold_since_ms = -1;
        macro_hold_slot = -1;
        macro_hold_fired = false;
        nav_dir_x = nav_dir_y = 0;
        nav_wait_release = false;
        nav_next_repeat_ms = 0;
    }

    // Clear pad/glide/repeat state on disconnect/reconnect so stale press-glide
    // state cannot emit a ghost tap from the first frame after reconnecting.
    void reset_transient_input() {
        pad_glide_side = -1;
        pad_glide_locked = false;
        pad_glide_vx = pad_glide_vy = 0.0;
        pad_glide_cx = pad_glide_cy = 0.0;
        pad_glide_prev_x = pad_glide_prev_y = 0;
        glide_active = false;
        glide_source = GlideSource::NONE;
        glide_trail.clear();
        glide_len = 0.0;
        glide_last_key = -1;
        last_glide_preview_ms = -1;
        if (suggestions_from_preview) {
            suggestions.clear();
            suggestions_from_preview = false;
            refresh_smart_bar();
        }
        lpad_active = rpad_active = false;
        lpad_key = rpad_key = -1;
        lpad_bar = rpad_bar = -1;
        lpad_filter.reset();
        rpad_filter.reset();
        lpad_prev_force = rpad_prev_force = 0;
        lpad_had_press = rpad_had_press = false;
        bs_repeater = deckglide::osk::BackspaceRepeater{};
        touch_bs_repeater = deckglide::osk::BackspaceRepeater{};
        touch_bs_since_ms = -1;
        touch_bs_fired = false;
        touch_word_repeater.reset();
        touch_word_fired = false;
        macro_hold_since_ms = -1;
        macro_hold_slot = -1;
        macro_hold_fired = false;
        shift_mod.reset();
        ctrl_mod.reset();
        alt_mod.reset();
        meta_mod.reset();
        trig_l_armed = trig_r_armed = false;
        pending_lpad_press = pending_rpad_press = false;
        // Keys sent-but-undelivered to a dead daemon (socket-buffer success,
        // then discarded on daemon death) must not poison history/undo state
        // across the restart. Still-queued keys survive via shadow history.
        history.clear();
        suggestions.clear();
        last_glide_chars = 0;
        suggestions_from_prefix = false;
        last_commit = {};
        correction_undo = {};
        double_space.reset();
        last_type_ms_ = -1;
        refresh_smart_bar();
        ext_capslock = deckglide::osk::read_system_capslock_led();
        nav_dir_x = nav_dir_y = 0;
        nav_wait_release = false;
        nav_next_repeat_ms = 0;
        auto_shift_override = false;
        ptr_dragging = false;
        active_touch_id = -1;
    }

    void apply_pending_history(const deckglide::osk::PendingCmd& p) {
        last_type_ms_ = now_ms_of(Clock::now());
        switch (p.history) {
            case deckglide::osk::PendingHistory::RecordKey:
                history.record_key(p.cmd.code, p.shifted, p.non_shift, p.ctrl);
                break;
            case deckglide::osk::PendingHistory::PopWord:
                history.pop_word();
                break;
            case deckglide::osk::PendingHistory::None:
                break;
        }
    }

    // Deliver queued commands in order (stops at first send failure).
    // Returns the number delivered; history effects fire at delivery time.
    int flush_cmd_queue(int max_deliver = 16) {
        if (cmd_queue.empty()) return 0;
        // Stale entries (typed >2s ago, e.g. queued across a daemon restart
        // or field switch) must not land in whatever field is focused now.
        {
            const int64_t now_ms = osk_boottime_ms();
            const int stale = deckglide::osk::drop_stale_cmds(
                cmd_queue, now_ms, 2000,
                [](const deckglide::osk::PendingCmd&) {});
            if (stale > 0) {
                cmd_drop_happened_ = true;
                last_commit = {};
                correction_undo = {};
                suggestions.clear();
                last_glide_chars = 0;
                suggestions_from_prefix = false;
                std::cerr << "[deckglide-osk] dropped " << stale
                          << " stale queued command(s) (>2s old)\n";
            }
        }
        if (!ipc.is_connected() || cmd_queue.empty()) return 0;
        const int delivered = deckglide::osk::flush_pending_cmds(
            cmd_queue,
            [this](const deckglide::OskCommand& cmd) { return ipc.send_cmd(cmd); },
            [this](const deckglide::osk::PendingCmd& p) { apply_pending_history(p); },
            max_deliver);
        if (cmd_queue.empty()) cmd_drop_logged = false;
        return delivered;
    }

    bool enqueue_cmd(deckglide::osk::PendingCmd& p) {
        last_type_ms_ = now_ms_of(Clock::now());
        p.enqueued_ms = osk_boottime_ms(); // boottime: suspend must age queued commands
        const bool dropped = cmd_queue.push(p);
        if (dropped) {
            cmd_drop_happened_ = true;
            // Dropped commands invalidate replacement/undo counts computed
            // assuming delivery; clear them so later drains can't over-delete.
            last_commit = {};
            correction_undo = {};
            suggestions.clear();
            last_glide_chars = 0;
            suggestions_from_prefix = false;
        }
        if (cmd_queue.dropped() > 0 && !cmd_drop_logged) {
            cmd_drop_logged = true;
            std::cerr << "[deckglide-osk] command retry queue full ("
                      << deckglide::osk::CmdRetryQueue::kCapacity
                      << "); dropping oldest undelivered command\n";
        }
        return dropped;
    }

    // Enqueue-then-flush: if the queue is non-empty the new command waits
    // behind older ones (ordering); a fast path delivers immediately when
    // the queue is empty. History is recorded exactly once, on delivery.
    // Returns true if delivering this command dropped an older queued one.
    bool send_pending(deckglide::osk::PendingCmd p) {
        if (cmd_queue.empty() && ipc.is_connected() && ipc.send_cmd(p.cmd)) {
            apply_pending_history(p);
            return false;
        }
        const bool dropped = enqueue_cmd(p);
        flush_cmd_queue();
        return dropped || cmd_drop_happened_;
    }

    // hist_shifted is the *intended* (pre external-Caps inversion) shift
    // state recorded into TypedHistory; mod_flags carry what is emitted.
    bool send_key_flags(uint16_t code, uint8_t mod_flags, bool hist_shifted) {
        if (code == 0) return false;
        deckglide::osk::PendingCmd p;
        p.cmd.type  = deckglide::OskCmdType::KEY_TAP;
        p.cmd.flags = mod_flags;
        p.cmd.code  = code;
        const bool ctrl = (mod_flags & deckglide::OSK_MOD_CTRL) != 0;
        if (code == KEY_BACKSPACE && ctrl) {
            p.history = deckglide::osk::PendingHistory::PopWord; // Ctrl+Bksp = word delete
        } else {
            p.history   = deckglide::osk::PendingHistory::RecordKey;
            p.shifted   = hist_shifted;
            p.non_shift = (mod_flags & (deckglide::OSK_MOD_CTRL | deckglide::OSK_MOD_ALT |
                                        deckglide::OSK_MOD_RALT | deckglide::OSK_MOD_META)) != 0;
        }
        p.ctrl = ctrl;
        return send_pending(p);
    }

    bool send_key_flags(uint16_t code, uint8_t mod_flags) {
        return send_key_flags(code, mod_flags, (mod_flags & deckglide::OSK_MOD_SHIFT) != 0);
    }

    // Direct non-printable sends (Enter/Bksp/...): latched Ctrl/Alt/Meta
    // apply and are consumed, so they cannot leak into the next letter.
    // Shift is preserved, matching trigger_key()'s non-printable branch.
    void send_chord_key(uint16_t code) {
        uint8_t flags = 0;
        if (ctrl_mod.is_active()) flags |= deckglide::OSK_MOD_CTRL;
        if (alt_mod.is_active())  flags |= deckglide::OSK_MOD_ALT;
        if (meta_mod.is_active()) flags |= deckglide::OSK_MOD_META;
        consume_chord_latches();
        if (shift_mod.is_held()) shift_mod.chord_used = true;
        send_key_flags(code, flags, false);
    }

    bool send_key(uint16_t code, bool shifted) {
        bool eff_shift = shifted;
        if (ext_capslock) {
            for (char c = 'a'; c <= 'z'; ++c) {
                if (deckglide::osk::ascii_letter_to_keycode(c) == code) {
                    eff_shift = !eff_shift;
                    break;
                }
            }
        }
        return send_key_flags(code, eff_shift ? static_cast<uint8_t>(deckglide::OSK_MOD_SHIFT) : uint8_t{0},
                              shifted);
    }

    void send_haptic(uint8_t pad, uint16_t us) {
        deckglide::OskCommand cmd{};
        cmd.type  = deckglide::OskCmdType::HAPTIC;
        cmd.code  = pad;
        cmd.value = us;
        ipc.send_cmd(cmd);
    }

    // Returns true only if delivered immediately; when queued, the history
    // pop happens at flush time via PendingHistory::PopWord.
    bool send_word_delete() {
        deckglide::osk::PendingCmd p;
        p.cmd.type = deckglide::OskCmdType::WORD_DELETE;
        p.history  = deckglide::osk::PendingHistory::PopWord;
        const bool immediate = cmd_queue.empty() && ipc.is_connected() && ipc.send_cmd(p.cmd);
        if (immediate) {
            apply_pending_history(p);
            return true;
        }
        enqueue_cmd(p);
        flush_cmd_queue();
        return cmd_queue.empty();
    }

    void handle_explicit_space(Clock::time_point now) {
        flush_cmd_queue(0);
        cmd_drop_happened_ = false;
        ext_capslock = deckglide::osk::read_system_capslock_led();
        const auto hist = shadow_history();
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        suggestions.clear();
        last_glide_chars = 0;
        suggestions_from_prefix = false;
        last_commit = {};
        int bs = 0;
        if (replaying) double_space.reset(); // replayed taps are compressed in time; don't convert to ". "
        else bs = double_space.on_explicit_space(now_ms, double_space_ms, double_space_period, hist);
        if (bs > 0) {
            correction_undo = {};
            bool aborted = false;
            for (int i = 0; i < bs; ++i) {
                if (send_key(KEY_BACKSPACE, false)) { aborted = true; break; }
            }
            if (!aborted) {
                send_key(KEY_DOT, false);
                send_key(KEY_SPACE, false);
            }
        } else {
            correction_undo = {};
            bool corrected_now = false;
            std::string prev_word_for_bigram;
            const std::string raw_word(hist.current_word());
            if (!raw_word.empty()) {
                prev_word_for_bigram = raw_word;
                for (char& ch : prev_word_for_bigram)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            const bool suppress_ac = deckglide::osk::GlideEngine::should_suppress_autocorrect(hist.view());
            if (auto_correct && !suppress_ac) {
                if (!raw_word.empty()) {
                    std::string lower = raw_word;
                    bool all_upper = true;
                    for (char& ch : lower) {
                        if (!std::isupper(static_cast<unsigned char>(ch))) all_upper = false;
                        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    }
                    const std::string guess = (raw_word.size() >= 2 || lower == "i")
                                                  ? glide_engine.auto_correct(lower)
                                                  : std::string{};
                    if (!guess.empty() && guess != raw_word && guess != lower) {
                        const bool cap_first = std::isupper(static_cast<unsigned char>(raw_word[0])) != 0;
                        bool aborted = false;
                        for (size_t i = 0; i < raw_word.size(); ++i) {
                            if (send_key(KEY_BACKSPACE, false)) { aborted = true; break; }
                        }
                        if (!aborted) {
                            const size_t emitted = deckglide::osk::emit_word_with_space(
                                guess, cap_first, all_upper && raw_word.size() > 1, hist,
                                [this](uint16_t code, bool shifted) { return !send_key(code, shifted); });
                            correction_undo = cmd_drop_happened_
                                                  ? deckglide::osk::CorrectionUndo{}
                                                  : deckglide::osk::CorrectionUndo{true, raw_word, emitted};
                            cmd_drop_happened_ = false;
                            prev_word_for_bigram = guess;
                            for (char& ch : prev_word_for_bigram)
                                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                        }
                        corrected_now = true; // suppress plain-space fallback on abort too
                    }
                }
            }
            if (!corrected_now) {
                send_key(KEY_SPACE, false);
            }
            // Populate bigram next-word suggestions right after Space.
            if (!prev_word_for_bigram.empty()) {
                auto next_words = deckglide::osk::GlideEngine::next_word_suggestions(prev_word_for_bigram, 3);
                if (!next_words.empty()) {
                    suggestions = std::move(next_words);
                    suggestions_from_prefix = false;
                    suggestions_from_preview = false;
                    last_glide_chars = 0; // tapping appends next word (no backspace)
                }
            }
        }
        consume_all_latches();
        auto_shift_override = false;
        refresh_smart_bar();
    }

    void trigger_key(int idx, uint8_t haptic_pad = 0, bool emit_haptic = true) {
        if (debug) std::cerr << "[oskdbg] trigger_key idx=" << idx << "\n";
        if (idx < 0 || idx >= static_cast<int>(keys.size())) return;
        const auto* k = keys[idx].def;
        flash_key = idx;
        flash_until = Clock::now() + std::chrono::milliseconds(110);
        needs_redraw = true;
        if (emit_haptic) send_haptic(haptic_pad, 0); // 0 = use user's configured haptics_click_us

        const auto now_tp = Clock::now();
        switch (k->special) {
            case deckglide::osk::SpecialKey::SHIFT:
                if (symbols && k->sym_code != 0) break;
                toggle_shift(now_tp);
                ++plate_gen;
                return;
            case deckglide::osk::SpecialKey::CTRL:
                ctrl_mod.on_keycap_tap(replay_now_ms(now_tp), true);
                ++plate_gen;
                return;
            case deckglide::osk::SpecialKey::ALT:
                if (symbols && k->sym && std::strcmp(k->sym, "Super") == 0)
                    meta_mod.on_keycap_tap(replay_now_ms(now_tp), true);
                else
                    alt_mod.on_keycap_tap(replay_now_ms(now_tp), true);
                ++plate_gen;
                return;
            case deckglide::osk::SpecialKey::SUPER:
                meta_mod.on_keycap_tap(replay_now_ms(now_tp), true);
                ++plate_gen;
                return;
            case deckglide::osk::SpecialKey::SYMBOLS:
                symbols = !symbols;
                ++plate_gen;
                return;
            case deckglide::osk::SpecialKey::MOVE:
                toggle_anchor();
                return;
            case deckglide::osk::SpecialKey::SPLIT:
                if (one_hand_active()) {
                    // Split from one-hand: exit one-hand into split (full-width surface).
                    one_hand = OneHandSide::Off;
                    split_mode = true;
                    apply_surface_mode();
                } else {
                    split_mode = !split_mode;
                }
                pad_glide_side = -1;
                pad_glide_locked = false;
                active_touch_id = -1;
                ptr_dragging = false;
                glide_active = false;
                glide_source = GlideSource::NONE;
                glide_len = 0.0;
                glide_last_key = -1;
                last_glide_preview_ms = -1;
                if (suggestions_from_preview) {
                    suggestions.clear();
                    suggestions_from_preview = false;
                    refresh_smart_bar();
                }
                glide_trail.clear();
                rebuild_layout();
                return;
            case deckglide::osk::SpecialKey::ONEHAND:
                cycle_one_hand();
                return;
            case deckglide::osk::SpecialKey::CLOSE:
                std::cerr << "[deckglide-osk] closing: Close key\n";
                g_running = false;
                return;
            case deckglide::osk::SpecialKey::LAYOUT:
                bar_mode = (bar_mode == BarMode::LayoutStrip) ? BarMode::Normal : BarMode::LayoutStrip;
                macro_picker_slot = -1;
                refresh_smart_bar();
                return;
            case deckglide::osk::SpecialKey::MACRO_1:
            case deckglide::osk::SpecialKey::MACRO_2:
            case deckglide::osk::SpecialKey::MACRO_3: {
                const int slot = macro_slot_of(k->special);
                if (slot >= 0 && slot < 3) {
                    const auto& m = deckglide::osk::find_macro_by_id(macro_ids[static_cast<size_t>(slot)]);
                    if (m.smart_paste) {
                        if (ctrl_mod.is_active()) {
                            ctrl_mod.on_key_emitted();
                            send_key_flags(KEY_V, deckglide::OSK_MOD_CTRL);
                        } else {
                            send_key_flags(KEY_V, deckglide::OSK_MOD_CTRL | deckglide::OSK_MOD_SHIFT);
                        }
                        alt_mod.on_key_emitted();
                        meta_mod.on_key_emitted();
                        shift_mod.on_key_emitted();
                    } else {
                        consume_all_latches();
                        send_key_flags(m.code, m.ctrl ? static_cast<uint8_t>(deckglide::OSK_MOD_CTRL) : uint8_t{0});
                    }
                    bar_mode = BarMode::Normal;
                    macro_picker_slot = -1;
                    refresh_smart_bar();
                }
                return;
            }
            case deckglide::osk::SpecialKey::NONE:
                break;
        }
        if (bar_mode != BarMode::Normal) {
            bar_mode = BarMode::Normal;
            macro_picker_slot = -1;
        }

        const uint16_t eff_code = symbols ? k->sym_code : k->code;
        if (eff_code == KEY_SPACE) {
            handle_explicit_space(Clock::now());
            return;
        }
        double_space.reset();
        correction_undo = {};
        last_commit = {};
        suggestions.clear();
        last_glide_chars = 0;
        suggestions_from_prefix = false;
        const bool had_chord = has_chord_mods();
        if (symbols) {
            // Shift transform only for printable sym keys (never Bksp/Enter/Home/F-keys);
            // non-printable keys neither emit Shift nor consume one-shot latches.
            const bool printable = deckglide::osk::is_printable_key(k->sym_code);
            uint8_t flags = 0;
            bool hist_shifted = false;
            if (printable) {
                flags = consume_chord_mod_flags(k->sym_shift || shift_mod.is_active(), false,
                                                &hist_shifted);
            } else {
                if (ctrl_mod.is_active()) flags |= deckglide::OSK_MOD_CTRL;
                if (alt_mod.is_active())  flags |= deckglide::OSK_MOD_ALT;
                if (meta_mod.is_active()) flags |= deckglide::OSK_MOD_META;
                consume_chord_latches();
                if (shift_mod.is_held()) shift_mod.chord_used = true;
            }
            send_key_flags(k->sym_code, flags, hist_shifted);
            if (printable) auto_shift_override = false;
        } else {
            // Shift transform only for printable keys; Tab/arrows/Backspace/Enter/Delete
            // are never Shift-variants (latch consumption itself is ModLatch semantics).
            const bool is_let = is_ascii_letter_key(k);
            const bool printable = deckglide::osk::is_printable_key(k->code);
            uint8_t flags = 0;
            bool hist_shifted = false;
            if (printable) {
                const bool upper = is_let ? effective_upper() : shift_mod.is_active();
                flags = consume_chord_mod_flags(upper, is_let, &hist_shifted);
            } else {
                // Navigation/editing keys: no Shift bit, no latch consumption
                // (Ctrl/Alt/Meta chords still apply, e.g. Ctrl+Arrow word navigation).
                if (ctrl_mod.is_active()) flags |= deckglide::OSK_MOD_CTRL;
                if (alt_mod.is_active())  flags |= deckglide::OSK_MOD_ALT;
                if (meta_mod.is_active()) flags |= deckglide::OSK_MOD_META;
                consume_chord_latches();
                if (shift_mod.is_held()) shift_mod.chord_used = true;
            }
            send_key_flags(k->code, flags, hist_shifted);
            if (printable) auto_shift_override = false;
        }
        if (!had_chord) update_prefix_suggestions();
        refresh_smart_bar();
    }

    void handle_ipc_frame(const deckglide::OskInputFrame& frm) {
        const auto now = Clock::now();
        const auto latch_ms = [&]() { return replaying ? replay_frame_ms_ : now_ms_of(now); };
        const uint32_t b = frm.buttons;
        uint32_t eff_rising = (b & ~prev_btns);
        const bool was_split = effective_split(); // frame-entry snapshot: mid-frame toggles must not re-fire
        const OneHandSide frame_one_hand = one_hand;
        if (first_frame) {
            // Seed from latest levels so held-at-open buttons need release + fresh press,
            // but do NOT eat a rise+fall that occurred after connect in this drain:
            // bits still held in b are masked, completed taps survive in eff_rising.
            prev_btns = b;
            // Pending until an X-up frame is observed (wait_release=true initially):
            // frame-0 alone must not define held-at-open for later replay frames.
            bs_repeater.seed_initial(true, now_ms_of(now));
            nav_dir_x = ((b & deckglide::OSK_BTN_DPAD_RIGHT) || frm.lstick_x >  14000 ? 1 : 0) -
                        ((b & deckglide::OSK_BTN_DPAD_LEFT)  || frm.lstick_x < -14000 ? 1 : 0);
            nav_dir_y = ((b & deckglide::OSK_BTN_DPAD_DOWN)  || frm.lstick_y < -14000 ? 1 : 0) -
                        ((b & deckglide::OSK_BTN_DPAD_UP)    || frm.lstick_y >  14000 ? 1 : 0);
            nav_wait_release = true; // pending until a neutral frame is observed (see above)
            trig_l_armed = trig_r_armed = false; // held-at-open triggers must not arm re-begin
            nav_next_repeat_ms = now_ms_of(now) + 300;
            std::cerr << "[deckglide-osk] first frame buttons=0x" << std::hex << b
                      << " rising=0x" << eff_rising << std::dec << "\n";
            first_frame = false;
            eff_rising = deckglide::first_frame_effective_rising(eff_rising, b);
        }
        auto rising = [&](uint32_t bit) { return (eff_rising & bit) != 0; };

        // Close on B or Steam + X
        if (rising(deckglide::OSK_BTN_B) ||
            ((b & deckglide::OSK_BTN_STEAM) && rising(deckglide::OSK_BTN_X))) {
            std::cerr << "[deckglide-osk] closing: B/Steam+X buttons=0x" << std::hex << b
                      << " rising=0x" << eff_rising << std::dec << "\n";
            g_running = false;
            prev_btns = b;
            return;
        }

        // Shortcut buttons (matching Steam Deck OSK)
        if (rising(deckglide::OSK_BTN_Y))       { clear_suggestions(); handle_explicit_space(now); send_haptic(0, 650); }
        if (rising(deckglide::OSK_BTN_MENU))    { clear_suggestions(); double_space.reset(); correction_undo = {}; last_commit = {}; send_chord_key(KEY_ENTER); send_haptic(0, 750); refresh_smart_bar(); }
        if (rising(deckglide::OSK_BTN_OPTIONS)) { toggle_anchor();            send_haptic(1, 650); }
        if (rising(deckglide::OSK_BTN_R1))      { symbols = !symbols; ++plate_gen; needs_redraw = true; send_haptic(0, 550); }
        if (rising(deckglide::OSK_BTN_L1)) {
            if (!shift_mod.is_active() && auto_capitalize && !auto_shift_override &&
                !has_chord_mods() && deckglide::osk::auto_shift(shadow_history())) {
                shift_mod.on_hw_press(latch_ms());
                auto_shift_override = true;
            } else {
                shift_mod.on_hw_press(latch_ms());
                // A prior suppression (auto_shift_override) stays latched
                // through this press so the release path can tell a second
                // quick tap (Caps) from a fresh one-shot; printable keys
                // and chords clear it anyway.
            }
            ++plate_gen;
            send_haptic(1, 550);
            needs_redraw = true;
        } else if (!(b & deckglide::OSK_BTN_L1) && (prev_btns & deckglide::OSK_BTN_L1)) {
            const int64_t rel_ms = latch_ms();
            const bool was_override_candidate = auto_shift_override && !shift_mod.chord_used;
            const bool suppressed_recent =
                was_override_candidate && shift_mod.suppressed_tap_recent(rel_ms);
            const bool was_hw_down = shift_mod.hw_down;
            shift_mod.on_hw_release(rel_ms, true);
            if (!was_hw_down) {
                // L1 was never pressed this session (held-at-open masking):
                // on_hw_release no-opped; do not re-arm override/suppression.
            } else if (was_override_candidate) {
                shift_mod.reset();
                shift_mod.last_suppressed_tap_ms = rel_ms;
                if (suppressed_recent) {
                    // Second quick L1 tap under auto-shift: Caps Lock, same
                    // as a keycap double-tap; reset() above cleared the
                    // ONE_SHOT the release delegation produced.
                    shift_mod.mode = deckglide::osk::ModMode::LOCKED;
                    auto_shift_override = false;
                } else {
                    auto_shift_override = true;
                }
            } else if (shift_mod.chord_used) {
                auto_shift_override = false;
            }
            ++plate_gen;
            needs_redraw = true;
        }

        // Back-grip & stick shortcuts:
        // - L5: Dual-role Ctrl modifier (hold + tap key = Ctrl chord; quick tap = one-shot Ctrl)
        // - R5: Accept top SmartBar word candidate (bar_items[0]), or Space if none
        // - R4: Whole-word delete (Ctrl+Backspace)
        // - L3: Cycle Solid -> Translucent -> Ghost wireframe overlay
        if (rising(deckglide::OSK_BTN_L5)) {
            ctrl_mod.on_hw_press(latch_ms());
            ++plate_gen;
            send_haptic(1, 500);
            needs_redraw = true;
        } else if (!(b & deckglide::OSK_BTN_L5) && (prev_btns & deckglide::OSK_BTN_L5)) {
            ctrl_mod.on_hw_release(latch_ms(), true);
            ++plate_gen;
            needs_redraw = true;
        }
        if (rising(deckglide::OSK_BTN_R5)) {
            int first_word_idx = -1;
            for (int i = 0; i < static_cast<int>(bar_items.size()); ++i) {
                if (bar_items[static_cast<size_t>(i)].kind == deckglide::osk::BarKind::WORD) {
                    first_word_idx = i;
                    break;
                }
            }
            if (first_word_idx >= 0) {
                activate_bar_item(first_word_idx, 0, true);
            } else {
                clear_suggestions();
                handle_explicit_space(now);
                send_haptic(0, 650);
            }
        }
        if (rising(deckglide::OSK_BTN_R4)) {
            consume_all_latches();
            if (shift_mod.is_held()) shift_mod.chord_used = true;
            send_word_delete(); // history pop rides the delivery (immediate or queued)
            double_space.reset();
            correction_undo = {};
            last_commit = {};
            suggestions.clear();
            last_glide_chars = 0;
            suggestions_from_prefix = false;
            send_haptic(0, 480);
            update_prefix_suggestions();
            refresh_smart_bar();
        }
        if (rising(deckglide::OSK_BTN_L3)) {
            cycle_opacity_mode();
            send_haptic(1, 450);
        }

        // X -> Backspace with 3-stage accelerated repeat curve (escalates to WORD_DELETE on long hold)
        {
            const auto step = bs_repeater.update((b & deckglide::OSK_BTN_X) != 0, latch_ms());
            if (step.emit == deckglide::osk::RepeatEmit::CHAR_DELETE) {
                clear_suggestions();
                double_space.reset();
                correction_undo = {};
                last_commit = {};
                send_chord_key(KEY_BACKSPACE);
                send_haptic(0, step.haptic_us);
                update_prefix_suggestions();
                refresh_smart_bar();
            } else if (step.emit == deckglide::osk::RepeatEmit::WORD_DELETE) {
                clear_suggestions();
                double_space.reset();
                correction_undo = {};
                last_commit = {};
                send_word_delete(); // history pop rides the delivery (immediate or queued)
                send_haptic(0, step.haptic_us);
                update_prefix_suggestions();
                refresh_smart_bar();
            }
        }

        // D-Pad / Left Stick navigation
        const int dx = ((b & deckglide::OSK_BTN_DPAD_RIGHT) || frm.lstick_x >  14000 ? 1 : 0) -
                       ((b & deckglide::OSK_BTN_DPAD_LEFT)  || frm.lstick_x < -14000 ? 1 : 0);
        const int dy = ((b & deckglide::OSK_BTN_DPAD_DOWN)  || frm.lstick_y < -14000 ? 1 : 0) -
                       ((b & deckglide::OSK_BTN_DPAD_UP)    || frm.lstick_y >  14000 ? 1 : 0);

        auto step_focus = [&](int sx, int sy) {
            if (keys.empty()) return;
            int max_row = 0;
            for (const auto& kr : keys) if (kr.row > max_row) max_row = kr.row;
            const int nrows = max_row + 1;
            if (sy != 0) {
                int old_idx = find_key_idx(focus_row, focus_col);
                double old_center = keys[old_idx].x + keys[old_idx].w * 0.5;
                focus_row = (focus_row + sy + nrows) % nrows;
                // Pick key in new row closest to old horizontal center
                int best_col = 0;
                double best_dist = 1e9;
                for (const auto& kr : keys) {
                    if (kr.row != focus_row) continue;
                    double d = std::abs((kr.x + kr.w * 0.5) - old_center);
                    if (d < best_dist) { best_dist = d; best_col = kr.col; }
                }
                focus_col = best_col;
            }
            if (sx != 0) {
                int max_col = -1;
                for (const auto& kr : keys) if (kr.row == focus_row && kr.col > max_col) max_col = kr.col;
                const int ncols = max_col + 1;
                if (ncols > 0) focus_col = (focus_col + sx + ncols) % ncols;
            }
            send_haptic(1, 200);
            needs_redraw = true;
        };

        if (dx != 0 || dy != 0) {
            if (nav_wait_release) {
                // Still held from opening the keyboard; require neutral + fresh press
            } else if (dx != nav_dir_x || dy != nav_dir_y) {
                nav_dir_x = dx; nav_dir_y = dy;
                step_focus(dx, dy);
                nav_next_repeat_ms = latch_ms() + 300;
            } else if (latch_ms() >= nav_next_repeat_ms) {
                step_focus(dx, dy);
                nav_next_repeat_ms = latch_ms() + 85;
            }
        } else {
            nav_dir_x = nav_dir_y = 0;
            nav_wait_release = false;
        }

        // A -> Type D-pad focused key
        if (rising(deckglide::OSK_BTN_A)) {
            trigger_key(find_key_idx(focus_row, focus_col), 0);
            if (effective_split() != was_split || one_hand != frame_one_hand) {
                pending_lpad_press =
                    (rising(deckglide::OSK_BTN_LPAD_PRESS) || pending_lpad_press) &&
                    (b & deckglide::OSK_BTN_LPAD_TOUCH) && (b & deckglide::OSK_BTN_LPAD_PRESS);
                pending_lpad_since_ms_ = -1;
                pending_rpad_press =
                    (rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press) &&
                    (b & deckglide::OSK_BTN_RPAD_TOUCH) && (b & deckglide::OSK_BTN_RPAD_PRESS);
                pending_rpad_since_ms_ = -1;
                eff_rising &= ~(deckglide::OSK_BTN_LPAD_PRESS | deckglide::OSK_BTN_RPAD_PRESS);
            }
            if (!g_running) { prev_btns = b; return; }
        }

        // Dual Trackpad Typing + Press-and-Glide across full keyboard
        const double kPadSpan = 32767.0 / std::clamp(pad_dpi, 1.0, 3.0);
        const bool lt = (b & deckglide::OSK_BTN_LPAD_TOUCH) != 0;
        const bool rt = (b & deckglide::OSK_BTN_RPAD_TOUCH) != 0;
        const bool lp = (b & deckglide::OSK_BTN_LPAD_PRESS) != 0;
        const bool rp = (b & deckglide::OSK_BTN_RPAD_PRESS) != 0;
        const bool lt_rising = lt && !lpad_active;
        const bool rt_rising = rt && !rpad_active;
        if (!lt) { pending_lpad_press = false; pending_lpad_since_ms_ = -1; }
        if (!rt) { pending_rpad_press = false; pending_rpad_since_ms_ = -1; }
        pending_lpad_since_ms_ = pending_lpad_press
            ? (pending_lpad_since_ms_ < 0 ? osk_boottime_ms() : pending_lpad_since_ms_) : -1;
        pending_rpad_since_ms_ = pending_rpad_press
            ? (pending_rpad_since_ms_ < 0 ? osk_boottime_ms() : pending_rpad_since_ms_) : -1;
        if (pending_lpad_since_ms_ > 0 && osk_boottime_ms() - pending_lpad_since_ms_ > 1000) {
            pending_lpad_press = false; pending_lpad_since_ms_ = -1;
        }
        if (pending_rpad_since_ms_ > 0 && osk_boottime_ms() - pending_rpad_since_ms_ > 1000) {
            pending_rpad_press = false; pending_rpad_since_ms_ = -1;
        }
        // NOTE: press-fall (!lp/!rp) expiry is deferred to frame end (below) so
        // a press released in the glide-end frame still fires its deferred tap.

        // Re-project a pad from its current raw coords under the CURRENT
        // layout (used by press-rising snaps and by deferred pending fires
        // whose coordinates may predate a mode toggle / locked glide).
        auto snap_pad = [&](bool left) {
            if (left) {
                lpad_filter.filt_x = frm.lpad_x; lpad_filter.filt_y = frm.lpad_y;
                lpad_filter.initialized = true;
                double ncx = 0.0, ncy = 0.0;
                lpad_filter.project(true, effective_split(), pad_dpi, pad_overlap, height,
                                    left_panel, right_panel, grid_x, grid_w, ncx, ncy, one_hand_active());
                lpad_cx = ncx; lpad_cy = ncy;
                const int bh = (ncy < grid_y) ? hit_bar(ncx, ncy) : -1;
                lpad_bar = bh;
                lpad_key = (bh >= 0) ? -1
                                     : deckglide::osk::resolve_key_hover(keys, ncx, ncy, lpad_key, grid_y);
            } else {
                rpad_filter.filt_x = frm.rpad_x; rpad_filter.filt_y = frm.rpad_y;
                rpad_filter.initialized = true;
                double ncx = 0.0, ncy = 0.0;
                rpad_filter.project(false, effective_split(), pad_dpi, pad_overlap, height,
                                    left_panel, right_panel, grid_x, grid_w, ncx, ncy, one_hand_active());
                rpad_cx = ncx; rpad_cy = ncy;
                const int bh = (ncy < grid_y) ? hit_bar(ncx, ncy) : -1;
                rpad_bar = bh;
                rpad_key = (bh >= 0) ? -1
                                     : deckglide::osk::resolve_key_hover(keys, ncx, ncy, rpad_key, grid_y);
            }
        };

        // If actively press-gliding on a trackpad (Full Mode):
        // - If the OTHER pad is pressed before glide locks (<24px), the user is fast dual-thumb
        //   typing with rollover -> immediately commit the first tap and fall through!
        // - Once >= 24px movement (pad_glide_locked): stays gliding smoothly until thumb LIFTS.
        bool rollover_bypass_l = false;
        bool rollover_bypass_r = false;
        if (pad_glide_side >= 0) {
            const bool other_pressed = (pad_glide_side == 0)
                ? (rising(deckglide::OSK_BTN_LPAD_PRESS) || pending_lpad_press)
                : (rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press);
            if (!pad_glide_locked && other_pressed) {
                // Consume only the gliding pad's pending; the other pad's must
                // survive into the click section on this same frame.
                if (pad_glide_side == 0) pending_rpad_press = false;
                else pending_lpad_press = false;
                rollover_bypass_l = (pad_glide_side == 0);
                rollover_bypass_r = (pad_glide_side == 1);
                end_glide(pad_glide_cx, pad_glide_cy, GlideSource::PAD, static_cast<uint8_t>(pad_glide_side), false);
                pad_glide_side = -1;
                pad_glide_vx = pad_glide_vy = 0.0;
                // Fall through so the other thumb's click registers on this exact frame!
            } else {
                const bool touching = (pad_glide_side == 0) ? rt : lt;
                const bool pressed  = (pad_glide_side == 0) ? rp : lp;
                const bool keep_going = pad_glide_locked ? touching : (touching && pressed);
                const int16_t rx = (pad_glide_side == 0) ? frm.rpad_x : frm.lpad_x;
                const int16_t ry = (pad_glide_side == 0) ? frm.rpad_y : frm.lpad_y;

                // Record the other pad's rising edge even on the lift frame
                // (keep_going==false path below returns early).
                if (pad_glide_side == 0 && rising(deckglide::OSK_BTN_LPAD_PRESS)) {
                    snap_pad(true);
                    pending_lpad_press = true;
                }
                if (pad_glide_side == 1 && rising(deckglide::OSK_BTN_RPAD_PRESS)) {
                    snap_pad(false);
                    pending_rpad_press = true;
                }
                if (keep_going) {
                    double raw_dx = static_cast<double>(rx - pad_glide_prev_x) * (grid_w / (2.6 * kPadSpan));
                    double raw_dy = static_cast<double>(-(ry - pad_glide_prev_y)) * (grid_h / (2.6 * kPadSpan));
                    pad_glide_prev_x = rx;
                    pad_glide_prev_y = ry;

                    pad_glide_vx = 0.42 * raw_dx + 0.58 * pad_glide_vx;
                    pad_glide_vy = 0.42 * raw_dy + 0.58 * pad_glide_vy;
                    if (std::hypot(pad_glide_vx, pad_glide_vy) >= 0.35) {
                        pad_glide_cx = std::clamp(pad_glide_cx + pad_glide_vx, grid_x, grid_x + grid_w);
                        pad_glide_cy = std::clamp(pad_glide_cy + pad_glide_vy, grid_y, grid_y + grid_h);
                    }

                    if (pad_glide_side == 0) {
                        rpad_cx = pad_glide_cx; rpad_cy = pad_glide_cy;
                        rpad_key = deckglide::osk::hit_test(keys, rpad_cx, rpad_cy);
                        rpad_active = true;
                    } else {
                        lpad_cx = pad_glide_cx; lpad_cy = pad_glide_cy;
                        lpad_key = deckglide::osk::hit_test(keys, lpad_cx, lpad_cy);
                        lpad_active = true;
                    }
                    update_glide(pad_glide_cx, pad_glide_cy, GlideSource::PAD, static_cast<uint8_t>(pad_glide_side));
                    if (!pad_glide_locked && glide_len >= 24.0) {
                        pad_glide_locked = true;
                    }
                    needs_redraw = true;
                } else {
                    const uint8_t side = static_cast<uint8_t>(pad_glide_side);
                    const bool split_before_lift = effective_split();
                    const OneHandSide oh_before_lift = one_hand;
                    end_glide(pad_glide_cx, pad_glide_cy, GlideSource::PAD, side, pad_glide_locked);
                    const bool lift_mode_changed =
                        !g_running || effective_split() != split_before_lift || one_hand != oh_before_lift;
                    // Deferred other-pad press (recorded on rising incl. this lift
                    // frame) fires now that the glide has ended, before expiry.
                    if (side == 0 && pending_lpad_press && !lift_mode_changed) {
                        pending_lpad_press = false;
                        pending_lpad_since_ms_ = -1;
                        snap_pad(true);
                        if (const int bi = hit_bar(lpad_cx, lpad_cy); bi >= 0)
                            activate_bar_item(bi, 1, true);
                        else if (lpad_key >= 0) trigger_key(lpad_key, 1);
                    }
                    if (side == 1 && pending_rpad_press && !lift_mode_changed) {
                        pending_rpad_press = false;
                        pending_rpad_since_ms_ = -1;
                        snap_pad(false);
                        if (const int bi = hit_bar(rpad_cx, rpad_cy); bi >= 0)
                            activate_bar_item(bi, 0, true);
                        else if (rpad_key >= 0) trigger_key(rpad_key, 0);
                    }
                    // Record lift-off timestamp and current raw coords so the 110ms settle window works in Full Mode too
                    if (side == 0) {
                        rpad_press_time = now;
                        rpad_had_press = true;
                        rpad_prev_force = frm.rpad_force;
                        rpad_prev_raw_x = frm.rpad_x;
                        rpad_prev_raw_y = frm.rpad_y;
                    } else {
                        lpad_press_time = now;
                        lpad_had_press = true;
                        lpad_prev_force = frm.lpad_force;
                        lpad_prev_raw_x = frm.lpad_x;
                        lpad_prev_raw_y = frm.lpad_y;
                    }
                    pad_glide_side = -1;
                    pad_glide_locked = false;
                    pad_glide_vx = pad_glide_vy = 0.0;
                }
                prev_btns = b;
                return;
            }
        }

        auto pad_freeze_hover = [&](bool pressed, bool prev_pressed, uint16_t raw_force,
                                    uint16_t& prev_force, int16_t raw_x, int16_t raw_y,
                                    int16_t& prev_rx, int16_t& prev_ry, double threshold,
                                    bool& had_press, Clock::time_point& press_time) -> bool {
            const bool force_ramping = raw_force > static_cast<uint32_t>(prev_force) + 80;
            const double raw_delta = std::hypot(static_cast<double>(raw_x - prev_rx),
                                                static_cast<double>(raw_y - prev_ry));
            prev_force = raw_force;
            prev_rx = raw_x;
            prev_ry = raw_y;

            if (pressed != prev_pressed) {
                press_time = now;
                had_press = true;
            }
            if (pressed) return true;
            if (had_press) {
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - press_time).count();
                if (ms >= 0 && ms < 110 && raw_delta < 1200.0) return true;
            }
            if (threshold > 0.0 && force_ramping) {
                const double force = static_cast<double>(raw_force) / 32767.0;
                if (force >= threshold * 0.45 && raw_delta < 1200.0) return true;
            }
            return false;
        };

        const bool prev_lp = (prev_btns & deckglide::OSK_BTN_LPAD_PRESS) != 0;
        const bool prev_rp = (prev_btns & deckglide::OSK_BTN_RPAD_PRESS) != 0;
        const bool freeze_l = !rollover_bypass_l && lpad_active && pad_freeze_hover(
            lp, prev_lp, frm.lpad_force, lpad_prev_force,
            frm.lpad_x, frm.lpad_y, lpad_prev_raw_x, lpad_prev_raw_y,
            lpad_click_force, lpad_had_press, lpad_press_time);
        const bool freeze_r = !rollover_bypass_r && rpad_active && pad_freeze_hover(
            rp, prev_rp, frm.rpad_force, rpad_prev_force,
            frm.rpad_x, frm.rpad_y, rpad_prev_raw_x, rpad_prev_raw_y,
            rpad_click_force, rpad_had_press, rpad_press_time);

        if (lt) {
            if (!lpad_active) {
                lpad_prev_force = frm.lpad_force;
                lpad_prev_raw_x = frm.lpad_x;
                lpad_prev_raw_y = frm.lpad_y;
                lpad_filter.reset();
            }
            if (!freeze_l) {
                lpad_filter.filt_x = frm.lpad_x; lpad_filter.filt_y = frm.lpad_y; lpad_filter.initialized = true;
                double new_cx = 0.0, new_cy = 0.0;
                lpad_filter.project(true, effective_split(), pad_dpi, pad_overlap, height,
                                    left_panel, right_panel, grid_x, grid_w, new_cx, new_cy, one_hand_active());
                int bar_hit = (new_cy < grid_y) ? hit_bar(new_cx, new_cy) : -1;
                int key_hit = (bar_hit >= 0)
                    ? -1
                    : deckglide::osk::resolve_key_hover(keys, new_cx, new_cy, lpad_key, grid_y);
                if (bar_hit != lpad_bar && bar_hit >= 0) send_haptic(1, 160);
                else if (key_hit != lpad_key && key_hit >= 0) send_haptic(1, 180);
                if (!lpad_active || key_hit != lpad_key || bar_hit != lpad_bar ||
                    std::hypot(new_cx - lpad_cx, new_cy - lpad_cy) >= 1.0) {
                    lpad_cx = new_cx;
                    lpad_cy = new_cy;
                    lpad_key = key_hit;
                    lpad_bar = bar_hit;
                    needs_redraw = true;
                }
            }
            lpad_active = true;
        } else if (lpad_active) {
            if (glide_active && glide_source == GlideSource::TRIG_L) {
                end_glide(lpad_cx, lpad_cy, GlideSource::TRIG_L, 1, glide_len >= 28.0);
            }
            lpad_active = false;
            lpad_key = -1;
            lpad_bar = -1;
            lpad_filter.reset();
            lpad_prev_force = 0;
            lpad_had_press = false;
            needs_redraw = true;
        }

        if (rt) {
            if (!rpad_active) {
                rpad_prev_force = frm.rpad_force;
                rpad_prev_raw_x = frm.rpad_x;
                rpad_prev_raw_y = frm.rpad_y;
                rpad_filter.reset();
            }
            if (!freeze_r) {
                rpad_filter.filt_x = frm.rpad_x; rpad_filter.filt_y = frm.rpad_y; rpad_filter.initialized = true;
                double new_cx = 0.0, new_cy = 0.0;
                rpad_filter.project(false, effective_split(), pad_dpi, pad_overlap, height,
                                    left_panel, right_panel, grid_x, grid_w, new_cx, new_cy, one_hand_active());
                int bar_hit = (new_cy < grid_y) ? hit_bar(new_cx, new_cy) : -1;
                int key_hit = (bar_hit >= 0)
                    ? -1
                    : deckglide::osk::resolve_key_hover(keys, new_cx, new_cy, rpad_key, grid_y);
                if (bar_hit != rpad_bar && bar_hit >= 0) send_haptic(0, 160);
                else if (key_hit != rpad_key && key_hit >= 0) send_haptic(0, 180);
                if (!rpad_active || key_hit != rpad_key || bar_hit != rpad_bar ||
                    std::hypot(new_cx - rpad_cx, new_cy - rpad_cy) >= 1.0) {
                    rpad_cx = new_cx;
                    rpad_cy = new_cy;
                    rpad_key = key_hit;
                    rpad_bar = bar_hit;
                    needs_redraw = true;
                }
            }
            rpad_active = true;
        } else if (rpad_active) {
            if (glide_active && glide_source == GlideSource::TRIG_R) {
                end_glide(rpad_cx, rpad_cy, GlideSource::TRIG_R, 0, glide_len >= 28.0);
            }
            rpad_active = false;
            rpad_key = -1;
            rpad_bar = -1;
            rpad_filter.reset();
            rpad_prev_force = 0;
            rpad_had_press = false;
            needs_redraw = true;
        }

        // Trackpad clicks (including SmartBar pill clicks from either pad):
        // A pad press during a trigger-glide must not hijack pad_glide_side
        // (begin_glide would no-op on source mismatch and eat the trigger release).
        // Snap cursor to the thumb's current position on press-rising: the
        // freeze/filter logic can leave the displayed cursor lagging behind a
        // fast-moving thumb, which would register the tap at the previous key.
        if (rising(deckglide::OSK_BTN_LPAD_PRESS) && lt) snap_pad(true);
        if (rising(deckglide::OSK_BTN_RPAD_PRESS) && rt) snap_pad(false);
        const bool mode_changed_frame =
            effective_split() != was_split || one_hand != frame_one_hand;
        if (mode_changed_frame) {
            pending_lpad_press =
                (rising(deckglide::OSK_BTN_LPAD_PRESS) || pending_lpad_press) && lpad_active && lp;
            pending_rpad_press =
                (rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press) && rpad_active && rp;
        }
        if (!g_running) { prev_btns = b; return; } // CLOSE from rollover/touch-loss end_glide above
        if (!was_split && rising(deckglide::OSK_BTN_LPAD_PRESS) && rising(deckglide::OSK_BTN_RPAD_PRESS) &&
            lpad_active && rpad_active)
            pending_rpad_press = true; // L begins the glide below; R defers to rollover next frame
        if (rising(deckglide::OSK_BTN_LPAD_PRESS) && lpad_active && glide_active && pad_glide_side < 0)
            pending_lpad_press = true; // trig/touch glide owns the frame; defer to its end
        if (rising(deckglide::OSK_BTN_RPAD_PRESS) && rpad_active && glide_active && pad_glide_side < 0)
            pending_rpad_press = true;
        if (was_split && !mode_changed_frame) {
            if ((rising(deckglide::OSK_BTN_LPAD_PRESS) || pending_lpad_press) && lpad_active &&
                !glide_active) {
                eff_rising &= ~deckglide::OSK_BTN_LPAD_PRESS;
                pending_lpad_press = false;
                snap_pad(true); // re-project: pending may predate a mode toggle
                const int bi = hit_bar(lpad_cx, lpad_cy); // fresh: bar may have refreshed this frame
                if (bi >= 0)      activate_bar_item(bi, 1, true);
                else if (lpad_key >= 0) trigger_key(lpad_key, 1);
            }
            if (!g_running) { prev_btns = b; return; }
            if (effective_split() != was_split || one_hand != frame_one_hand) {
                // L click toggled the mode this frame: defer a held R press
                // to next frame under the new layout instead of firing it
                // against rebuilt rects with pre-toggle coordinates.
                if ((rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press) && rpad_active && rp)
                    pending_rpad_press = true;
                eff_rising &= ~deckglide::OSK_BTN_RPAD_PRESS;
            } else if ((rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press) && rpad_active &&
                !glide_active) {
                eff_rising &= ~deckglide::OSK_BTN_RPAD_PRESS;
                pending_rpad_press = false;
                snap_pad(false);
                const int bi = hit_bar(rpad_cx, rpad_cy);
                if (bi >= 0)      activate_bar_item(bi, 0, true);
                else if (rpad_key >= 0) trigger_key(rpad_key, 0);
            }
        }
        if (!was_split && !mode_changed_frame &&
            (rising(deckglide::OSK_BTN_LPAD_PRESS) || pending_lpad_press) &&
            lpad_active && !glide_active) {
            if (!rising(deckglide::OSK_BTN_LPAD_PRESS)) snap_pad(true);
            pending_lpad_press = false;
            if (pad_glide_side >= 0) {
                pending_lpad_press = true; // rollover consumes it next frame (bar taps defer too)
            } else if (const int bi = hit_bar(lpad_cx, lpad_cy); bi >= 0) {
                activate_bar_item(bi, 1, true);
            } else if (begin_glide(lpad_cx, lpad_cy, GlideSource::PAD)) {
                pad_glide_side = 1;
                pad_glide_locked = false;
                pad_glide_vx = pad_glide_vy = 0.0;
                pad_glide_prev_x = frm.lpad_x;
                pad_glide_prev_y = frm.lpad_y;
                pad_glide_cx = lpad_cx;
                pad_glide_cy = lpad_cy;
                send_haptic(1, 0);
            }
        }
        if (!g_running) { prev_btns = b; return; }
        bool rpad_blocked_by_mode = mode_changed_frame;
        if (effective_split() != was_split || one_hand != frame_one_hand) {
            // L-pad SmartBar Layout pill switched modes this frame: defer a held
            // R-pad press to next frame under the rebuilt layout.
            if ((rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press) && rpad_active)
                pending_rpad_press = true;
            eff_rising &= ~deckglide::OSK_BTN_RPAD_PRESS;
            rpad_blocked_by_mode = true;
        }
        if (!was_split && !rpad_blocked_by_mode &&
            (rising(deckglide::OSK_BTN_RPAD_PRESS) || pending_rpad_press) &&
            rpad_active && !glide_active) {
            if (!rising(deckglide::OSK_BTN_RPAD_PRESS)) snap_pad(false);
            pending_rpad_press = false;
            if (pad_glide_side >= 0) {
                pending_rpad_press = true; // left pad began this same frame; rollover next frame
            } else if (const int bi = hit_bar(rpad_cx, rpad_cy); bi >= 0) {
                activate_bar_item(bi, 0, true);
            } else if (begin_glide(rpad_cx, rpad_cy, GlideSource::PAD)) {
                pad_glide_side = 0;
                pad_glide_locked = false;
                pad_glide_vx = pad_glide_vy = 0.0;
                pad_glide_prev_x = frm.rpad_x;
                pad_glide_prev_y = frm.rpad_y;
                pad_glide_cx = rpad_cx;
                pad_glide_cy = rpad_cy;
                send_haptic(0, 0);
            }
        }

        if (!g_running) { prev_btns = b; return; } // CLOSE from click sections above
        // Decoupled L2 / R2 Trigger Actuation & Friction-Free 1:1 Trigger Hold-and-Glide:
        // - When pad is touched: press trigger to tap key/SmartBar OR hold trigger while gliding
        //   across keys with zero thumb downward press friction (works in Full & Split modes, with
        //   instant dual-trigger rollover when the opposite trigger fires before 24px!).
        // - When pad is untouched: L2 = Backspace, R2 = Enter.
        const bool l2_down = (b & deckglide::OSK_BTN_L2) != 0;
        const bool r2_down = (b & deckglide::OSK_BTN_R2) != 0;
        const bool l2_fall = !l2_down && ((prev_btns & deckglide::OSK_BTN_L2) != 0);
        const bool r2_fall = !r2_down && ((prev_btns & deckglide::OSK_BTN_R2) != 0);

        if (rising(deckglide::OSK_BTN_L2)) {
            trig_l_armed = true;
            if (lpad_active) {
                const bool split_before = effective_split();
                const OneHandSide oh_before = one_hand;
                if (glide_active && glide_source == GlideSource::TRIG_R && glide_len < 24.0) {
                    end_glide(rpad_cx, rpad_cy, GlideSource::TRIG_R, 0, false);
                }
                if (!glide_active && g_running && effective_split() == split_before &&
                    one_hand == oh_before) {
                    snap_pad(true); // re-project under current layout before seeding the trail
                    begin_glide(lpad_cx, lpad_cy, GlideSource::TRIG_L);
                    send_haptic(1, 0);
                }
            } else if (!glide_active) {
                clear_suggestions();
                double_space.reset();
                correction_undo = {};
                last_commit = {};
                send_chord_key(KEY_BACKSPACE);
                send_haptic(1, 650);
                update_prefix_suggestions();
                refresh_smart_bar();
            }
        } else if (l2_down && lt_rising && lt && !glide_active && trig_l_armed) {
            // Thumb slipped off and re-touched while L2 still held: restart
            // the trigger glide instead of losing the whole gesture.
            snap_pad(true);
            begin_glide(lpad_cx, lpad_cy, GlideSource::TRIG_L);
            send_haptic(1, 0);
        } else if (l2_down && glide_active && glide_source == GlideSource::TRIG_L && lpad_active) {
            update_glide(lpad_cx, lpad_cy, GlideSource::TRIG_L, 1);
        } else if (l2_fall && glide_active && glide_source == GlideSource::TRIG_L) {
            const bool split_before = effective_split();
            const OneHandSide oh_before = one_hand;
            end_glide(lpad_cx, lpad_cy, GlideSource::TRIG_L, 1, glide_len >= 28.0);
            if (pending_lpad_press && g_running && effective_split() == split_before &&
                one_hand == oh_before) {
                pending_lpad_press = false;
                pending_lpad_since_ms_ = -1;
                snap_pad(true);
                if (const int bi = hit_bar(lpad_cx, lpad_cy); bi >= 0)
                    activate_bar_item(bi, 1, true);
                else if (lpad_key >= 0) trigger_key(lpad_key, 1);
            }
            if (!g_running) { prev_btns = b; return; }
        }

        if (!g_running) { prev_btns = b; return; } // CLOSE from L2 section (incl. its rollover end_glide)
        if (rising(deckglide::OSK_BTN_R2)) {
            trig_r_armed = true;
            if (rpad_active) {
                const bool split_before = effective_split();
                const OneHandSide oh_before = one_hand;
                if (glide_active && glide_source == GlideSource::TRIG_L && glide_len < 24.0) {
                    end_glide(lpad_cx, lpad_cy, GlideSource::TRIG_L, 1, false);
                }
                if (!glide_active && g_running && effective_split() == split_before &&
                    one_hand == oh_before) {
                    snap_pad(false);
                    begin_glide(rpad_cx, rpad_cy, GlideSource::TRIG_R);
                    send_haptic(0, 0);
                }
            } else if (!glide_active) {
                clear_suggestions();
                double_space.reset();
                correction_undo = {};
                last_commit = {};
                send_chord_key(KEY_ENTER);
                send_haptic(0, 750);
                refresh_smart_bar();
            }
        } else if (r2_down && rt_rising && rt && !glide_active && trig_r_armed) {
            snap_pad(false);
            begin_glide(rpad_cx, rpad_cy, GlideSource::TRIG_R);
            send_haptic(0, 0);
        } else if (r2_down && glide_active && glide_source == GlideSource::TRIG_R && rpad_active) {
            update_glide(rpad_cx, rpad_cy, GlideSource::TRIG_R, 0);
        } else if (r2_fall && glide_active && glide_source == GlideSource::TRIG_R) {
            const bool split_before = effective_split();
            const OneHandSide oh_before = one_hand;
            end_glide(rpad_cx, rpad_cy, GlideSource::TRIG_R, 0, glide_len >= 28.0);
            if (pending_rpad_press && g_running && effective_split() == split_before &&
                one_hand == oh_before) {
                pending_rpad_press = false;
                pending_rpad_since_ms_ = -1;
                snap_pad(false);
                if (const int bi = hit_bar(rpad_cx, rpad_cy); bi >= 0)
                    activate_bar_item(bi, 0, true);
                else if (rpad_key >= 0) trigger_key(rpad_key, 0);
            }
            if (!g_running) { prev_btns = b; return; }
        }

        if (!lp) { pending_lpad_press = false; pending_lpad_since_ms_ = -1; }
        if (!rp) { pending_rpad_press = false; pending_rpad_since_ms_ = -1; }
        prev_btns = b;
    }

    ShmBuffer x11_meta{};

    void render() {
        if (!configured) return;
        ShmBuffer* sb = nullptr;
        unsigned char* target_pixels = nullptr;
        if (use_x11) {
            if (!x11_backend.is_active()) return;
            sb = &x11_meta;
            target_pixels = x11_backend.data();
        } else {
            if (!shm || !surface) return;
            sb = !buffers[0].busy ? &buffers[0] : (!buffers[1].busy ? &buffers[1] : nullptr);
            if (!sb) return;
            if (!sb->buffer || sb->width != width || sb->height != height) {
                if (!alloc_shm_buffer(shm, *sb, width, height)) return;
            }
            target_pixels = static_cast<unsigned char*>(sb->data);
        }

        const auto now = Clock::now();
        if (flash_key >= 0 && now >= flash_until) flash_key = -1;
        const int eff_focus = (!lpad_active && !rpad_active) ? find_key_idx(focus_row, focus_col) : -1;
        const bool drawing_glide = (glide_active && glide_len >= 28.0 && glide_trail.size() >= 2);

        // Compute dirty damage bounding box when static plate state matches this buffer's last generation
        DamageBox cur_glide_dmg{};
        if (drawing_glide) {
            const size_t total = glide_trail.size();
            const size_t start_i = (total > 32) ? (total - 32) : 0;
            for (size_t i = start_i; i < total; ++i) {
                cur_glide_dmg.include_rect(glide_trail[i].x - 1.0, glide_trail[i].y - 1.0,
                                           2.0, 2.0, width, height, 12);
            }
        }
        const bool full_repaint = (sb->plate_gen != plate_gen);
        DamageBox dmg;
        if (full_repaint) {
            dmg = {0, 0, width, height};
        } else {
            auto add_key_idx = [&](int kidx) {
                if (kidx >= 0 && kidx < static_cast<int>(keys.size())) {
                    const auto& r = keys[kidx];
                    dmg.include_rect(r.x, r.y, r.w, r.h, width, height, 4);
                }
            };
            auto add_bar_idx = [&](int bidx) {
                if (bidx >= 0 && bidx < static_cast<int>(bar_rects.size())) {
                    const auto& r = bar_rects[bidx];
                    dmg.include_rect(r.x, r.y, r.w, r.h, width, height, 4);
                }
            };
            if (sb->had_glide && !sb->prev_glide_dmg.empty()) {
                dmg.include_rect(sb->prev_glide_dmg.x0, sb->prev_glide_dmg.y0,
                                 sb->prev_glide_dmg.x1 - sb->prev_glide_dmg.x0,
                                 sb->prev_glide_dmg.y1 - sb->prev_glide_dmg.y0, width, height, 0);
            }
            if (drawing_glide && !cur_glide_dmg.empty()) {
                dmg.include_rect(cur_glide_dmg.x0, cur_glide_dmg.y0,
                                 cur_glide_dmg.x1 - cur_glide_dmg.x0,
                                 cur_glide_dmg.y1 - cur_glide_dmg.y0, width, height, 0);
            }
            if (sb->had_lpad) dmg.include_rect(sb->prev_lcx - 25.0, sb->prev_lcy - 25.0, 50.0, 50.0, width, height, 2);
            if (lpad_active)  dmg.include_rect(lpad_cx - 25.0, lpad_cy - 25.0, 50.0, 50.0, width, height, 2);
            if (sb->had_rpad) dmg.include_rect(sb->prev_rcx - 25.0, sb->prev_rcy - 25.0, 50.0, 50.0, width, height, 2);
            if (rpad_active)  dmg.include_rect(rpad_cx - 25.0, rpad_cy - 25.0, 50.0, 50.0, width, height, 2);
            if (sb->prev_lkey != lpad_key)   { add_key_idx(sb->prev_lkey);  add_key_idx(lpad_key); }
            if (sb->prev_rkey != rpad_key)   { add_key_idx(sb->prev_rkey);  add_key_idx(rpad_key); }
            if (sb->prev_focus != eff_focus) { add_key_idx(sb->prev_focus); add_key_idx(eff_focus); }
            if (sb->prev_flash != flash_key) { add_key_idx(sb->prev_flash); add_key_idx(flash_key); }
            if (sb->prev_lbar != lpad_bar)   { add_bar_idx(sb->prev_lbar);  add_bar_idx(lpad_bar); }
            if (sb->prev_rbar != rpad_bar)   { add_bar_idx(sb->prev_rbar);  add_bar_idx(rpad_bar); }
            if (dmg.empty()) {
                needs_redraw = false;
                return;
            }
        }

        cairo_surface_t* cs = cairo_image_surface_create_for_data(
            target_pixels, CAIRO_FORMAT_ARGB32, width, height, width * 4);
        cairo_t* cr = cairo_create(cs);

        if (!full_repaint) {
            cairo_rectangle(cr, dmg.x0, dmg.y0, dmg.x1 - dmg.x0, dmg.y1 - dmg.y0);
            cairo_clip(cr);
        }

        const bool is_ghost = (opacity_mode == 2);
        const bool is_trans = (opacity_mode == 1);
        const double panel_alpha = is_ghost ? 0.05 : (is_trans ? 0.48 : 0.96);
        const double key_alpha   = is_ghost ? 0.10 : (is_trans ? 0.56 : 0.98);
        const double mod_alpha   = is_ghost ? 0.12 : (is_trans ? 0.52 : 0.98);

        // Background (full bar or two floating iPad-style split panels with transparent center gap)
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        if (effective_split()) {
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
            cairo_paint(cr);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

            auto draw_panel = [&](const deckglide::osk::PanelRect& p) {
                draw_rounded_rect(cr, p.x, p.y, p.w, p.h, 14.0);
                cairo_set_source_rgba(cr, 0.075, 0.09, 0.12, panel_alpha);
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.22, 0.71, 1.0, is_ghost ? 0.65 : 0.45);
                cairo_set_line_width(cr, 1.5);
                cairo_stroke(cr);
            };
            draw_panel(left_panel);
            draw_panel(right_panel);
        } else {
            cairo_set_source_rgba(cr, 0.075, 0.09, 0.12, panel_alpha);
            cairo_paint(cr);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

            // Subtle accent border on edge facing desktop
            cairo_set_source_rgba(cr, 0.22, 0.71, 1.0, is_ghost ? 0.70 : 0.55);
            cairo_rectangle(cr, 0, top_anchored ? (height - 2) : 0, width, 2);
            cairo_fill(cr);
        }

        const int focused_idx = find_key_idx(focus_row, focus_col);
        const bool upper_letters = effective_upper();
        const bool upper_other   = shift_mod.is_active();

        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);

        for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
            const auto& kr = keys[i];
            if (!full_repaint &&
                (kr.x + kr.w < dmg.x0 - 2 || kr.x > dmg.x1 + 2 ||
                 kr.y + kr.h < dmg.y0 - 2 || kr.y > dmg.y1 + 2)) {
                continue;
            }
            const auto* kd = kr.def;
            const bool is_flash = (i == flash_key);
            const bool is_pad_hover = (i == lpad_key || i == rpad_key);
            const bool is_focus = (i == focused_idx && !lpad_active && !rpad_active);
            const bool is_shift_key = (kd->special == deckglide::osk::SpecialKey::SHIFT && !(symbols && kd->sym_code != 0));
            const int macro_slot = macro_slot_of(kd->special);
            const bool is_macro_key = (macro_slot >= 0);
            const bool is_close_key = (kd->special == deckglide::osk::SpecialKey::CLOSE);
            const bool is_macro_picking = (is_macro_key && bar_mode == BarMode::MacroPicker && macro_picker_slot == macro_slot);
            const bool is_active_mod =
                (is_shift_key && upper_letters) ||
                (kd->special == deckglide::osk::SpecialKey::CTRL && ctrl_mod.is_active()) ||
                (kd->special == deckglide::osk::SpecialKey::ALT &&
                 ((symbols && kd->sym && std::strcmp(kd->sym, "Super") == 0) ? meta_mod.is_active() : alt_mod.is_active())) ||
                (kd->special == deckglide::osk::SpecialKey::SUPER && meta_mod.is_active()) ||
                (kd->special == deckglide::osk::SpecialKey::SYMBOLS && symbols) ||
                (kd->special == deckglide::osk::SpecialKey::SPLIT && effective_split()) ||
                (kd->special == deckglide::osk::SpecialKey::ONEHAND && one_hand_active()) ||
                (kd->special == deckglide::osk::SpecialKey::LAYOUT && bar_mode == BarMode::LayoutStrip) ||
                is_macro_picking;

            // Key fill (v5 calm slate hierarchy)
            draw_rounded_rect(cr, kr.x, kr.y, kr.w, kr.h, 8.0);
            if (is_flash) {
                cairo_set_source_rgba(cr, 0.22, 0.56, 0.80, is_ghost ? 0.78 : 0.96);
            } else if (is_active_mod) {
                cairo_set_source_rgba(cr, 0.129, 0.376, 0.557, is_ghost ? 0.62 : 0.96);
            } else if (is_pad_hover) {
                cairo_set_source_rgba(cr, 0.21, 0.31, 0.43, is_ghost ? 0.40 : (is_trans ? 0.74 : 0.98));
            } else if (is_focus) {
                cairo_set_source_rgba(cr, 0.19, 0.28, 0.39, is_ghost ? 0.36 : (is_trans ? 0.70 : 0.98));
            } else if (is_close_key) {
                cairo_set_source_rgba(cr, 0.212, 0.125, 0.153, mod_alpha);
            } else if (is_macro_key) {
                cairo_set_source_rgba(cr, 0.129, 0.149, 0.239, mod_alpha);
            } else if (kd->is_mod) {
                cairo_set_source_rgba(cr, 0.094, 0.118, 0.157, mod_alpha);
            } else {
                cairo_set_source_rgba(cr, 0.145, 0.173, 0.220, key_alpha);
            }
            cairo_fill_preserve(cr);

            // Key border
            if (is_focus || is_pad_hover) {
                cairo_set_source_rgba(cr, 0.36, 0.72, 0.93, 0.96);
                cairo_set_line_width(cr, 2.0);
            } else if (is_active_mod) {
                cairo_set_source_rgba(cr, 0.36, 0.72, 0.93, 0.92);
                cairo_set_line_width(cr, 1.4);
            } else if (is_ghost) {
                cairo_set_source_rgba(cr, 0.45, 0.78, 0.96, 0.55);
                cairo_set_line_width(cr, 1.35);
            } else if (is_close_key) {
                cairo_set_source_rgba(cr, 0.549, 0.306, 0.365, is_trans ? 0.85 : 0.92);
                cairo_set_line_width(cr, 1.15);
            } else if (is_macro_key) {
                cairo_set_source_rgba(cr, 0.353, 0.408, 0.651, is_trans ? 0.85 : 0.90);
                cairo_set_line_width(cr, 1.15);
            } else if (kd->is_mod) {
                cairo_set_source_rgba(cr, 0.165, 0.204, 0.267, is_trans ? 0.85 : 0.95);
                cairo_set_line_width(cr, 1.0);
            } else {
                cairo_set_source_rgba(cr, 0.220, 0.263, 0.337, is_trans ? 0.80 : 0.95);
                cairo_set_line_width(cr, 1.0);
            }
            cairo_stroke(cr);

            // Label (or crisp Cairo vector arrows for arrow keys — zero font fallback issues)
            const bool key_upper = is_ascii_letter_key(kd) ? upper_letters : upper_other;
            const char* lbl = symbols ? kd->sym : (key_upper ? kd->upper : kd->lower);
            if (is_macro_key) {
                lbl = deckglide::osk::find_macro_by_id(macro_ids[static_cast<size_t>(macro_slot)]).label;
            } else if (is_shift_key && shift_mod.is_locked()) {
                lbl = "CAPS";
            } else if (kd->special == deckglide::osk::SpecialKey::CTRL && ctrl_mod.is_locked()) {
                lbl = "CTRL*";
            } else if (kd->special == deckglide::osk::SpecialKey::ALT &&
                       !(symbols && kd->sym && std::strcmp(kd->sym, "Super") == 0) && alt_mod.is_locked()) {
                lbl = "ALT*";
            } else if (kd->special == deckglide::osk::SpecialKey::ALT &&
                       symbols && kd->sym && std::strcmp(kd->sym, "Super") == 0 && meta_mod.is_locked()) {
                lbl = "SUP*";
            }

            // Decide whether and how to draw the top-right controller badge before
            // fitting the main label, so narrow keys (one-hand / split mode) never
            // overlap badge and label text.
            const bool show_full_badge = (kd->badge != nullptr && kr.w >= 76.0);
            const bool show_compact_badge = (kd->badge != nullptr && !show_full_badge && kr.w >= 54.0);
            bool draw_badge = false;
            double badge_fs = 10.5, badge_bh = 18.0, badge_bw = 18.0, badge_bx = 0.0, badge_by = 0.0;
            double badge_inset_x = 6.0, badge_inset_y = 5.0;
            cairo_text_extents_t bext{};
            if (show_full_badge || show_compact_badge) {
                badge_fs = show_full_badge ? 10.5 : 8.5;
                badge_bh = show_full_badge ? 18.0 : 14.0;
                badge_inset_x = show_full_badge ? 6.0 : 3.0;
                badge_inset_y = show_full_badge ? 5.0 : 3.0;
                cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, badge_fs);
                cairo_text_extents(cr, kd->badge, &bext);
                const bool single_char = (std::strlen(kd->badge) == 1);
                badge_bw = single_char ? badge_bh
                                       : std::max(show_full_badge ? 24.0 : 18.0,
                                                  bext.width + (show_full_badge ? 10.0 : 6.0));
                if (show_full_badge || badge_bw <= kr.w * 0.62) {
                    badge_bx = kr.x + kr.w - badge_bw - badge_inset_x;
                    badge_by = kr.y + badge_inset_y;
                    draw_badge = true;
                }
            }

            if (is_flash || is_macro_picking) cairo_set_source_rgb(cr, 0.96, 0.98, 1.0);
            else if (is_close_key)            cairo_set_source_rgb(cr, 0.945, 0.831, 0.863);
            else if (is_macro_key)            cairo_set_source_rgb(cr, 0.867, 0.890, 0.984);
            else                              cairo_set_source_rgb(cr, 0.902, 0.922, 0.953);

            if (kd->code == KEY_LEFT || kd->code == KEY_RIGHT ||
                kd->code == KEY_UP   || kd->code == KEY_DOWN) {
                const double cx = kr.x + kr.w * 0.5;
                const double cy = kr.y + kr.h * 0.5;
                const double s = std::clamp(std::min(kr.w, kr.h) * 0.20, 4.0, 7.0);
                cairo_new_path(cr);
                if (kd->code == KEY_LEFT) {
                    cairo_move_to(cr, cx - s, cy);
                    cairo_line_to(cr, cx + s * 0.7, cy - s * 0.85);
                    cairo_line_to(cr, cx + s * 0.7, cy + s * 0.85);
                } else if (kd->code == KEY_RIGHT) {
                    cairo_move_to(cr, cx + s, cy);
                    cairo_line_to(cr, cx - s * 0.7, cy - s * 0.85);
                    cairo_line_to(cr, cx - s * 0.7, cy + s * 0.85);
                } else if (kd->code == KEY_UP) {
                    cairo_move_to(cr, cx, cy - s);
                    cairo_line_to(cr, cx - s * 0.85, cy + s * 0.7);
                    cairo_line_to(cr, cx + s * 0.85, cy + s * 0.7);
                } else {
                    cairo_move_to(cr, cx, cy + s);
                    cairo_line_to(cr, cx - s * 0.85, cy - s * 0.7);
                    cairo_line_to(cr, cx + s * 0.85, cy - s * 0.7);
                }
                cairo_close_path(cr);
                if (is_ghost && !is_flash) {
                    cairo_set_source_rgba(cr, 0.02, 0.04, 0.07, 0.88);
                    cairo_set_line_width(cr, 2.6);
                    cairo_stroke_preserve(cr);
                    cairo_set_source_rgb(cr, 0.92, 0.96, 1.0);
                }
                cairo_fill(cr);
            } else if (kd->special == deckglide::osk::SpecialKey::SUPER) {
                // Crisp Cairo 2x2 rounded-square OS/Super icon (no Unicode tofu,
                // instantly recognizable to Windows, Linux, and ChromeOS users).
                const double cx = kr.x + kr.w * 0.5;
                const double cy = kr.y + kr.h * 0.5;
                const double cell = std::clamp(std::min(kr.w, kr.h) * 0.145, 5.5, 7.5);
                const double gap = 2.4;
                const double total = cell * 2.0 + gap;
                const double x0 = cx - total * 0.5;
                const double y0 = cy - total * 0.5;
                cairo_new_path(cr);
                for (int ri = 0; ri < 2; ++ri) {
                    for (int ci = 0; ci < 2; ++ci) {
                        draw_rounded_rect(cr, x0 + ci * (cell + gap), y0 + ri * (cell + gap), cell, cell, 1.3);
                        if (is_ghost && !is_flash) {
                            cairo_set_source_rgba(cr, 0.02, 0.04, 0.07, 0.88);
                            cairo_set_line_width(cr, 2.4);
                            cairo_stroke_preserve(cr);
                            cairo_set_source_rgb(cr, 0.92, 0.96, 1.0);
                        }
                        cairo_fill(cr);
                    }
                }
                if (meta_mod.is_locked()) {
                    cairo_set_source_rgb(cr, 0.96, 0.98, 1.0);
                    cairo_arc(cr, x0 + total + 5.0, y0 + 2.0, 2.0, 0.0, 6.283185);
                    cairo_fill(cr);
                }
            } else {
                const double base_fs = (height <= 300) ? 18.0 : 20.0;
                double fs = std::strlen(lbl) > 2 ? (base_fs - 4.5) : base_fs;
                cairo_set_font_size(cr, fs);
                cairo_text_extents_t ext{};
                cairo_text_extents(cr, lbl, &ext);
                // Auto-fit label strictly inside the key rect (handles one-hand & split widths).
                const double max_tw = std::max(8.0, kr.w - 8.0);
                const double badge_reserve = (draw_badge && !show_full_badge) ? (badge_bh * 0.65) : 0.0;
                const double max_th = std::max(8.0, kr.h - 10.0 - badge_reserve);
                double scale = 1.0;
                if (ext.width > max_tw && ext.width > 0.0)
                    scale = std::min(scale, max_tw / ext.width);
                if (ext.height > max_th && ext.height > 0.0)
                    scale = std::min(scale, max_th / ext.height);
                if (scale < 1.0) {
                    fs = std::max(7.5, fs * scale * 0.96);
                    cairo_set_font_size(cr, fs);
                    cairo_text_extents(cr, lbl, &ext);
                }
                const double label_cy = kr.y + kr.h * 0.5 + badge_reserve * 0.5;
                double tx = kr.x + (kr.w - ext.width) * 0.5 - ext.x_bearing;
                double ty = label_cy - ext.height * 0.5 - ext.y_bearing;
                cairo_save(cr);
                cairo_rectangle(cr, kr.x + 2.0, kr.y + 2.0,
                                std::max(0.0, kr.w - 4.0), std::max(0.0, kr.h - 4.0));
                cairo_clip(cr);
                if (is_ghost && !is_flash) {
                    cairo_move_to(cr, tx, ty);
                    cairo_text_path(cr, lbl);
                    cairo_set_source_rgba(cr, 0.02, 0.04, 0.07, 0.88);
                    cairo_set_line_width(cr, 2.6);
                    cairo_stroke_preserve(cr);
                    cairo_set_source_rgb(cr, 0.96, 0.98, 1.0);
                    cairo_fill(cr);
                } else {
                    cairo_move_to(cr, tx, ty);
                    cairo_show_text(cr, lbl);
                }
                cairo_restore(cr);
                if (is_macro_key) {
                    // Subtle bottom-right "···" hint for long-press macro swap
                    cairo_set_source_rgba(cr, 0.867, 0.890, 0.984, 0.42);
                    for (int di = 0; di < 3; ++di) {
                        cairo_new_sub_path(cr);
                        cairo_arc(cr, kr.x + kr.w - 8.5 - di * 4.5, kr.y + kr.h - 6.0, 1.15, 0.0, 6.283185);
                    }
                    cairo_fill(cr);
                }
            }

            // Draw Steam Deck-style controller button badge in the top-right corner of the key
            if (draw_badge) {
                cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, badge_fs);
                const bool single_char = (std::strlen(kd->badge) == 1);
                draw_rounded_rect(cr, badge_bx, badge_by, badge_bw, badge_bh,
                                  single_char ? (badge_bh * 0.5) : 5.0);
                cairo_set_source_rgba(cr, 0.88, 0.92, 0.96, is_flash ? 0.35 : 0.90);
                cairo_fill(cr);

                cairo_set_source_rgb(cr, 0.08, 0.10, 0.14);
                cairo_move_to(cr, badge_bx + (badge_bw - bext.width) * 0.5 - bext.x_bearing,
                              badge_by + (badge_bh - bext.height) * 0.5 - bext.y_bearing);
                cairo_show_text(cr, kd->badge);
            }
        }

        // Draw top SmartBar (v5 cohesive slate palette: cerulean words, teal keep/undo,
        // indigo macro picker, muted dusty-rose del word / Close)
        if (!bar_items.empty() && bar_items.size() == bar_rects.size()) {
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 15.0);
            const size_t first_word_idx = [&]() {
                for (size_t k = 0; k < bar_items.size(); ++k)
                    if (bar_items[k].kind == deckglide::osk::BarKind::WORD) return k;
                return bar_items.size();
            }();
            for (size_t i = 0; i < bar_items.size(); ++i) {
                const auto& item = bar_items[i];
                const auto& r = bar_rects[i];
                const bool bar_hovered = (static_cast<int>(i) == lpad_bar || static_cast<int>(i) == rpad_bar);
                const bool is_layout_active = (item.action == deckglide::osk::BarAction::OPEN_LAYOUT && bar_mode == BarMode::LayoutStrip);
                const bool is_mode_active =
                    (item.action == deckglide::osk::BarAction::LAYOUT_FULL && !effective_split() && !one_hand_active()) ||
                    (item.action == deckglide::osk::BarAction::LAYOUT_SPLIT && effective_split()) ||
                    (item.action == deckglide::osk::BarAction::LAYOUT_1H_LEFT && one_hand == OneHandSide::Left) ||
                    (item.action == deckglide::osk::BarAction::LAYOUT_1H_RIGHT && one_hand == OneHandSide::Right) ||
                    (item.action == deckglide::osk::BarAction::MACRO_PICK && macro_picker_slot >= 0 && macro_picker_slot < 3 &&
                     item.payload == macro_ids[static_cast<size_t>(macro_picker_slot)]);
                const bool is_del_or_close =
                    item.action == deckglide::osk::BarAction::WORD_DELETE ||
                    item.action == deckglide::osk::BarAction::LAYOUT_CLOSE;
                const bool is_ctx =
                    item.action == deckglide::osk::BarAction::KEEP_ORIGINAL ||
                    item.action == deckglide::osk::BarAction::UNDO_COMMIT;
                const bool is_macro_pill = (item.action == deckglide::osk::BarAction::MACRO_PICK);

                draw_rounded_rect(cr, r.x, r.y, r.w, r.h, 12.0);
                if (item.kind == deckglide::osk::BarKind::ACTION && is_del_or_close) {
                    if (bar_hovered) cairo_set_source_rgba(cr, 0.30, 0.165, 0.205, 0.98);
                    else             cairo_set_source_rgba(cr, 0.212, 0.125, 0.153, 0.96);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.549, 0.306, 0.365, 0.95);
                    cairo_set_line_width(cr, 1.25);
                    cairo_stroke(cr);
                    cairo_set_source_rgb(cr, 0.945, 0.831, 0.863);
                } else if (is_layout_active || is_mode_active) {
                    cairo_set_source_rgba(cr, bar_hovered ? 0.18 : 0.129, bar_hovered ? 0.45 : 0.376, bar_hovered ? 0.65 : 0.557, 0.98);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.361, 0.722, 0.933, 0.96);
                    cairo_set_line_width(cr, 1.5);
                    cairo_stroke(cr);
                    cairo_set_source_rgb(cr, 0.957, 0.980, 1.0);
                } else if (item.kind == deckglide::osk::BarKind::ACTION && is_ctx) {
                    if (bar_hovered) cairo_set_source_rgba(cr, 0.135, 0.27, 0.29, 0.98);
                    else             cairo_set_source_rgba(cr, 0.094, 0.200, 0.212, 0.96);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.271, 0.557, 0.576, 0.92);
                    cairo_set_line_width(cr, 1.25);
                    cairo_stroke(cr);
                    cairo_set_source_rgb(cr, 0.804, 0.922, 0.929);
                } else if (item.kind == deckglide::osk::BarKind::ACTION && is_macro_pill) {
                    if (bar_hovered) cairo_set_source_rgba(cr, 0.18, 0.21, 0.34, 0.98);
                    else             cairo_set_source_rgba(cr, 0.129, 0.149, 0.239, 0.96);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.353, 0.408, 0.651, 0.92);
                    cairo_set_line_width(cr, 1.2);
                    cairo_stroke(cr);
                    cairo_set_source_rgb(cr, 0.867, 0.890, 0.984);
                } else if (item.kind == deckglide::osk::BarKind::ACTION) {
                    if (bar_hovered) cairo_set_source_rgba(cr, 0.16, 0.21, 0.28, 0.98);
                    else             cairo_set_source_rgba(cr, 0.098, 0.122, 0.165, 0.96);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, 0.204, 0.243, 0.310, 0.92);
                    cairo_set_line_width(cr, 1.15);
                    cairo_stroke(cr);
                    cairo_set_source_rgb(cr, 0.902, 0.922, 0.953);
                } else {
                    const bool is_top_word = (i == first_word_idx);
                    if (bar_hovered)     cairo_set_source_rgba(cr, 0.18, 0.46, 0.66, 0.98);
                    else if (is_top_word) cairo_set_source_rgba(cr, 0.129, 0.376, 0.557, 0.96);
                    else                 cairo_set_source_rgba(cr, 0.102, 0.188, 0.267, 0.96);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgba(cr, is_top_word ? 0.361 : 0.235, is_top_word ? 0.722 : 0.478, is_top_word ? 0.933 : 0.651, 0.95);
                    cairo_set_line_width(cr, is_top_word ? 1.5 : 1.15);
                    cairo_stroke(cr);
                    if (is_top_word) cairo_set_source_rgb(cr, 0.957, 0.980, 1.0);
                    else             cairo_set_source_rgb(cr, 0.859, 0.918, 0.969);
                }

                const char* w = item.label.c_str();
                const bool show_r5 = (i == first_word_idx && item.kind == deckglide::osk::BarKind::WORD && r.w >= 96.0);
                const double text_shift = show_r5 ? -10.0 : 0.0;
                const double max_pw = std::max(12.0, r.w - (show_r5 ? 36.0 : 12.0));
                double pfs = 16.0;
                cairo_set_font_size(cr, pfs);
                cairo_text_extents_t wext{};
                cairo_text_extents(cr, w, &wext);
                if (wext.width > max_pw && wext.width > 0.0) {
                    pfs = std::max(10.0, pfs * (max_pw / wext.width) * 0.96);
                    cairo_set_font_size(cr, pfs);
                    cairo_text_extents(cr, w, &wext);
                }
                cairo_save(cr);
                cairo_rectangle(cr, r.x + 6.0, r.y, std::max(0.0, r.w - 12.0), r.h);
                cairo_clip(cr);
                cairo_move_to(cr, r.x + (r.w - wext.width) * 0.5 - wext.x_bearing + text_shift,
                              r.y + (r.h - wext.height) * 0.5 - wext.y_bearing);
                cairo_show_text(cr, w);
                cairo_restore(cr);
                if (show_r5) {
                    const double bh = 15.0, bw = 22.0;
                    const double bx = r.x + r.w - bw - 6.0;
                    const double by = r.y + (r.h - bh) * 0.5;
                    draw_rounded_rect(cr, bx, by, bw, bh, 4.0);
                    cairo_set_source_rgba(cr, 0.90, 0.94, 0.98, 0.90);
                    cairo_fill(cr);
                    cairo_set_font_size(cr, 9.5);
                    cairo_text_extents_t bext{};
                    cairo_text_extents(cr, "R5", &bext);
                    cairo_set_source_rgb(cr, 0.08, 0.10, 0.14);
                    cairo_move_to(cr, bx + (bw - bext.width) * 0.5 - bext.x_bearing,
                                  by + (bh - bext.height) * 0.5 - bext.y_bearing);
                    cairo_show_text(cr, "R5");
                    cairo_set_font_size(cr, 14.5);
                }
            }
        } else if (!effective_split()) {
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 12.5);
            const char* hint = "DeckGlide OSK  |  Dual Trackpads  |  Glide / Tap Touchscreen";
            cairo_text_extents_t hext{};
            cairo_text_extents(cr, hint, &hext);
            cairo_set_source_rgba(cr, 0.52, 0.60, 0.70, 0.85);
            cairo_move_to(cr, (width - hext.width) * 0.5, 25.0);
            cairo_show_text(cr, hint);
        }

        // Draw glowing glide-typing trail ribbon
        if (glide_active && glide_len >= 28.0 && glide_trail.size() >= 2) {
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            const size_t total = glide_trail.size();
            const size_t start_i = (total > 32) ? (total - 32) : 0;
            for (size_t i = start_i + 1; i < total; ++i) {
                double t = static_cast<double>(i - start_i) / static_cast<double>(total - start_i);
                cairo_set_source_rgba(cr, 0.25, 0.82, 1.0, 0.20 + 0.75 * t);
                cairo_set_line_width(cr, 2.0 + 7.0 * t);
                cairo_move_to(cr, glide_trail[i - 1].x, glide_trail[i - 1].y);
                cairo_line_to(cr, glide_trail[i].x, glide_trail[i].y);
                cairo_stroke(cr);
            }
        }

        // Draw glowing dual-trackpad thumb cursors
        auto draw_thumb = [&](double cx, double cy) {
            cairo_pattern_t* grad = cairo_pattern_create_radial(cx, cy, 2.0, cx, cy, 24.0);
            cairo_pattern_add_color_stop_rgba(grad, 0.0, 0.35, 0.85, 1.0, 0.85);
            cairo_pattern_add_color_stop_rgba(grad, 0.5, 0.20, 0.70, 1.0, 0.30);
            cairo_pattern_add_color_stop_rgba(grad, 1.0, 0.20, 0.70, 1.0, 0.0);
            cairo_set_source(cr, grad);
            cairo_arc(cr, cx, cy, 24.0, 0, 2 * 3.14159265358979323846);
            cairo_fill(cr);
            cairo_pattern_destroy(grad);

            cairo_set_source_rgba(cr, 0.90, 0.98, 1.0, 0.95);
            cairo_arc(cr, cx, cy, 6.0, 0, 2 * 3.14159265358979323846);
            cairo_fill(cr);
        };
        if (lpad_active) draw_thumb(lpad_cx, lpad_cy);
        if (rpad_active) draw_thumb(rpad_cx, rpad_cy);

        cairo_destroy(cr);
        cairo_surface_destroy(cs);

        sb->plate_gen  = plate_gen;
        sb->had_lpad   = lpad_active;
        sb->had_rpad   = rpad_active;
        sb->prev_lcx   = lpad_cx;
        sb->prev_lcy   = lpad_cy;
        sb->prev_rcx   = rpad_cx;
        sb->prev_rcy   = rpad_cy;
        sb->prev_lkey  = lpad_key;
        sb->prev_rkey  = rpad_key;
        sb->prev_lbar  = lpad_bar;
        sb->prev_rbar  = rpad_bar;
        sb->prev_focus = eff_focus;
        sb->prev_flash = flash_key;
        sb->had_glide  = drawing_glide;
        sb->prev_glide_dmg = cur_glide_dmg;

        const int dx = dmg.x0, dy = dmg.y0, dw = dmg.x1 - dmg.x0, dh = dmg.y1 - dmg.y0;
        if (use_x11) {
            x11_backend.present_damage(dx, dy, dw, dh);
        } else {
            sb->busy = true;
            wl_surface_attach(surface, sb->buffer, 0, 0);
            if (compositor_ver >= 4) {
                wl_surface_damage_buffer(surface, dx, dy, dw, dh);
            } else {
                wl_surface_damage(surface, dx, dy, dw, dh);
            }
            wl_surface_commit(surface);
            wl_display_flush(display);
        }
        needs_redraw = false;
    }
};

// ---------------- Wayland Listeners ----------------

void touch_down(void* data, wl_touch*, uint32_t, uint32_t, wl_surface*, int32_t id,
                wl_fixed_t x, wl_fixed_t y) {
    auto* app = static_cast<OskApp*>(data);
    if (!g_running) return; // CLOSE requested earlier in this dispatch batch
    if (app->active_touch_id < 0 && !app->glide_active) {
        app->active_touch_id = id;
        app->begin_glide(wl_fixed_to_double(x), wl_fixed_to_double(y), OskApp::GlideSource::TOUCH);
    }
}
void touch_up(void* data, wl_touch*, uint32_t, uint32_t, int32_t id) {
    auto* app = static_cast<OskApp*>(data);
    if (app->active_touch_id == id) {
        double lx = app->glide_trail.empty() ? -1.0 : app->glide_trail.back().x;
        double ly = app->glide_trail.empty() ? -1.0 : app->glide_trail.back().y;
        app->end_glide(lx, ly, OskApp::GlideSource::TOUCH);
        app->active_touch_id = -1;
    }
}
void touch_motion(void* data, wl_touch*, uint32_t, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    auto* app = static_cast<OskApp*>(data);
    if (app->active_touch_id == id) {
        app->update_glide(wl_fixed_to_double(x), wl_fixed_to_double(y), OskApp::GlideSource::TOUCH);
    }
}
void touch_frame(void*, wl_touch*) {}
void touch_cancel(void* data, wl_touch*) {
    auto* app = static_cast<OskApp*>(data);
    app->active_touch_id = -1;
    app->cancel_glide(OskApp::GlideSource::TOUCH);
    app->invalidate_history_state();
}

const wl_touch_listener kTouchListener = {
    touch_down, touch_up, touch_motion, touch_frame, touch_cancel, nullptr, nullptr
};

void ptr_enter(void* data, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t x, wl_fixed_t y) {
    auto* app = static_cast<OskApp*>(data);
    app->ptr_x = wl_fixed_to_double(x);
    app->ptr_y = wl_fixed_to_double(y);
}
void ptr_leave(void* data, wl_pointer*, uint32_t, wl_surface*) {
    auto* app = static_cast<OskApp*>(data);
    app->invalidate_history_state();
    app->ptr_x = app->ptr_y = -1;
    if (app->ptr_dragging) {
        app->ptr_dragging = false;
        app->cancel_glide(OskApp::GlideSource::POINTER);
    }
}
void ptr_motion(void* data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) {
    auto* app = static_cast<OskApp*>(data);
    app->ptr_x = wl_fixed_to_double(x);
    app->ptr_y = wl_fixed_to_double(y);
    if (app->ptr_dragging) {
        app->update_glide(app->ptr_x, app->ptr_y, OskApp::GlideSource::POINTER);
    }
}
void ptr_button(void* data, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state) {
    auto* app = static_cast<OskApp*>(data);
    if (button == BTN_LEFT) {
        if (state == WL_POINTER_BUTTON_STATE_PRESSED && !app->glide_active && g_running) {
            app->ptr_dragging = true;
            app->begin_glide(app->ptr_x, app->ptr_y, OskApp::GlideSource::POINTER);
        } else if (state == WL_POINTER_BUTTON_STATE_RELEASED && app->ptr_dragging) {
            app->ptr_dragging = false;
            app->end_glide(app->ptr_x, app->ptr_y, OskApp::GlideSource::POINTER);
        }
    }
}
void ptr_axis(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {}
void ptr_frame(void*, wl_pointer*) {}
void ptr_axis_source(void*, wl_pointer*, uint32_t) {}
void ptr_axis_stop(void*, wl_pointer*, uint32_t, uint32_t) {}
void ptr_axis_discrete(void*, wl_pointer*, uint32_t, int32_t) {}

const wl_pointer_listener kPointerListener = {
    .enter                   = ptr_enter,
    .leave                   = ptr_leave,
    .motion                  = ptr_motion,
    .button                  = ptr_button,
    .axis                    = ptr_axis,
    .frame                   = ptr_frame,
    .axis_source             = ptr_axis_source,
    .axis_stop               = ptr_axis_stop,
    .axis_discrete           = ptr_axis_discrete,
    .axis_value120           = nullptr,
#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
    .axis_relative_direction = nullptr,
#endif
#ifdef WL_POINTER_WARP_SINCE_VERSION
    .warp                    = nullptr,
#endif
};

void release_touch(OskApp* app) {
    if (!app->touch) return;
    if (app->seat_ver >= 3) wl_touch_release(app->touch);
    else                    wl_touch_destroy(app->touch);
    app->touch = nullptr;
}

void release_pointer(OskApp* app) {
    if (!app->pointer) return;
    if (app->seat_ver >= 3) wl_pointer_release(app->pointer);
    else                    wl_pointer_destroy(app->pointer);
    app->pointer = nullptr;
}

void seat_caps(void* data, wl_seat* seat, uint32_t caps) {
    auto* app = static_cast<OskApp*>(data);
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app->touch) {
        app->touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(app->touch, &kTouchListener, app);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && app->touch) {
        release_touch(app);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->pointer) {
        app->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app->pointer, &kPointerListener, app);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && app->pointer) {
        release_pointer(app);
    }
}
void seat_name(void*, wl_seat*, const char*) {}

const wl_seat_listener kSeatListener = { seat_caps, seat_name };

void layer_configure(void* data, zwlr_layer_surface_v1* ls, uint32_t serial, uint32_t w, uint32_t h) {
    auto* app = static_cast<OskApp*>(data);
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) app->width = static_cast<int>(w);
    if (w > 0 && !app->one_hand_active()) app->full_width = static_cast<int>(w);
    if (h > 0) app->height = static_cast<int>(h);
    app->configured = true;
    app->rebuild_layout();
}
void layer_closed(void*, zwlr_layer_surface_v1*) {
    std::cerr << "[deckglide-osk] closing: layer surface closed by compositor\n";
    g_running = false;
}

const zwlr_layer_surface_v1_listener kLayerListener = { layer_configure, layer_closed };

void registry_global(void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t ver) {
    auto* app = static_cast<OskApp*>(data);
    if (std::strcmp(iface, wl_compositor_interface.name) == 0 && !app->compositor) {
        app->compositor_ver = std::min(ver, 4u);
        app->compositor = static_cast<wl_compositor*>(wl_registry_bind(reg, name, &wl_compositor_interface, app->compositor_ver));
    } else if (std::strcmp(iface, wl_shm_interface.name) == 0 && !app->shm) {
        app->shm = static_cast<wl_shm*>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
    } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !app->seat) {
        app->seat_ver = std::min(ver, 5u);
        app->seat = static_cast<wl_seat*>(wl_registry_bind(reg, name, &wl_seat_interface, app->seat_ver));
        wl_seat_add_listener(app->seat, &kSeatListener, app);
    } else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0 && !app->layer_shell) {
        app->layer_shell = static_cast<zwlr_layer_shell_v1*>(wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1));
    }
}
void registry_remove(void*, wl_registry*, uint32_t) {}

const wl_registry_listener kRegistryListener = { registry_global, registry_remove };

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--compile-dict") == 0) {
        if (!deckglide::osk::GlideEngine::compile_dictionary_file(argv[2], argv[3])) {
            std::cerr << "[deckglide-osk] failed to compile dictionary: " << argv[2] << "\n";
            return 1;
        }
        return 0;
    }
    install_signals();

    OskApp app;
    std::error_code cfg_ec0;
    auto cfg_mtime = std::filesystem::last_write_time(deckglide::default_config_path(), cfg_ec0);
    auto cfg = deckglide::load_config(deckglide::default_config_path());
    app.height           = cfg.osk_height;
    app.opacity_mode     = cfg.osk_opacity_mode;
    app.exclusive_zone   = cfg.osk_exclusive_zone;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--top") == 0) app.top_anchored = true;
    }
    app.split_mode       = cfg.osk_split;
    app.full_height      = cfg.osk_height;
    app.one_hand_w       = cfg.osk_one_hand_width;
    app.one_hand_h       = cfg.osk_one_hand_height;
    app.one_hand = cfg.osk_one_hand == "left" ? OskApp::OneHandSide::Left
                   : cfg.osk_one_hand == "right" ? OskApp::OneHandSide::Right
                                                  : OskApp::OneHandSide::Off;
    app.pad_dpi          = cfg.osk_pad_dpi;
    app.pad_overlap      = cfg.osk_pad_overlap;
    app.lpad_click_force = cfg.lpad_click_force;
    app.rpad_click_force = cfg.rpad_click_force;
    app.auto_capitalize     = cfg.osk_auto_capitalize;
    app.double_space_period = cfg.double_space_period;
    app.double_space_ms     = cfg.double_space_ms;
    app.auto_correct        = cfg.auto_correct;
    app.macro_ids           = deckglide::osk::parse_macro_slots(cfg.osk_macros);
    // Pre-allocate small dynamic vectors to avoid repeated reallocs while typing/gliding.
    app.keys.reserve(80);
    app.bar_items.reserve(8);
    app.bar_rects.reserve(8);
    app.suggestions.reserve(8);
    app.glide_trail.reserve(256);
    app.ext_capslock = deckglide::osk::read_system_capslock_led();
    app.glide_engine.load_dictionary();
    const bool force_x11 = (std::getenv("DECKGLIDE_FORCE_X11") != nullptr &&
                            std::strcmp(std::getenv("DECKGLIDE_FORCE_X11"), "1") == 0);
    if (!force_x11) {
        app.display = wl_display_connect(nullptr);
        if (app.display) {
            app.registry = wl_display_get_registry(app.display);
            wl_registry_add_listener(app.registry, &kRegistryListener, &app);
            wl_display_roundtrip(app.display);
        }
    }

    if (app.display && app.compositor && app.shm && app.layer_shell) {
        app.surface = wl_compositor_create_surface(app.compositor);
        app.layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            app.layer_shell, app.surface, nullptr, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "deckglide-osk");

        app.apply_surface_mode(false);
        zwlr_layer_surface_v1_set_keyboard_interactivity(app.layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_add_listener(app.layer_surf, &kLayerListener, &app);
        wl_surface_commit(app.surface);
        wl_display_roundtrip(app.display);
    } else {
        // Clean up partial Wayland connection and fall back to Gamescope / X11 STEAM_OVERLAY presenter
        release_touch(&app);
        release_pointer(&app);
        if (app.seat)        { wl_seat_destroy(app.seat); app.seat = nullptr; }
        if (app.layer_shell) { zwlr_layer_shell_v1_destroy(app.layer_shell); app.layer_shell = nullptr; }
        if (app.shm)         { wl_shm_destroy(app.shm); app.shm = nullptr; }
        if (app.compositor)  { wl_compositor_destroy(app.compositor); app.compositor = nullptr; }
        if (app.registry)    { wl_registry_destroy(app.registry); app.registry = nullptr; }
        if (app.display)     { wl_display_disconnect(app.display); app.display = nullptr; }

        if (!app.x11_backend.init(app.height, app.top_anchored)) {
            std::cerr << "[deckglide-osk] neither Wayland wlr-layer-shell nor Gamescope/X11 display available\n";
            return 1;
        }
        app.use_x11 = true;
        app.width   = app.x11_backend.width();
        app.height  = app.x11_backend.height();
        app.configured = true;
        app.apply_surface_mode(false); // honor one-hand config / full_height from the start
        app.rebuild_layout();
    }

    // Connect to deckglide daemon IPC for dual-trackpad & gamepad input + haptics
    if (!app.ipc.connect_daemon()) {
        std::cerr << "[deckglide-osk] warning: could not connect to deckglide.sock (touch/mouse only)\n";
    }

    const int disp_fd = app.use_x11 ? app.x11_backend.fd() : wl_display_get_fd(app.display);
    std::vector<deckglide::osk::GamescopeX11Backend::PointerEvent> x11_evs;
    int last_overflow_logged = 0;
    auto last_ipc_retry = Clock::now();
    auto last_cfg_check = Clock::now();
    int64_t osk_last_virtual_ms = INT64_MIN;
    int64_t osk_last_boot_ms = osk_boottime_ms();
    bool ipc_unavailable_logged = !app.ipc.is_connected();
    app.debug = (std::getenv("DECKGLIDE_OSK_DEBUG") != nullptr);
    while (g_running) {
        // Reconnect to daemon with 1s backoff instead of touch-only-forever.
        if (!app.ipc.is_connected() &&
            (Clock::now() - last_ipc_retry) >= std::chrono::seconds(1)) {
            last_ipc_retry = Clock::now();
            if (app.ipc.connect_daemon()) {
                app.reset_transient_input();
                std::cerr << "[deckglide-osk] reconnected to daemon\n";
                app.first_frame = true;
                ipc_unavailable_logged = false;
            } else if (!ipc_unavailable_logged) {
                ipc_unavailable_logged = true;
                std::cerr << "[deckglide-osk] daemon unavailable (touch/mouse only, retrying)\n";
            }
        }
        {
            const int64_t boot_now = osk_boottime_ms();
            if (boot_now - osk_last_boot_ms >= 3000) {
                app.reset_transient_input(); // suspend gap: drop stale glide/history/latches
                app.first_frame = true;      // re-seed held-at-open masking like reconnect
            }
            osk_last_boot_ms = boot_now; // baseline tracks continuously; only gaps jump
        }
        {
            const size_t queue_before = app.cmd_queue.size();
            if (app.flush_cmd_queue() > 0 || app.cmd_queue.size() != queue_before)
                app.refresh_smart_bar(); // delivered>0 or stale-only drain shrank the queue
        }
        if (app.cmd_queue.empty()) app.cmd_drop_happened_ = false;
        app.tick_touch_backspace();
        app.tick_touch_word_delete();
        app.tick_touch_macro_hold();
        app.tick_idle_invalidation();
        if (app.flash_key >= 0 && Clock::now() >= app.flash_until) {
            app.flash_key = -1;
            app.needs_redraw = true;
        }
        if (app.needs_redraw &&
            (Clock::now() - app.last_render_time) >= std::chrono::milliseconds(16)) {
            app.render();
            app.last_render_time = Clock::now();
        }

        bool read_prepared = false;
        if (!app.use_x11) {
            while (g_running) {
                if (wl_display_prepare_read(app.display) == 0) {
                    read_prepared = true;
                    break;
                }
                if (wl_display_dispatch_pending(app.display) < 0) {
                    g_running = false;
                    break;
                }
            }
            if (!g_running) {
                if (read_prepared) wl_display_cancel_read(app.display);
                break;
            }
            if (wl_display_flush(app.display) < 0 && errno != EAGAIN) {
                wl_display_cancel_read(app.display);
                g_running = false;
                break;
            }
        }

        pollfd pfds[2]{};
        pfds[0].fd = disp_fd;
        pfds[0].events = POLLIN;
        int nfds = 1;
        if (app.ipc.is_connected()) {
            pfds[1].fd = app.ipc.fd();
            pfds[1].events = POLLIN;
            nfds = 2;
        }

        const int timeout_ms = (app.needs_redraw || app.flash_key >= 0 || app.bs_repeater.holding ||
                                app.touch_bs_repeater.holding || app.touch_word_repeater.holding ||
                                app.macro_hold_slot >= 0 ||
                                (app.glide_active && app.bksp_key_idx >= 0 &&
                                 app.glide_last_key == app.bksp_key_idx) ||
                                app.nav_dir_x || app.nav_dir_y) ? 16 : 100;
        int pr = ::poll(pfds, nfds, timeout_ms);
        if (app.use_x11) {
            if (pr > 0 && (pfds[0].revents & (POLLHUP | POLLERR))) {
                g_running = false;
                break;
            }
            if (pr > 0 && (pfds[0].revents & POLLIN)) {
                bool expose = false;
                if (!app.x11_backend.poll_events(x11_evs, expose)) {
                    g_running = false;
                    break;
                }
                if (expose) {
                    ++app.plate_gen;
                    app.needs_redraw = true;
                }
                for (const auto& ev : x11_evs) {
                    if (!g_running) break; // CLOSE from an earlier event this batch
                    using PE = deckglide::osk::GamescopeX11Backend::PointerEvent;
                    if (ev.type == PE::LEAVE) {
                        app.ptr_dragging = false;
                        app.cancel_glide(OskApp::GlideSource::POINTER);
                        app.invalidate_history_state();
                    } else if (ev.type == PE::PRESS && !app.glide_active) {
                        app.ptr_dragging = true;
                        app.begin_glide(ev.x, ev.y, OskApp::GlideSource::POINTER);
                    } else if (ev.type == PE::MOTION && app.ptr_dragging) {
                        app.update_glide(ev.x, ev.y, OskApp::GlideSource::POINTER);
                    } else if (ev.type == PE::RELEASE && app.ptr_dragging) {
                        app.ptr_dragging = false;
                        app.end_glide(ev.x, ev.y, OskApp::GlideSource::POINTER);
                    }
                }
            }
        } else {
            if (pr > 0 && (pfds[0].revents & (POLLHUP | POLLERR))) {
                std::cerr << "[deckglide-osk] closing: Wayland display HUP/ERR\n";
                wl_display_cancel_read(app.display);
                g_running = false;
                break;
            }
            if (pr > 0 && (pfds[0].revents & POLLIN)) {
                if (wl_display_read_events(app.display) < 0 ||
                    wl_display_dispatch_pending(app.display) < 0) {
                    g_running = false;
                    break;
                }
            } else {
                wl_display_cancel_read(app.display);
            }
        }

        if (nfds == 2 && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            // Process queued frames sequentially so repeated taps in one drain all register.
            deckglide::OskInputFrame frames[64]{};
            int rc = app.ipc.recv_drain_frames(frames, 64);
            if (rc > 0) {
                app.replaying = rc > 1;
                const int64_t batch_base_ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
                if (rc > 1) {
                    int64_t vstart = batch_base_ms - (rc - 1) * 4; // end at real now, not +250ms future
                    if (osk_last_virtual_ms != INT64_MIN)
                        vstart = std::max(vstart, osk_last_virtual_ms + 4); // monotonic across batches
                    vstart = std::min(vstart, batch_base_ms); // never ahead of wall clock
                    for (int i = 0; i < rc && g_running; ++i) {
                        app.replay_frame_ms_ = vstart + i * 4;
                        app.handle_ipc_frame(frames[i]);
                    }
                    osk_last_virtual_ms = vstart + (rc - 1) * 4;
                } else {
                    osk_last_virtual_ms = batch_base_ms; // anchor: keep clock monotonic across alternation
                    for (int i = 0; i < rc && g_running; ++i) app.handle_ipc_frame(frames[i]);
                }
                app.replaying = false;
                if (app.ipc.overflow_drains() != last_overflow_logged) {
                    last_overflow_logged = app.ipc.overflow_drains();
                    std::cerr << "[deckglide-osk] IPC drain capped (overflow drains="
                              << last_overflow_logged << ")\n";
                }
            } else if (rc < 0) {
                app.reset_transient_input();
                // Daemon went away: stay alive (touch/mouse), reconnect loop above retries.
                if (!ipc_unavailable_logged) {
                    ipc_unavailable_logged = true;
                    std::cerr << "[deckglide-osk] daemon unavailable (touch/mouse only, retrying)\n";
                }
                last_ipc_retry = Clock::now();
            }
        }
        if ((Clock::now() - last_cfg_check) >= std::chrono::seconds(1)) {
            last_cfg_check = Clock::now();
            const auto cpath = deckglide::default_config_path();
            std::error_code ec2;
            const auto mt = std::filesystem::last_write_time(cpath, ec2);
            if (!ec2 && mt != cfg_mtime) {
                cfg_mtime = mt;
                auto new_cfg = deckglide::load_config(cpath, &cfg);
                if (app.apply_config(cfg, new_cfg)) {
                    app.cancel_all_gestures(); // old-layout coordinates are meaningless now
                    app.first_frame = true;    // re-seed held-at-open masking for repeaters/nav
                    app.apply_surface_mode();
                    app.rebuild_layout();
                }
                cfg = new_cfg;
            }
        }
    }

    if (app.ipc.is_connected()) {
        // Bounded-retry delivery of queued keystrokes before CLOSE so they
        // keep their order ahead of it (single-pass flush stops at the first
        // EAGAIN-failed send); anything still queued after the deadline is
        // dropped and logged.
        const int flush_cap = static_cast<int>(deckglide::osk::CmdRetryQueue::kCapacity);
        const auto flush_deadline = Clock::now() + std::chrono::milliseconds(250);
        while (!app.cmd_queue.empty() && Clock::now() < flush_deadline) {
            app.flush_cmd_queue(flush_cap);
            if (app.cmd_queue.empty()) break;
            pollfd pfd{app.ipc.fd(), POLLOUT, 0};
            ::poll(&pfd, 1, 25);
        }
        if (!app.cmd_queue.empty()) {
            std::cerr << "[deckglide-osk] closing with " << app.cmd_queue.size()
                      << " undelivered queued command(s)\n";
        }
        deckglide::OskCommand close_cmd{};
        close_cmd.type = deckglide::OskCmdType::CLOSE;
        app.ipc.send_cmd(close_cmd);
        app.ipc.disconnect();
    }

    app.x11_backend.destroy();
    app.buffers[0].destroy();
    app.buffers[1].destroy();
    if (app.layer_surf)  zwlr_layer_surface_v1_destroy(app.layer_surf);
    if (app.surface)     wl_surface_destroy(app.surface);
    release_touch(&app);
    release_pointer(&app);
    if (app.seat)        wl_seat_destroy(app.seat);
    if (app.layer_shell) zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.shm)         wl_shm_destroy(app.shm);
    if (app.compositor)  wl_compositor_destroy(app.compositor);
    if (app.registry)    wl_registry_destroy(app.registry);
    if (app.display)     wl_display_disconnect(app.display);
    return 0;
}

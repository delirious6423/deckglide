// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "layout.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <vector>

namespace deckglide::osk {

// Zero-build-dependency XCB presenter loaded lazily via dlopen("libxcb.so.1") + libxcb-shape.so.0.
// Enables non-focus-stealing ARGB32 overlay rendering inside SteamOS Gamescope Gaming Mode
// (setting STEAM_OVERLAY=1 + GAMESCOPE_EXTERNAL_OVERLAY=1 + override_redirect=1) without
// pulling X11 libraries into memory during normal Wayland Desktop Mode sessions.
class GamescopeX11Backend {
public:
    struct PointerEvent {
        enum Type : uint8_t { MOTION, PRESS, RELEASE, LEAVE } type = MOTION;
        double x = 0.0;
        double y = 0.0;
    };

    ~GamescopeX11Backend() { destroy(); }

    // Verifies that libxcb.so.1 and libxcb-shape.so.0 symbols resolve cleanly on this host.
    static bool probe_xcb_runtime() {
        XcbApi api;
        bool ok = api.load();
        api.unload();
        return ok;
    }

    bool init(int desired_h, bool top_anchored) {
        destroy();
        const char* disp = select_gamescope_display();
        if (!disp || !*disp) return false;
        if (!api_.load()) return false;

        int screen_num = 0;
        conn_ = api_.connect(disp, &screen_num);
        if (!conn_ || api_.connection_has_error(conn_) != 0) {
            destroy();
            return false;
        }

        const xcb_setup_t* setup = api_.get_setup(conn_);
        if (!setup) { destroy(); return false; }
        xcb_screen_iterator_t sit = api_.setup_roots_iterator(setup);
        for (int i = 0; i < screen_num && sit.rem > 0; ++i) {
            api_.screen_next(&sit);
        }
        if (!sit.data) { destroy(); return false; }
        xcb_screen_t* scr = sit.data;

        screen_w_ = scr->width_in_pixels > 0 ? scr->width_in_pixels : 1280;
        screen_h_ = scr->height_in_pixels > 0 ? scr->height_in_pixels : 800;
        width_    = screen_w_;
        height_   = std::clamp(desired_h, std::min(180, screen_h_), screen_h_);
        top_      = top_anchored;

        // Locate 32-bit TrueColor ARGB visual if available; fall back to screen root_visual
        uint8_t depth = scr->root_depth;
        uint32_t visual = scr->root_visual;
        bool found_truecolor = false;
        xcb_depth_iterator_t dit = api_.screen_allowed_depths_iterator(scr);
        for (; dit.rem > 0 && !found_truecolor; api_.depth_next(&dit)) {
            if (dit.data && dit.data->depth == 32) {
                xcb_visualtype_iterator_t vit = api_.depth_visuals_iterator(dit.data);
                for (; vit.rem > 0; api_.visualtype_next(&vit)) {
                    if (vit.data && vit.data->_class == 4 /* XCB_VISUAL_CLASS_TRUE_COLOR */) {
                        depth = 32;
                        visual = vit.data->visual_id;
                        found_truecolor = true;
                        break;
                    }
                }
            }
        }
        depth_ = depth;

        cmap_ = api_.generate_id(conn_);
        api_.create_colormap(conn_, 0 /* XCB_COLORMAP_ALLOC_NONE */, cmap_, scr->root, visual);

        win_ = api_.generate_id(conn_);
        // Strict ascending bit order for XCB value_mask:
        // BACK_PIXEL(2) | BORDER_PIXEL(8) | OVERRIDE_REDIRECT(512) | EVENT_MASK(2048) | COLORMAP(8192)
        constexpr uint32_t kMask = 2u | 8u | 512u | 2048u | 8192u;
        constexpr uint32_t kEvMask =
            4u /* BUTTON_PRESS */ | 8u /* BUTTON_RELEASE */ | 16u /* ENTER_WINDOW */ |
            32u /* LEAVE_WINDOW */ | 64u /* POINTER_MOTION */ | 256u /* BUTTON1_MOTION */ |
            32768u /* EXPOSURE */;
        const uint32_t vals[5] = {
            0u,      // back_pixel (transparent black)
            0u,      // border_pixel
            1u,      // override_redirect = True (never steals focus from fullscreen game)
            kEvMask, // event_mask
            cmap_    // colormap
        };

        const int16_t wy = clamp_coord(top_ ? 0 : (screen_h_ - height_));
        api_.create_window(conn_, depth_, win_, scr->root,
                           0, wy, clamp_size(width_), clamp_size(height_),
                           0, 1 /* INPUT_OUTPUT */, visual, kMask, vals);

        // Set Gamescope & EWMH non-focus overlay atoms
        const uint32_t one = 1;
        set_cardinal_atom("STEAM_OVERLAY", one);
        set_cardinal_atom("GAMESCOPE_EXTERNAL_OVERLAY", one);
        set_atom_prop("_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_NOTIFICATION");
        set_atom_prop("_NET_WM_STATE", "_NET_WM_STATE_ABOVE");

        gc_ = api_.generate_id(conn_);
        api_.create_gc(conn_, gc_, win_, 0, nullptr);

        pixel_buf_.assign(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4u, 0u);
        api_.map_window(conn_, win_);
        api_.flush(conn_);
        return true;
    }

    void destroy() {
        if (conn_) {
            if (gc_)   { api_.free_gc(conn_, gc_); gc_ = 0; }
            if (win_)  { api_.destroy_window(conn_, win_); win_ = 0; }
            if (cmap_) { api_.free_colormap(conn_, cmap_); cmap_ = 0; }
            api_.disconnect(conn_);
            conn_ = nullptr;
        }
        pixel_buf_.clear();
        api_.unload();
    }

    bool is_active() const { return conn_ != nullptr && win_ != 0; }
    int fd() const { return conn_ ? api_.get_file_descriptor(conn_) : -1; }
    int width() const { return width_; }
    int height() const { return height_; }
    unsigned char* data() { return pixel_buf_.data(); }

    void set_anchor(bool top_anchored) {
        if (!is_active()) return;
        top_ = top_anchored;
        const uint32_t y_val = static_cast<uint32_t>(top_ ? 0 : std::max(0, screen_h_ - height_));
        api_.configure_window(conn_, win_, 2u /* XCB_CONFIG_WINDOW_Y */, &y_val);
        api_.flush(conn_);
    }

    int screen_width() const { return screen_w_; }
    int screen_height() const { return screen_h_; }

    // Resize/reposition the overlay window for one-sided panel mode (or back
    // to full width). Mirrors the Wayland layer-surface geometry: one-hand
    // anchors left/right at the configured size, full mode spans the screen
    // width at full_h. Reallocates the pixel buffer to the new stride.
    // Returns false (no-op) when the backend is not active.
    bool set_panel_geometry(bool one_hand_active, int oh_w, int oh_h, int full_h,
                            bool anchor_left, bool top_anchored) {
        if (!is_active()) return false;
        top_ = top_anchored;
        const int w = one_hand_active ? std::clamp(oh_w, 1, screen_w_) : screen_w_;
        const int h = one_hand_active
                          ? std::clamp(oh_h, 1, screen_h_)
                          : std::clamp(full_h, std::min(180, screen_h_), screen_h_);
        const int x = (one_hand_active && !anchor_left) ? (screen_w_ - w) : 0;
        const int y = top_ ? 0 : (screen_h_ - h);
        if (w != width_ || h != height_) {
            pixel_buf_.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);
            width_ = w;
            height_ = h;
        }
        const uint32_t vals[4] = {
            static_cast<uint32_t>(x), static_cast<uint32_t>(y),
            static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
        // X|Y|WIDTH|HEIGHT = 1|2|4|8, ascending bit order.
        api_.configure_window(conn_, win_, 1u | 2u | 4u | 8u, vals);
        api_.flush(conn_);
        return true;
    }

    // Range-clamped double->int conversions for X11 rects (NaN/out-of-range safe).
    static int16_t clamp_coord(double v) {
        if (std::isnan(v)) return 0;
        if (v == std::numeric_limits<double>::infinity()) return 32767;
        if (v == -std::numeric_limits<double>::infinity()) return -32768;
        return static_cast<int16_t>(std::clamp(v, -32768.0, 32767.0));
    }
    static uint16_t clamp_size(double v) {
        if (std::isnan(v)) return 0;
        if (v == std::numeric_limits<double>::infinity()) return 65535;
        return static_cast<uint16_t>(std::clamp(v, 0.0, 65535.0));
    }

    void update_input_region(bool split_mode, const PanelRect& left_p, const PanelRect& right_p) {
        if (!is_active() || !api_.shape_rectangles) return;
        if (split_mode) {
            xcb_rectangle_t rects[2]{};
            rects[0] = {clamp_coord(left_p.x), clamp_coord(left_p.y),
                        clamp_size(left_p.w), clamp_size(left_p.h)};
            rects[1] = {clamp_coord(right_p.x), clamp_coord(right_p.y),
                        clamp_size(right_p.w), clamp_size(right_p.h)};
            api_.shape_rectangles(conn_, 0 /* SET */, 2 /* SK_INPUT */, 0, win_, 0, 0, 2, rects);
        } else {
            xcb_rectangle_t full{0, 0, static_cast<uint16_t>(width_), static_cast<uint16_t>(height_)};
            api_.shape_rectangles(conn_, 0 /* SET */, 2 /* SK_INPUT */, 0, win_, 0, 0, 1, &full);
        }
        api_.flush(conn_);
    }

    // Uploads dirty scanline band in <= 64-row chunks (zero SysV shm segment leak risk on SIGKILL).
    void present_damage(int dx, int dy, int dw, int dh) {
        if (!is_active() || pixel_buf_.empty()) return;
        const int64_t x0 = std::clamp<int64_t>(dx, 0, width_);
        const int64_t y0 = std::clamp<int64_t>(dy, 0, height_);
        const int64_t x1 = std::clamp<int64_t>(static_cast<int64_t>(dx) + dw, 0, width_);
        const int64_t y1 = std::clamp<int64_t>(static_cast<int64_t>(dy) + dh, 0, height_);
        if (x1 <= x0 || y1 <= y0) return;

        const int sub_w = static_cast<int>(x1 - x0);
        constexpr int64_t kChunkRows = 64;
        std::vector<uint8_t> strip;
        strip.resize(static_cast<size_t>(sub_w) * static_cast<size_t>(std::min(kChunkRows, y1 - y0)) * 4u);

        for (int64_t row = y0; row < y1; row += kChunkRows) {
            const int rows = static_cast<int>(std::min(kChunkRows, y1 - row));
            for (int r = 0; r < rows; ++r) {
                const uint8_t* src = pixel_buf_.data() +
                    (static_cast<size_t>(row + r) * static_cast<size_t>(width_) + static_cast<size_t>(x0)) * 4u;
                std::memcpy(strip.data() + static_cast<size_t>(r) * static_cast<size_t>(sub_w) * 4u,
                            src, static_cast<size_t>(sub_w) * 4u);
            }
            api_.put_image(conn_, 2 /* Z_PIXMAP */, win_, gc_,
                           clamp_size(sub_w), clamp_size(rows),
                           clamp_coord(static_cast<double>(x0)), clamp_coord(static_cast<double>(row)),
                           0, depth_,
                           static_cast<uint32_t>(sub_w * rows * 4), strip.data());
        }
        api_.flush(conn_);
    }

    bool poll_events(std::vector<PointerEvent>& out_events, bool& expose_needed) {
        out_events.clear();
        expose_needed = false;
        if (!is_active()) return false;
        if (api_.connection_has_error(conn_) != 0) return false;

        while (xcb_generic_event_t* ev = api_.poll_for_event(conn_)) {
            const uint8_t rt = ev->response_type & ~0x80u;
            if (rt == 12 /* XCB_EXPOSE */) {
                expose_needed = true;
            } else if (rt == 4 /* XCB_BUTTON_PRESS */ || rt == 5 /* XCB_BUTTON_RELEASE */) {
                auto* bev = reinterpret_cast<xcb_button_press_event_t*>(ev);
                if (bev->detail == 1) {
                    out_events.push_back({
                        rt == 4 ? PointerEvent::PRESS : PointerEvent::RELEASE,
                        static_cast<double>(bev->event_x),
                        static_cast<double>(bev->event_y)
                    });
                }
            } else if (rt == 8 /* XCB_LEAVE_NOTIFY */) {
                auto* lev = reinterpret_cast<xcb_button_press_event_t*>(ev);
                out_events.push_back({PointerEvent::LEAVE,
                                      static_cast<double>(lev->event_x),
                                      static_cast<double>(lev->event_y)});
            } else if (rt == 6 /* XCB_MOTION_NOTIFY */) {
                auto* mev = reinterpret_cast<xcb_motion_notify_event_t*>(ev);
                out_events.push_back({
                    PointerEvent::MOTION,
                    static_cast<double>(mev->event_x),
                    static_cast<double>(mev->event_y)
                });
            }
            std::free(ev);
        }
        return api_.connection_has_error(conn_) == 0;
    }

private:
    // Minimal ABI-exact XCB declarations (avoids compile-time dependency on xcb-dev headers)
    struct xcb_connection_t;
    struct xcb_setup_t;

    struct xcb_screen_t {
        uint32_t root;
        uint32_t default_colormap;
        uint32_t white_pixel;
        uint32_t black_pixel;
        uint32_t current_input_masks;
        uint16_t width_in_pixels;
        uint16_t height_in_pixels;
        uint16_t width_in_millimeters;
        uint16_t height_in_millimeters;
        uint16_t min_installed_maps;
        uint16_t max_installed_maps;
        uint32_t root_visual;
        uint8_t  backing_stores;
        uint8_t  save_unders;
        uint8_t  root_depth;
        uint8_t  allowed_depths_len;
    };

    struct xcb_screen_iterator_t {
        xcb_screen_t* data;
        int           rem;
        int           index;
    };

    struct xcb_depth_t {
        uint8_t  depth;
        uint8_t  pad0;
        uint16_t visuals_len;
        uint8_t  pad1[4];
    };

    struct xcb_depth_iterator_t {
        xcb_depth_t* data;
        int          rem;
        int          index;
    };

    struct xcb_visualtype_t {
        uint32_t visual_id;
        uint8_t  _class;
        uint8_t  bits_per_rgb_value;
        uint16_t colormap_entries;
        uint32_t red_mask;
        uint32_t green_mask;
        uint32_t blue_mask;
        uint8_t  pad0[4];
    };

    struct xcb_visualtype_iterator_t {
        xcb_visualtype_t* data;
        int               rem;
        int               index;
    };

    struct xcb_rectangle_t {
        int16_t  x, y;
        uint16_t width, height;
    };

    struct xcb_generic_event_t {
        uint8_t  response_type;
        uint8_t  pad0;
        uint16_t sequence;
        uint32_t pad[7];
        uint32_t full_sequence;
    };

    struct xcb_button_press_event_t {
        uint8_t  response_type;
        uint8_t  detail;
        uint16_t sequence;
        uint32_t time;
        uint32_t root, event, child;
        int16_t  root_x, root_y;
        int16_t  event_x, event_y;
        uint16_t state;
        uint8_t  same_screen;
        uint8_t  pad0;
    };

    using xcb_motion_notify_event_t = xcb_button_press_event_t;

    struct xcb_intern_atom_cookie_t { unsigned int sequence; };
    struct xcb_void_cookie_t        { unsigned int sequence; };
    struct xcb_intern_atom_reply_t {
        uint8_t  response_type;
        uint8_t  pad0;
        uint16_t sequence;
        uint32_t length;
        uint32_t atom;
    };

    struct XcbApi {
        void* lib_xcb   = nullptr;
        void* lib_shape = nullptr;

        xcb_connection_t* (*connect)(const char*, int*) = nullptr;
        void (*disconnect)(xcb_connection_t*) = nullptr;
        int (*connection_has_error)(xcb_connection_t*) = nullptr;
        int (*get_file_descriptor)(xcb_connection_t*) = nullptr;
        int (*flush)(xcb_connection_t*) = nullptr;
        uint32_t (*generate_id)(xcb_connection_t*) = nullptr;
        const xcb_setup_t* (*get_setup)(xcb_connection_t*) = nullptr;
        xcb_screen_iterator_t (*setup_roots_iterator)(const xcb_setup_t*) = nullptr;
        void (*screen_next)(xcb_screen_iterator_t*) = nullptr;
        xcb_depth_iterator_t (*screen_allowed_depths_iterator)(const xcb_screen_t*) = nullptr;
        void (*depth_next)(xcb_depth_iterator_t*) = nullptr;
        xcb_visualtype_iterator_t (*depth_visuals_iterator)(const xcb_depth_t*) = nullptr;
        void (*visualtype_next)(xcb_visualtype_iterator_t*) = nullptr;
        xcb_void_cookie_t (*create_colormap)(xcb_connection_t*, uint8_t, uint32_t, uint32_t, uint32_t) = nullptr;
        xcb_void_cookie_t (*free_colormap)(xcb_connection_t*, uint32_t) = nullptr;
        xcb_void_cookie_t (*create_window)(xcb_connection_t*, uint8_t, uint32_t, uint32_t,
                                           int16_t, int16_t, uint16_t, uint16_t, uint16_t,
                                           uint16_t, uint32_t, uint32_t, const void*) = nullptr;
        xcb_void_cookie_t (*destroy_window)(xcb_connection_t*, uint32_t) = nullptr;
        xcb_void_cookie_t (*map_window)(xcb_connection_t*, uint32_t) = nullptr;
        xcb_void_cookie_t (*configure_window)(xcb_connection_t*, uint32_t, uint16_t, const void*) = nullptr;
        xcb_intern_atom_cookie_t (*intern_atom)(xcb_connection_t*, uint8_t, uint16_t, const char*) = nullptr;
        xcb_intern_atom_reply_t* (*intern_atom_reply)(xcb_connection_t*, xcb_intern_atom_cookie_t, void**) = nullptr;
        xcb_void_cookie_t (*change_property)(xcb_connection_t*, uint8_t, uint32_t, uint32_t,
                                             uint32_t, uint8_t, uint32_t, const void*) = nullptr;
        xcb_void_cookie_t (*create_gc)(xcb_connection_t*, uint32_t, uint32_t, uint32_t, const void*) = nullptr;
        xcb_void_cookie_t (*free_gc)(xcb_connection_t*, uint32_t) = nullptr;
        xcb_void_cookie_t (*put_image)(xcb_connection_t*, uint8_t, uint32_t, uint32_t,
                                       uint16_t, uint16_t, int16_t, int16_t,
                                       uint8_t, uint8_t, uint32_t, const uint8_t*) = nullptr;
        xcb_generic_event_t* (*poll_for_event)(xcb_connection_t*) = nullptr;
        xcb_void_cookie_t (*shape_rectangles)(xcb_connection_t*, uint8_t, uint8_t, uint8_t,
                                              uint32_t, int16_t, int16_t, uint32_t,
                                              const xcb_rectangle_t*) = nullptr;

        template <typename Fn>
        static bool sym(void* h, const char* name, Fn& out) {
            void* p = ::dlsym(h, name);
            if (!p) return false;
            std::memcpy(&out, &p, sizeof(p));
            return true;
        }

        bool load() {
            if (lib_xcb) return true;
            lib_xcb = ::dlopen("libxcb.so.1", RTLD_LAZY | RTLD_LOCAL);
            if (!lib_xcb) return false;
            bool ok =
                sym(lib_xcb, "xcb_connect", connect) &&
                sym(lib_xcb, "xcb_disconnect", disconnect) &&
                sym(lib_xcb, "xcb_connection_has_error", connection_has_error) &&
                sym(lib_xcb, "xcb_get_file_descriptor", get_file_descriptor) &&
                sym(lib_xcb, "xcb_flush", flush) &&
                sym(lib_xcb, "xcb_generate_id", generate_id) &&
                sym(lib_xcb, "xcb_get_setup", get_setup) &&
                sym(lib_xcb, "xcb_setup_roots_iterator", setup_roots_iterator) &&
                sym(lib_xcb, "xcb_screen_next", screen_next) &&
                sym(lib_xcb, "xcb_screen_allowed_depths_iterator", screen_allowed_depths_iterator) &&
                sym(lib_xcb, "xcb_depth_next", depth_next) &&
                sym(lib_xcb, "xcb_depth_visuals_iterator", depth_visuals_iterator) &&
                sym(lib_xcb, "xcb_visualtype_next", visualtype_next) &&
                sym(lib_xcb, "xcb_create_colormap", create_colormap) &&
                sym(lib_xcb, "xcb_free_colormap", free_colormap) &&
                sym(lib_xcb, "xcb_create_window", create_window) &&
                sym(lib_xcb, "xcb_destroy_window", destroy_window) &&
                sym(lib_xcb, "xcb_map_window", map_window) &&
                sym(lib_xcb, "xcb_configure_window", configure_window) &&
                sym(lib_xcb, "xcb_intern_atom", intern_atom) &&
                sym(lib_xcb, "xcb_intern_atom_reply", intern_atom_reply) &&
                sym(lib_xcb, "xcb_change_property", change_property) &&
                sym(lib_xcb, "xcb_create_gc", create_gc) &&
                sym(lib_xcb, "xcb_free_gc", free_gc) &&
                sym(lib_xcb, "xcb_put_image", put_image) &&
                sym(lib_xcb, "xcb_poll_for_event", poll_for_event);
            if (!ok) {
                unload();
                return false;
            }
            lib_shape = ::dlopen("libxcb-shape.so.0", RTLD_LAZY | RTLD_LOCAL);
            if (lib_shape) {
                sym(lib_shape, "xcb_shape_rectangles", shape_rectangles);
            }
            return true;
        }

        void unload() {
            shape_rectangles = nullptr;
            if (lib_shape) { ::dlclose(lib_shape); lib_shape = nullptr; }
            if (lib_xcb)   { ::dlclose(lib_xcb);   lib_xcb = nullptr; }
        }
    };

    static const char* select_gamescope_display() {
        // In SteamOS Gaming Mode, Gamescope exposes :1 as the Steam UI/Overlay XWayland server
        // and :0 as the game XWayland server; prefer DECKGLIDE_X11_DISPLAY if set, else DISPLAY.
        if (const char* d = std::getenv("DECKGLIDE_X11_DISPLAY"); d && *d) return d;
        return std::getenv("DISPLAY");
    }

    uint32_t intern(const char* name) {
        auto ck = api_.intern_atom(conn_, 0, static_cast<uint16_t>(std::strlen(name)), name);
        auto* rep = api_.intern_atom_reply(conn_, ck, nullptr);
        if (!rep) return 0;
        uint32_t a = rep->atom;
        std::free(rep);
        return a;
    }

    void set_cardinal_atom(const char* prop_name, uint32_t val) {
        uint32_t prop = intern(prop_name);
        if (!prop) return;
        api_.change_property(conn_, 0 /* REPLACE */, win_, prop, 6 /* XA_CARDINAL */, 32, 1, &val);
    }

    void set_atom_prop(const char* prop_name, const char* atom_val_name) {
        uint32_t prop = intern(prop_name);
        uint32_t aval = intern(atom_val_name);
        if (!prop || !aval) return;
        api_.change_property(conn_, 0 /* REPLACE */, win_, prop, 4 /* XA_ATOM */, 32, 1, &aval);
    }

    XcbApi            api_;
    xcb_connection_t* conn_ = nullptr;
    uint32_t          cmap_ = 0;
    uint32_t          win_  = 0;
    uint32_t          gc_   = 0;
    uint8_t           depth_ = 32;
    int               screen_w_ = 1280;
    int               screen_h_ = 800;
    int               width_    = 1280;
    int               height_   = 268;
    bool              top_      = false;
    std::vector<uint8_t> pixel_buf_;
};

} // namespace deckglide::osk

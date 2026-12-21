// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <systemd/sd-bus.h>

namespace deckglide {

// Lazy dlopen("libsystemd.so.0") client for zero-fork D-Bus calls (desktop
// switch shortcuts + KDE ScreenBrightness). Keeps a single persistent user-bus
// connection with automatic reconnect, and avoids loading libsystemd.so.0 at
// all until a D-Bus call is actually needed. Falls back cleanly if unavailable.
class DbusClient {
public:
    enum class BrightnessResult { Ok, Unavailable, Failed };

    DbusClient() = default;
    ~DbusClient() { close(); }
    DbusClient(const DbusClient&) = delete;
    DbusClient& operator=(const DbusClient&) = delete;

    void close() {
        if (bus_) {
            if (close_unref_) close_unref_(bus_);
            else if (unref_)  unref_(bus_);
        }
        bus_ = nullptr;
    }

    BrightnessResult set_screen_brightness(int32_t pct_0_10000) {
        if (!ensure_bus()) return BrightnessResult::Unavailable;
        sd_bus_error err = SD_BUS_ERROR_NULL;
        int rc = call_method_(bus_,
                              "org.kde.ScreenBrightness",
                              "/org/kde/ScreenBrightness/display0",
                              "org.kde.ScreenBrightness.Display",
                              "SetBrightness",
                              &err,
                              nullptr,
                              "iu",
                              pct_0_10000,
                              static_cast<uint32_t>(0));
        error_free_(&err);
        if (rc >= 0) return BrightnessResult::Ok;
        maybe_reset_bus(rc);
        return BrightnessResult::Failed;
    }

    // Invokes a KWin DeckGlide shortcut directly over sd-bus, mirroring the
    // shortcutNames guard (invokeShortcut returns 0 even for unknown names).
    // Returns true if the call was dispatched successfully, false if caller
    // should fall back to qdbus6.
    bool invoke_kwin_shortcut(const char* name, const char* fallback_method = nullptr) {
        if (!ensure_bus() || !name) return false;

        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        int rc = call_method_(bus_,
                              "org.kde.kglobalaccel",
                              "/component/kwin",
                              "org.kde.kglobalaccel.Component",
                              "shortcutNames",
                              &err,
                              &reply,
                              "");
        error_free_(&err);
        bool found = false;
        if (rc >= 0 && reply) {
            if (msg_enter_container_(reply, 'a', "s") >= 0) {
                const char* s = nullptr;
                while (msg_read_(reply, "s", &s) > 0) {
                    if (s && std::strcmp(s, name) == 0) {
                        found = true;
                        break;
                    }
                }
                msg_exit_container_(reply);
            }
        }
        if (reply) msg_unref_(reply);
        if (rc < 0) {
            maybe_reset_bus(rc);
            return false;
        }

        if (found) {
            err = SD_BUS_ERROR_NULL;
            rc = call_method_(bus_,
                              "org.kde.kglobalaccel",
                              "/component/kwin",
                              "org.kde.kglobalaccel.Component",
                              "invokeShortcut",
                              &err,
                              nullptr,
                              "s",
                              name);
            error_free_(&err);
            if (rc >= 0) return true;
            maybe_reset_bus(rc);
            return false;
        }

        if (fallback_method) {
            err = SD_BUS_ERROR_NULL;
            rc = call_method_(bus_,
                              "org.kde.KWin",
                              "/KWin",
                              "org.kde.KWin",
                              fallback_method,
                              &err,
                              nullptr,
                              "");
            error_free_(&err);
            if (rc >= 0) return true;
            maybe_reset_bus(rc);
            return false;
        }
        return true; // shortcut missing and no fallback (same as shell helper)
    }

private:
    bool load_symbols() {
        if (tried_load_) return loaded_;
        tried_load_ = true;
        handle_ = ::dlopen("libsystemd.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!handle_) return false;

        open_user_ = reinterpret_cast<decltype(open_user_)>(::dlsym(handle_, "sd_bus_open_user"));
        close_unref_ = reinterpret_cast<decltype(close_unref_)>(::dlsym(handle_, "sd_bus_flush_close_unref"));
        unref_ = reinterpret_cast<decltype(unref_)>(::dlsym(handle_, "sd_bus_unref"));
        set_timeout_ = reinterpret_cast<decltype(set_timeout_)>(
            ::dlsym(handle_, "sd_bus_set_method_call_timeout"));
        call_method_ = reinterpret_cast<decltype(call_method_)>(::dlsym(handle_, "sd_bus_call_method"));
        msg_enter_container_ = reinterpret_cast<decltype(msg_enter_container_)>(
            ::dlsym(handle_, "sd_bus_message_enter_container"));
        msg_exit_container_ = reinterpret_cast<decltype(msg_exit_container_)>(
            ::dlsym(handle_, "sd_bus_message_exit_container"));
        msg_read_ = reinterpret_cast<decltype(msg_read_)>(::dlsym(handle_, "sd_bus_message_read"));
        msg_unref_ = reinterpret_cast<decltype(msg_unref_)>(::dlsym(handle_, "sd_bus_message_unref"));
        error_free_ = reinterpret_cast<decltype(error_free_)>(::dlsym(handle_, "sd_bus_error_free"));

        loaded_ = open_user_ && (close_unref_ || unref_) && call_method_ && msg_enter_container_ &&
                  msg_exit_container_ && msg_read_ && msg_unref_ && error_free_;
        if (!loaded_) {
            ::dlclose(handle_);
            handle_ = nullptr;
        }
        return loaded_;
    }

    bool ensure_bus() {
        if (bus_) return true;
        if (!load_symbols()) return false;
        if (open_user_(&bus_) < 0) {
            bus_ = nullptr;
            return false;
        }
        if (set_timeout_) set_timeout_(bus_, 2000000ULL); // cap synchronous call hang at 2s
        return true;
    }

    void maybe_reset_bus(int rc) {
        if (rc == -ENOTCONN || rc == -ECONNRESET || rc == -EBADF || rc == -EIO || rc == -EPIPE ||
            rc == -ESHUTDOWN) {
            close();
        }
    }

    void* handle_ = nullptr;
    sd_bus* bus_ = nullptr;
    bool tried_load_ = false;
    bool loaded_ = false;

    int (*open_user_)(sd_bus**) = nullptr;
    sd_bus* (*close_unref_)(sd_bus*) = nullptr;
    sd_bus* (*unref_)(sd_bus*) = nullptr;
    int (*set_timeout_)(sd_bus*, uint64_t) = nullptr;
    int (*call_method_)(sd_bus*, const char*, const char*, const char*, const char*,
                        sd_bus_error*, sd_bus_message**, const char*, ...) = nullptr;
    int (*msg_enter_container_)(sd_bus_message*, char, const char*) = nullptr;
    int (*msg_exit_container_)(sd_bus_message*) = nullptr;
    int (*msg_read_)(sd_bus_message*, const char*, ...) = nullptr;
    sd_bus_message* (*msg_unref_)(sd_bus_message*) = nullptr;
    void (*error_free_)(sd_bus_error*) = nullptr;
};

inline DbusClient& shared_dbus_client() {
    static DbusClient client;
    return client;
}

} // namespace deckglide

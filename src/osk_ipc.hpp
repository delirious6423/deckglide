// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace deckglide {

enum OskBtnBit : uint32_t {
    OSK_BTN_A          = 1u << 0,
    OSK_BTN_B          = 1u << 1,
    OSK_BTN_X          = 1u << 2,
    OSK_BTN_Y          = 1u << 3,
    OSK_BTN_L1         = 1u << 4,
    OSK_BTN_R1         = 1u << 5,
    OSK_BTN_L2         = 1u << 6,
    OSK_BTN_R2         = 1u << 7,
    OSK_BTN_DPAD_UP    = 1u << 8,
    OSK_BTN_DPAD_DOWN  = 1u << 9,
    OSK_BTN_DPAD_LEFT  = 1u << 10,
    OSK_BTN_DPAD_RIGHT = 1u << 11,
    OSK_BTN_MENU       = 1u << 12,
    OSK_BTN_OPTIONS    = 1u << 13,
    OSK_BTN_STEAM      = 1u << 14,
    OSK_BTN_LPAD_TOUCH = 1u << 15,
    OSK_BTN_RPAD_TOUCH = 1u << 16,
    OSK_BTN_LPAD_PRESS   = 1u << 17,
    OSK_BTN_RPAD_PRESS   = 1u << 18,
    OSK_BTN_L3           = 1u << 19,
    OSK_BTN_R3           = 1u << 20,
    OSK_BTN_L4           = 1u << 21,
    OSK_BTN_R4           = 1u << 22,
    OSK_BTN_L5           = 1u << 23,
    OSK_BTN_R5           = 1u << 24,
    OSK_BTN_QUICK_ACCESS = 1u << 25,
};

struct OskInputFrame {
    uint32_t buttons = 0;
    int16_t  lpad_x = 0, lpad_y = 0;
    int16_t  rpad_x = 0, rpad_y = 0;
    int16_t  lstick_x = 0, lstick_y = 0;
    uint16_t lpad_force = 0, rpad_force = 0;
};

enum OskModFlag : uint8_t {
    OSK_MOD_NONE  = 0u,
    OSK_MOD_SHIFT = 1u << 0,
    OSK_MOD_CTRL  = 1u << 1,
    OSK_MOD_ALT   = 1u << 2,
    OSK_MOD_RALT  = 1u << 3,
    OSK_MOD_META  = 1u << 4,
};

enum class OskCmdType : uint8_t {
    KEY_TAP     = 1,
    HAPTIC      = 2,
    CLOSE       = 3,
    WORD_DELETE = 4,
};

struct OskCommand {
    OskCmdType type  = OskCmdType::CLOSE;
    uint8_t    flags = 0; // Bitmask of OskModFlag
    uint16_t   code  = 0; // Linux KEY_* code, or haptic pad (0=Right, 1=Left)
    uint16_t   value = 0; // Haptic duration_us
};

inline std::string osk_socket_path() {
    const char* xdg = std::getenv("XDG_RUNTIME_DIR");
    if (xdg && *xdg) {
        return std::string(xdg) + "/deckglide.sock";
    }
    return "/run/user/" + std::to_string(::getuid()) + "/deckglide.sock";
}

// Non-blocking SEQPACKET server embedded in deckglide daemon.
class OskServer {
public:
    ~OskServer() { close_all(); }

    bool start() {
        if (listen_fd_ >= 0) return true;
        path_ = osk_socket_path();
        if (path_.size() >= sizeof(sockaddr_un::sun_path)) return false;

        ::unlink(path_.c_str());
        listen_fd_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) return false;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path_.c_str(), sizeof(addr.sun_path) - 1);

        mode_t prev_mask = ::umask(0077);
        int bind_rc = ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        ::umask(prev_mask);
        if (bind_rc < 0 ||
            ::chmod(path_.c_str(), 0600) < 0 ||
            ::listen(listen_fd_, 2) < 0) {
            close_all();
            return false;
        }
        return true;
    }

    void close_all() {
        close_client();
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (!path_.empty()) {
            ::unlink(path_.c_str());
            path_.clear();
        }
    }

    void close_client() {
        if (client_fd_ >= 0) {
            ::close(client_fd_);
            client_fd_ = -1;
        }
    }

    bool poll_accept() {
        if (listen_fd_ < 0) return false;
        int fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) return false;
        close_client();
        client_fd_ = fd;
        return true;
    }

    bool is_connected() const { return client_fd_ >= 0; }
    int  listen_fd()    const { return listen_fd_; }
    int  client_fd()    const { return client_fd_; }

    void send_frame(const OskInputFrame& frame) {
        if (client_fd_ < 0) return;
        ssize_t n = ::send(client_fd_, &frame, sizeof(frame), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            close_client();
        }
    }

    // Returns true if a command was read.
    bool recv_cmd(OskCommand& out) {
        if (client_fd_ < 0) return false;
        ssize_t n = ::recv(client_fd_, &out, sizeof(out), MSG_DONTWAIT);
        if (n == static_cast<ssize_t>(sizeof(out))) return true;
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            close_client();
        }
        return false;
    }

private:
    int listen_fd_ = -1;
    int client_fd_ = -1;
    std::string path_;
};

// Non-blocking SEQPACKET client used by deckglide-osk overlay.
class OskClient {
public:
    ~OskClient() { disconnect(); }

    bool connect_daemon() {
        if (fd_ >= 0) return true;
        std::string path = osk_socket_path();
        if (path.size() >= sizeof(sockaddr_un::sun_path)) return false;

        fd_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd_ < 0) return false;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);

        if (::connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            disconnect();
            return false;
        }
        return true;
    }

    void disconnect() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    int fd() const { return fd_; }
    bool is_connected() const { return fd_ >= 0; }

    bool send_cmd(const OskCommand& cmd) {
        if (fd_ < 0) return false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            ssize_t n = ::send(fd_, &cmd, sizeof(cmd), MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n == static_cast<ssize_t>(sizeof(cmd))) return true;
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                pollfd pfd{fd_, POLLOUT, 0};
                int pr = ::poll(&pfd, 1, 5);
                if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    disconnect();
                    return false;
                }
                continue;
            }
            disconnect();
            return false;
        }
        return false;
    }

    // Drains to latest input frame. Returns 1 if new frame received, 0 if none, -1 if disconnected.
    int recv_latest(OskInputFrame& out) {
        if (fd_ < 0) return -1;
        int got = 0;
        OskInputFrame tmp{};
        for (;;) {
            ssize_t n = ::recv(fd_, &tmp, sizeof(tmp), MSG_DONTWAIT);
            if (n == static_cast<ssize_t>(sizeof(tmp))) {
                out = tmp;
                got = 1;
            } else if (n == 0) {
                disconnect();
                return -1;
            } else {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                disconnect();
                return -1;
            }
        }
        return got;
    }

private:
    int fd_ = -1;
};

} // namespace deckglide

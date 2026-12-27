// SPDX-License-Identifier: MIT
// NexKey - client side of the nexkey-uinput-server connection.

#pragma once

#include "Protocol.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>

namespace nexkey::uinput {

/// Non-blocking connection to the server of the current user. Every failure
/// only means "not available": the addon then falls back to the older
/// delete-and-commit strategies, so a missing server is never an error.
class Client {
public:
    Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() { close_fd(); }

    /// True when the server is reachable. A failed attempt is not repeated for
    /// a couple of seconds so that a machine without the server stays cheap.
    [[nodiscard]] bool available()
    {
        if (fd_ >= 0) {
            return true;
        }
        const auto now = std::chrono::steady_clock::now();
        if (attempted_ && now - last_attempt_ < std::chrono::seconds(2)) {
            return false;
        }
        attempted_ = true;
        last_attempt_ = now;
        return connect_now();
    }

    /// Ask the server to delete `count` characters and to send the anchor.
    [[nodiscard]] bool send_backspaces(std::uint32_t count, std::uint32_t interval_ms,
                                       std::uint32_t post_delay_ms)
    {
        Request request;
        request.op = static_cast<std::uint8_t>(Op::Backspace);
        request.count = count;
        request.interval_ms = interval_ms;
        request.post_delay_ms = post_delay_ms;
        return send(request);
    }

    void cancel()
    {
        Request request;
        request.op = static_cast<std::uint8_t>(Op::Cancel);
        static_cast<void>(send(request));
    }

private:
    bool connect_now()
    {
        const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            return false;
        }
        const auto address = abstract_address(socket_name(static_cast<unsigned int>(::getuid())));
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&address.address), address.length) != 0) {
            ::close(fd);
            return false;
        }
        fd_ = fd;
        return true;
    }

    bool send(const Request& request)
    {
        if (fd_ < 0) {
            return false;
        }
        // MSG_NOSIGNAL: a dead server must not kill the Fcitx5 process.
        const ssize_t sent = ::send(fd_, &request, sizeof(request), MSG_NOSIGNAL);
        if (sent != static_cast<ssize_t>(sizeof(request))) {
            close_fd();
            return false;
        }
        return true;
    }

    void close_fd()
    {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    int fd_{-1};
    bool attempted_{false};
    std::chrono::steady_clock::time_point last_attempt_{};
};

} // namespace nexkey::uinput

// SPDX-License-Identifier: MIT
// NexKey - wire protocol between the Fcitx5 addon and nexkey-uinput-server.
//
// Why this exists: in direct typing mode a replacement ("a" -> "á") has to
// delete the old character in the application and then insert the new one.
// Chromium, Electron, terminals and many Wayland clients ignore
// deleteSurroundingText, and forwarded BackSpace events can be reordered with
// the commit that follows them, which shows up as garbled text.
//
// The server therefore injects real BackSpace key presses through /dev/uinput,
// paced a few milliseconds apart, and ends every request with an "anchor" key
// (Pause). The addon sees the BackSpace echoes and the anchor arrive as normal
// key events, so the anchor tells it that every deletion has been delivered and
// only then does it commit the new text.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

#if defined(__linux__)
#include <sys/socket.h>
#include <sys/un.h>
#endif

namespace nexkey::uinput {

inline constexpr std::uint32_t kMagic = 0x4E584B31U; // "NXK1"
inline constexpr std::uint16_t kVersion = 1;

inline constexpr std::uint32_t kMaxCount = 256;
inline constexpr std::uint32_t kMaxDelayMs = 1000;
inline constexpr std::uint32_t kDefaultIntervalMs = 8;
inline constexpr std::uint32_t kDefaultPostDelayMs = 25;

enum class Op : std::uint8_t {
    /// Send `count` BackSpace taps, then the anchor key.
    Backspace = 0,
    /// Drop whatever is still queued. No anchor follows.
    Cancel = 1,
};

/// One datagram of the SOCK_SEQPACKET connection.
struct Request {
    std::uint32_t magic{kMagic};
    std::uint16_t version{kVersion};
    std::uint8_t op{static_cast<std::uint8_t>(Op::Backspace)};
    std::uint8_t reserved{0};
    std::uint32_t count{0};
    /// Wait before the first key of this request.
    std::uint32_t pre_delay_ms{0};
    /// Pause between two injected keys.
    std::uint32_t interval_ms{kDefaultIntervalMs};
    /// Extra wait before the anchor, for applications that apply deletions late.
    std::uint32_t post_delay_ms{0};
};

static_assert(sizeof(Request) == 24, "the wire format must not change by accident");
static_assert(std::is_trivially_copyable_v<Request>);

[[nodiscard]] inline bool valid(const Request& request) noexcept
{
    return request.magic == kMagic && request.version == kVersion &&
           request.op <= static_cast<std::uint8_t>(Op::Cancel);
}

/// Clamp every field to a range the server is willing to act on.
[[nodiscard]] inline Request sanitize(Request request) noexcept
{
    request.count = std::min(request.count, kMaxCount);
    request.pre_delay_ms = std::min(request.pre_delay_ms, kMaxDelayMs);
    request.post_delay_ms = std::min(request.post_delay_ms, kMaxDelayMs);
    request.interval_ms = std::clamp<std::uint32_t>(request.interval_ms, 1U, kMaxDelayMs);
    return request;
}

/// Abstract socket name of the server that works for one user.
[[nodiscard]] inline std::string socket_name(unsigned int uid)
{
    return "nexkey-uinput-" + std::to_string(uid);
}

#if defined(__linux__)
struct AbstractAddress {
    sockaddr_un address{};
    socklen_t length{0};
};

[[nodiscard]] inline AbstractAddress abstract_address(const std::string& name) noexcept
{
    AbstractAddress out;
    out.address.sun_family = AF_UNIX;
    // sun_path[0] stays 0: that marks the address as abstract.
    const std::size_t size = std::min(name.size(), sizeof(out.address.sun_path) - 1);
    std::memcpy(out.address.sun_path + 1, name.data(), size);
    out.length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + size);
    return out;
}
#endif

} // namespace nexkey::uinput

// SPDX-License-Identifier: MIT
// nexkey-uinput-server - injects BackSpace taps for the NexKey Fcitx5 addon.
//
// The process owns a virtual keyboard that can press BackSpace and Pause and
// nothing else. It accepts one authorised client (the Fcitx5 process of the
// target user) and paces the requested keys out, see Protocol.hpp.

#include "Protocol.hpp"
#include "Scheduler.hpp"

#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <pwd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;
namespace proto = nexkey::uinput;

std::atomic<bool> g_running{true};

void on_signal(int /*signal*/)
{
    g_running.store(false);
}

void log(const char* level, const std::string& message)
{
    std::fprintf(stderr, "nexkey-uinput-server: %s: %s\n", level, message.c_str());
}

struct EvdevDeleter {
    void operator()(libevdev* device) const noexcept { libevdev_free(device); }
};
struct UinputDeleter {
    void operator()(libevdev_uinput* device) const noexcept { libevdev_uinput_destroy(device); }
};

/// A keyboard that has exactly two keys: BackSpace and the anchor (Pause).
class VirtualKeyboard {
public:
    [[nodiscard]] bool create()
    {
        device_.reset(libevdev_new());
        if (!device_) {
            log("error", "cannot allocate the device description");
            return false;
        }
        libevdev_set_name(device_.get(), "NexKey Virtual Keyboard");
        libevdev_set_id_bustype(device_.get(), BUS_VIRTUAL);
        libevdev_set_id_vendor(device_.get(), 0x4E58);
        libevdev_set_id_product(device_.get(), 0x4B31);
        libevdev_set_id_version(device_.get(), 1);
        libevdev_enable_event_type(device_.get(), EV_KEY);
        // udev's input_id classifier ignores devices that only declare two keys
        // (no ID_INPUT_KEYBOARD=1), causing libinput/Wayland/X11 to drop every
        // injected event. Declare the standard base keyboard keys so it is
        // recognized as a keyboard; tap() still only emits BackSpace and Pause.
        for (unsigned int code = KEY_ESC; code <= KEY_SPACE; ++code) {
            libevdev_enable_event_code(device_.get(), EV_KEY, code, nullptr);
        }
        libevdev_enable_event_code(device_.get(), EV_KEY, KEY_BACKSPACE, nullptr);
        libevdev_enable_event_code(device_.get(), EV_KEY, KEY_PAUSE, nullptr);

        libevdev_uinput* raw = nullptr;
        const int error =
            libevdev_uinput_create_from_device(device_.get(), LIBEVDEV_UINPUT_OPEN_MANAGED, &raw);
        if (error != 0) {
            log("error", std::string("cannot create the uinput device: ") + std::strerror(-error));
            return false;
        }
        uinput_.reset(raw);
        // Give the session a moment to notice the new input device.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return true;
    }

    void tap_backspace() { tap(KEY_BACKSPACE); }
    void tap_anchor() { tap(KEY_PAUSE); }
    [[nodiscard]] bool healthy() const noexcept { return uinput_ != nullptr && !needs_recover_; }

    /// Attempt to recreate the virtual keyboard after a /dev/uinput write error,
    /// rate-limited so a missing device never causes a busy loop.
    [[nodiscard]] bool try_recover(Clock::time_point now)
    {
        if (healthy()) {
            return true;
        }
        if (now < next_recover_) {
            return false;
        }
        next_recover_ = now + std::chrono::seconds(2);
        uinput_.reset();
        device_.reset();
        if (!create()) {
            return false;
        }
        needs_recover_ = false;
        reported_ = false;
        log("info", "recreated the uinput device");
        return true;
    }

private:
    void tap(unsigned int code)
    {
        if (!uinput_ || needs_recover_) {
            return;
        }
        const bool ok = write(EV_KEY, code, 1) && write(EV_SYN, SYN_REPORT, 0) &&
                        write(EV_KEY, code, 0) && write(EV_SYN, SYN_REPORT, 0);
        if (!ok) {
            needs_recover_ = true;
            next_recover_ = Clock::now() + std::chrono::seconds(2);
            if (!reported_) {
                reported_ = true;
                log("error", "cannot write to the uinput device; scheduling recovery");
            }
        } else if (reported_) {
            reported_ = false;
        }
    }

    bool write(unsigned int type, unsigned int code, int value)
    {
        return libevdev_uinput_write_event(uinput_.get(), type, code, value) == 0;
    }

    std::unique_ptr<libevdev, EvdevDeleter> device_;
    std::unique_ptr<libevdev_uinput, UinputDeleter> uinput_;
    bool reported_{false};
    bool needs_recover_{false};
    Clock::time_point next_recover_{};
};

/// Stands in for the virtual keyboard in --dry-run mode (used by the tests).
class DryRunKeyboard {
public:
    void tap_backspace() { std::fputs("tap BACKSPACE\n", stderr); }
    void tap_anchor() { std::fputs("tap ANCHOR\n", stderr); }
    [[nodiscard]] bool healthy() const noexcept { return true; }
    [[nodiscard]] bool try_recover(Clock::time_point) noexcept { return true; }
};

/// Only the Fcitx5 process of the target user may drive the keyboard.
std::optional<pid_t> authorize(int fd, uid_t expected_uid, bool check_executable)
{
    ucred credentials{};
    socklen_t length = sizeof(credentials);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0) {
        log("warn", "cannot read the peer credentials");
        return std::nullopt;
    }
    if (credentials.uid != expected_uid) {
        log("warn", "connection from uid " + std::to_string(credentials.uid) + " rejected");
        return std::nullopt;
    }

    if (!check_executable) {
        return credentials.pid;
    }

    std::array<char, 4096> path{};
    const std::string link = "/proc/" + std::to_string(credentials.pid) + "/exe";
    const ssize_t size = ::readlink(link.c_str(), path.data(), path.size() - 1);
    if (size <= 0) {
        log("warn", "cannot resolve the executable of the peer");
        return std::nullopt;
    }
    std::string_view exe(path.data(), static_cast<std::size_t>(size));
    constexpr std::string_view kDeleted = " (deleted)"; // the addon survived a package upgrade
    if (exe.ends_with(kDeleted)) {
        exe.remove_suffix(kDeleted.size());
    }
    const auto slash = exe.rfind('/');
    const std::string_view name = slash == std::string_view::npos ? exe : exe.substr(slash + 1);
    if (!name.starts_with("fcitx5")) {
        log("warn", "connection from " + std::string(exe) + " rejected");
        return std::nullopt;
    }
    return credentials.pid;
}

std::optional<passwd> lookup_user(const std::string& name, std::array<char, 2048>& buffer)
{
    passwd entry{};
    passwd* result = nullptr;
    if (getpwnam_r(name.c_str(), &entry, buffer.data(), buffer.size(), &result) != 0 ||
        result == nullptr) {
        return std::nullopt;
    }
    return entry;
}

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(other.release()) {}
    Fd& operator=(Fd&& other) noexcept
    {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }
    ~Fd() { reset(); }

    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
    int release() noexcept { return std::exchange(fd_, -1); }
    void reset(int fd = -1) noexcept
    {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }

private:
    int fd_{-1};
};

/// The accept / receive / pace loop, shared by the real and the dry-run keyboard.
template <class Keyboard>
int serve(Keyboard& keyboard, uid_t expected_uid, bool check_executable, const std::string& user)
{
    Fd listener(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener.valid()) {
        log("error", std::string("socket: ") + std::strerror(errno));
        return 1;
    }
    const auto address = proto::abstract_address(proto::socket_name(expected_uid));
    if (::bind(listener.get(), reinterpret_cast<const sockaddr*>(&address.address), address.length) != 0) {
        log("error", std::string("bind: ") + std::strerror(errno) + " (is another server running?)");
        return 1;
    }
    if (::listen(listener.get(), 4) != 0) {
        log("error", std::string("listen: ") + std::strerror(errno));
        return 1;
    }
    log("info", "ready for user " + user);

    Fd client;
    proto::Scheduler<Keyboard> scheduler;

    while (g_running.load()) {
        std::array<pollfd, 2> fds{{
            {.fd = listener.get(), .events = POLLIN, .revents = 0},
            {.fd = client.get(), .events = POLLIN, .revents = 0},
        }};

        const int rc = ::poll(fds.data(), fds.size(), scheduler.timeout_ms(Clock::now()));
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            log("error", std::string("poll: ") + std::strerror(errno));
            return 1;
        }

        if ((fds[0].revents & POLLIN) != 0) {
            Fd candidate(::accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (candidate.valid() && authorize(candidate.get(), expected_uid, check_executable)) {
                scheduler.clear();
                client = std::move(candidate);
                log("info", "Fcitx5 connected");
            }
        }

        if (client.valid() && (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            for (;;) {
                proto::Request request;
                const ssize_t size = ::recv(client.get(), &request, sizeof(request), MSG_DONTWAIT);
                if (size < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    break;
                }
                if (size <= 0) {
                    log("info", "Fcitx5 disconnected");
                    scheduler.clear();
                    client.reset();
                    break;
                }
                if (static_cast<std::size_t>(size) != sizeof(request) || !proto::valid(request)) {
                    log("warn", "malformed request ignored");
                    continue;
                }
                request = proto::sanitize(request);
                if (request.op == static_cast<std::uint8_t>(proto::Op::Cancel)) {
                    scheduler.clear();
                } else if (request.count > 0 && !scheduler.push(request)) {
                    log("warn", "request queue is full, request dropped");
                }
            }
        }

        const auto now = Clock::now();
        if (!keyboard.healthy()) {
            scheduler.clear();
            static_cast<void>(keyboard.try_recover(now));
        } else {
            scheduler.run(now, keyboard);
            if (!keyboard.healthy()) {
                scheduler.clear();
            }
        }
    }

    log("info", "stopping");
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    std::string user;
    bool dry_run = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if ((argument == "-u" || argument == "--user") && i + 1 < argc) {
            user = argv[++i];
        } else if (argument == "--dry-run") {
            // No keys are injected, the taps are only printed. For the tests.
            dry_run = true;
        } else {
            std::fprintf(stderr, "Usage: %s [-u USER] [--dry-run]\n", argv[0]);
            return argument == "-h" || argument == "--help" ? 0 : 2;
        }
    }

    std::array<char, 2048> buffer{};
    if (user.empty()) {
        std::array<char, 2048> self{};
        passwd entry{};
        passwd* result = nullptr;
        if (getpwuid_r(getuid(), &entry, self.data(), self.size(), &result) != 0 || result == nullptr) {
            log("error", "cannot determine the current user");
            return 1;
        }
        user = entry.pw_name;
    }
    const auto account = lookup_user(user, buffer);
    if (!account) {
        log("error", "unknown user " + user);
        return 1;
    }
    const uid_t expected_uid = account->pw_uid;

    struct sigaction action{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    if (dry_run) {
        DryRunKeyboard keyboard;
        return serve(keyboard, expected_uid, false, user);
    }

    // Lower latency jitter helps; it is fine when the capability is missing.
    static_cast<void>(setpriority(PRIO_PROCESS, 0, -10));

    VirtualKeyboard keyboard;
    if (!keyboard.create()) {
        return 1;
    }
    return serve(keyboard, expected_uid, true, user);
}

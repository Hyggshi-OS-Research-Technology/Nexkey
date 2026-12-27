// SPDX-License-Identifier: MIT
// NexKey - paces the keys of queued uinput requests.

#pragma once

#include "Protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace nexkey::uinput {

/// Runs one key per step so the caller can sleep in poll() in between.
///
/// `Keyboard` needs `tap_backspace()` and `tap_anchor()`.
template <class Keyboard, class Clock = std::chrono::steady_clock>
class Scheduler {
public:
    using TimePoint = typename Clock::time_point;

    /// Returns false when the queue is full or the request is not a valid
    /// non-empty Backspace job.
    bool push(const Request& request)
    {
        if (request.op != static_cast<std::uint8_t>(Op::Backspace) || request.count == 0) {
            return false;
        }
        if (jobs_.size() >= kMaxQueued) {
            return false;
        }
        jobs_.push_back(Job{request, request.count, false, {}});
        return true;
    }

    void clear() { jobs_.clear(); }

    [[nodiscard]] bool empty() const noexcept { return jobs_.empty(); }

    /// Milliseconds until the next key is due, -1 when nothing is queued.
    [[nodiscard]] int timeout_ms(TimePoint now) const
    {
        if (jobs_.empty()) {
            return -1;
        }
        const Job& job = jobs_.front();
        if (!job.armed || job.due <= now) {
            return 0;
        }
        return static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(job.due - now).count());
    }

    void run(TimePoint now, Keyboard& keyboard)
    {
        if (jobs_.empty()) {
            return;
        }
        Job& job = jobs_.front();
        const auto interval = std::chrono::milliseconds(job.request.interval_ms);

        if (!job.armed) {
            job.armed = true;
            job.due = std::max(now + std::chrono::milliseconds(job.request.pre_delay_ms), earliest_);
        }
        if (now < job.due) {
            return;
        }

        if (job.remaining > 0) {
            keyboard.tap_backspace();
            --job.remaining;
            job.due = now + interval;
            if (job.remaining == 0) {
                job.due += std::chrono::milliseconds(job.request.post_delay_ms);
            }
            return;
        }

        keyboard.tap_anchor();
        earliest_ = now + interval;
        jobs_.pop_front();
    }

private:
    static constexpr std::size_t kMaxQueued = 16;

    struct Job {
        Request request;
        std::uint32_t remaining;
        bool armed;
        TimePoint due;
    };

    std::deque<Job> jobs_;
    TimePoint earliest_{};
};

} // namespace nexkey::uinput

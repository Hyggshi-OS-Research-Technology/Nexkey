// SPDX-License-Identifier: MIT
// Wire protocol and pacing of the uinput helper.

#include "TestHarness.hpp"

#include "Protocol.hpp"
#include "Scheduler.hpp"

#include <chrono>
#include <string>
#include <vector>

namespace {

namespace uinput = nexkey::uinput;
using std::chrono::milliseconds;

struct RecordingKeyboard {
    std::vector<char> taps; // 'B' for BackSpace, 'A' for the anchor
    void tap_backspace() { taps.push_back('B'); }
    void tap_anchor() { taps.push_back('A'); }
    [[nodiscard]] std::string text() const { return {taps.begin(), taps.end()}; }
};

using Sched = uinput::Scheduler<RecordingKeyboard>;
using Time = Sched::TimePoint;

/// Step the scheduler the way the server does: whenever a key is due.
Time drain(Sched& scheduler, RecordingKeyboard& keyboard, Time now, std::vector<long>* times = nullptr,
           Time start = {})
{
    for (int guard = 0; guard < 1000 && !scheduler.empty(); ++guard) {
        const int wait = scheduler.timeout_ms(now);
        if (wait > 0) {
            now += milliseconds(wait);
        }
        const auto before = keyboard.taps.size();
        scheduler.run(now, keyboard);
        if (times != nullptr && keyboard.taps.size() != before) {
            times->push_back(static_cast<long>(
                std::chrono::duration_cast<milliseconds>(now - start).count()));
        }
    }
    return now;
}

uinput::Request make(std::uint32_t count, std::uint32_t interval, std::uint32_t pre = 0,
                     std::uint32_t post = 0)
{
    uinput::Request request;
    request.count = count;
    request.interval_ms = interval;
    request.pre_delay_ms = pre;
    request.post_delay_ms = post;
    return request;
}

} // namespace

TEST(uinput_request_validation)
{
    uinput::Request request;
    EXPECT_TRUE(uinput::valid(request));

    request.magic = 1;
    EXPECT_FALSE(uinput::valid(request));

    request = {};
    request.version = 99;
    EXPECT_FALSE(uinput::valid(request));

    request = {};
    request.op = 7;
    EXPECT_FALSE(uinput::valid(request));
}

TEST(uinput_request_is_clamped)
{
    uinput::Request request;
    request.count = 100000;
    request.interval_ms = 0;
    request.pre_delay_ms = 99999;
    request.post_delay_ms = 99999;
    const auto clean = uinput::sanitize(request);
    EXPECT_EQ(clean.count, uinput::kMaxCount);
    EXPECT_EQ(clean.interval_ms, 1U);
    EXPECT_EQ(clean.pre_delay_ms, uinput::kMaxDelayMs);
    EXPECT_EQ(clean.post_delay_ms, uinput::kMaxDelayMs);
}

TEST(uinput_socket_name_is_per_user)
{
    EXPECT_EQ(uinput::socket_name(1000), std::string("nexkey-uinput-1000"));
#if defined(__linux__)
    const auto address = uinput::abstract_address(uinput::socket_name(1000));
    EXPECT_EQ(address.address.sun_path[0], '\0'); // abstract namespace
    EXPECT_EQ(address.address.sun_path[1], 'n');
#endif
}

TEST(uinput_backspaces_are_followed_by_the_anchor)
{
    Sched scheduler;
    RecordingKeyboard keyboard;
    EXPECT_TRUE(scheduler.push(make(3, 5)));
    drain(scheduler, keyboard, Time{} + milliseconds(1));
    EXPECT_EQ(keyboard.text(), std::string("BBBA"));
}

TEST(uinput_keys_are_paced)
{
    Sched scheduler;
    RecordingKeyboard keyboard;
    EXPECT_TRUE(scheduler.push(make(3, 10, 0, 25)));
    const Time start = Time{} + milliseconds(1);
    std::vector<long> times;
    drain(scheduler, keyboard, start, &times, start);
    EXPECT_EQ(keyboard.text(), std::string("BBBA"));
    EXPECT_EQ(times.size(), static_cast<std::size_t>(4));
    EXPECT_EQ(times[0], 0L);
    EXPECT_EQ(times[1], 10L);
    EXPECT_EQ(times[2], 20L);
    EXPECT_EQ(times[3], 55L); // 10 ms interval + 25 ms post delay before the anchor
}

TEST(uinput_pre_delay_waits_before_the_first_key)
{
    Sched scheduler;
    RecordingKeyboard keyboard;
    EXPECT_TRUE(scheduler.push(make(1, 5, 40)));
    const Time start = Time{} + milliseconds(1);
    std::vector<long> times;
    drain(scheduler, keyboard, start, &times, start);
    EXPECT_EQ(times[0], 40L);
}

TEST(uinput_requests_run_one_after_another)
{
    Sched scheduler;
    RecordingKeyboard keyboard;
    EXPECT_TRUE(scheduler.push(make(2, 5)));
    EXPECT_TRUE(scheduler.push(make(1, 5)));
    drain(scheduler, keyboard, Time{} + milliseconds(1));
    // Each request ends with its own anchor, never merged with the next one.
    EXPECT_EQ(keyboard.text(), std::string("BBABA"));
}

TEST(uinput_clear_drops_pending_keys_without_anchor)
{
    Sched scheduler;
    RecordingKeyboard keyboard;
    EXPECT_TRUE(scheduler.push(make(5, 10)));
    Time now = Time{} + milliseconds(1);
    scheduler.run(now, keyboard);
    scheduler.clear();
    EXPECT_TRUE(scheduler.empty());
    EXPECT_EQ(scheduler.timeout_ms(now), -1);
    drain(scheduler, keyboard, now);
    EXPECT_EQ(keyboard.text(), std::string("B"));
}

TEST(uinput_queue_is_bounded)
{
    Sched scheduler;
    int accepted = 0;
    for (int i = 0; i < 100; ++i) {
        if (scheduler.push(make(1, 5))) {
            ++accepted;
        }
    }
    EXPECT_EQ(accepted, 16);
}

TEST(uinput_scheduler_rejects_empty_and_cancel_jobs)
{
    Sched scheduler;
    EXPECT_FALSE(scheduler.push(make(0, 5)));
    EXPECT_TRUE(scheduler.empty());

    uinput::Request cancel = make(3, 5);
    cancel.op = static_cast<std::uint8_t>(uinput::Op::Cancel);
    EXPECT_FALSE(scheduler.push(cancel));
    EXPECT_TRUE(scheduler.empty());
}

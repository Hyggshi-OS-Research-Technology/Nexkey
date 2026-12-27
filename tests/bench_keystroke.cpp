// SPDX-License-Identifier: MIT
// NexKey - lightweight keystroke processing benchmark.

#include "nexkey/Engine.hpp"
#include "nexkey/Types.hpp"

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

using Clock = std::chrono::steady_clock;

void run_bench(const char* name, nexkey::Method method, std::string_view corpus,
               int iterations, bool with_backspace = false)
{
    nexkey::Options options;
    options.method = method;
    nexkey::Engine engine(options);

    std::size_t keystrokes = 0;
    std::size_t sink = 0;

    const auto start = Clock::now();
    for (int iter = 0; iter < iterations; ++iter) {
        for (const char ch : corpus) {
            const auto step = engine.type(ch);
            sink += step.commit.size() + step.preedit.size();
            ++keystrokes;
            if (with_backspace && ch == 's' && engine.composing()) {
                const auto bs = engine.backspace();
                sink += bs.preedit.size();
                ++keystrokes;
            }
        }
        sink += engine.flush().commit.size();
    }
    const auto elapsed = Clock::now() - start;

    const double total_ns =
        std::chrono::duration<double, std::nano>(elapsed).count();
    const double ns_per_key = keystrokes > 0 ? total_ns / static_cast<double>(keystrokes) : 0.0;
    const double kps = total_ns > 0.0 ? static_cast<double>(keystrokes) / (total_ns / 1e9) : 0.0;

    std::printf("%-26s %10zu keys  %8.1f ns/key  %10.0f keys/s  (sink=%zu)\n",
                name, keystrokes, ns_per_key, kps, sink);
}

} // namespace

int main()
{
    constexpr std::string_view kTelexCorpus =
        "tieengs Vieetj dduwowcj truowngf nghieeng tooi yeeu Vieetj Nam "
        "hello world windows asdf ass miss dduwowngfzz tieengszz ";
    constexpr std::string_view kVniCorpus =
        "tie6ng1 Vie6t5 d9u7o7c5 tru7o7ng2 nghie6ng to6i ye6u Vie6t5 Nam "
        "hello world windows boo bee ";

    std::printf("NexKey keystroke benchmark\n");
    std::printf("--------------------------------------------------------------------------\n");
    run_bench("telex-mixed", nexkey::Method::Telex, kTelexCorpus, 5000, false);
    run_bench("telex-with-backspace", nexkey::Method::Telex, kTelexCorpus, 5000, true);
    run_bench("simple-telex", nexkey::Method::SimpleTelex, kTelexCorpus, 5000, false);
    run_bench("vni-mixed", nexkey::Method::Vni, kVniCorpus, 5000, false);
    return 0;
}

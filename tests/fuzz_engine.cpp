// SPDX-License-Identifier: MIT
// NexKey - fuzz target for Engine, Unicode and Converter.
//
// Build with libFuzzer (Clang):
//   clang++ -std=c++23 -fsanitize=fuzzer,address,undefined -DNEXKEY_USE_LIBFUZZER ...
// Or build standalone smoke fuzz runner with GCC/Clang via CMake:
//   cmake -B build-fuzz -DNEXKEY_BUILD_FUZZER=ON -DNEXKEY_SANITIZERS=address,undefined

#include "nexkey/Converter.hpp"
#include "nexkey/Engine.hpp"
#include "nexkey/Types.hpp"
#include "nexkey/Unicode.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 2) {
        return 0;
    }

    const std::uint8_t cfg = data[0];
    nexkey::Options options;
    options.method = static_cast<nexkey::Method>(cfg % 5U);
    options.encoding = static_cast<nexkey::Encoding>((cfg >> 3U) % 4U);
    options.tone_style = (cfg & 0x40U) != 0 ? nexkey::ToneStyle::Traditional
                                            : nexkey::ToneStyle::Modern;
    options.smart_backspace = (cfg & 0x80U) != 0;

    nexkey::Engine engine(options);
    for (std::size_t i = 1; i < size; ++i) {
        const std::uint8_t byte = data[i];
        if (byte == 0x08) {
            static_cast<void>(engine.backspace());
        } else if (byte == 0x0A) {
            static_cast<void>(engine.flush());
        } else if (byte == 0x1B) {
            engine.discard();
        } else if (byte == 0x09) {
            const auto cands = engine.candidates();
            if (!cands.empty()) {
                static_cast<void>(engine.commit_candidate(i % cands.size()));
            }
        } else {
            static_cast<void>(engine.type(static_cast<char>(byte)));
        }

        if (options.encoding == nexkey::Encoding::Unicode ||
            options.encoding == nexkey::Encoding::UnicodeDecomposed) {
            const auto preedit = engine.preedit();
            const auto decoded = nexkey::unicode::decode(preedit);
            const auto reencoded = nexkey::unicode::encode(decoded);
            assert(reencoded == preedit);
        }
    }

    // Exercise Converter decode/encode paths on raw arbitrary bytes.
    const std::string_view raw(reinterpret_cast<const char*>(data + 1), size - 1);
    const auto decoded = nexkey::Converter::decode(options.encoding, raw);
    const auto encoded = nexkey::Converter::encode(options.encoding, decoded);
    static_cast<void>(encoded);

    return 0;
}

#ifndef NEXKEY_USE_LIBFUZZER
int main()
{
    std::uint8_t buf[128]{};
    std::uint32_t state = 0xDEADBEEFU;
    for (int iter = 0; iter < 2000; ++iter) {
        for (std::size_t i = 0; i < sizeof(buf); ++i) {
            state = state * 1664525U + 1013904223U;
            buf[i] = static_cast<std::uint8_t>(state >> 24U);
        }
        LLVMFuzzerTestOneInput(buf, sizeof(buf));
    }
    return 0;
}
#endif

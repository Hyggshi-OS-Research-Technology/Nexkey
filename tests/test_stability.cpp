// SPDX-License-Identifier: MIT
// Stability, regression, Unicode NFD and stress tests (NexKey 2.1.1).

#include "Helpers.hpp"
#include "TestHarness.hpp"

#include "nexkey/Converter.hpp"
#include "nexkey/Engine.hpp"
#include "nexkey/Unicode.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using testing::method_options;
using testing::render_word;
using testing::telex_options;
using testing::type_text;

namespace {

std::string feed(nexkey::Engine& engine, std::string_view keys)
{
    std::string out;
    for (const char key : keys) {
        out += engine.type(key).commit;
    }
    return out;
}

} // namespace

TEST(stability_telex_complex_escapes_and_words)
{
    // Double tone key escapes the tone and emits the literal letter.
    EXPECT_EQ(render_word("ass"), std::string("as"));
    EXPECT_EQ(render_word("aff"), std::string("af"));
    EXPECT_EQ(render_word("arr"), std::string("ar"));
    EXPECT_EQ(render_word("axx"), std::string("ax"));
    EXPECT_EQ(render_word("ajj"), std::string("aj"));
    EXPECT_EQ(render_word("miss"), std::string("mis"));

    // Core Vietnamese complex words.
    EXPECT_EQ(render_word("tieengs"), std::string("ti\u1EBFng"));
    EXPECT_EQ(render_word("dduwowcj"), std::string("\u0111\u01B0\u1EE3c"));
    EXPECT_EQ(render_word("truowngf"), std::string("tr\u01B0\u1EDDng"));
    EXPECT_EQ(render_word("nghieeng"), std::string("nghi\u00EAng"));
    EXPECT_EQ(render_word("thuyeefn"), std::string("thuy\u1EC1n"));
    EXPECT_EQ(render_word("Vieetj"), std::string("Vi\u1EC7t"));
}

TEST(stability_free_diacritic_removal_z)
{
    // Tone removal on all five tones.
    EXPECT_EQ(render_word("asz"), std::string("a"));
    EXPECT_EQ(render_word("afz"), std::string("a"));
    EXPECT_EQ(render_word("arz"), std::string("a"));
    EXPECT_EQ(render_word("axz"), std::string("a"));
    EXPECT_EQ(render_word("ajz"), std::string("a"));

    // Vowel modifier and d-stroke removal.
    EXPECT_EQ(render_word("aaz"), std::string("a"));
    EXPECT_EQ(render_word("eez"), std::string("e"));
    EXPECT_EQ(render_word("ooz"), std::string("o"));
    EXPECT_EQ(render_word("ddz"), std::string("d"));
    EXPECT_EQ(render_word("awz"), std::string("a"));
    EXPECT_EQ(render_word("owz"), std::string("o"));
    EXPECT_EQ(render_word("uwz"), std::string("u"));

    // Peeling tone first, then each mark from right to left.
    EXPECT_EQ(render_word("dduwowngfz"), std::string("\u0111\u01B0\u01A1ng"));
    EXPECT_EQ(render_word("dduwowngfzz"), std::string("\u0111\u01B0ong"));
    EXPECT_EQ(render_word("dduwowngfzzz"), std::string("\u0111uong"));
    EXPECT_EQ(render_word("dduwowngfzzzz"), std::string("duong"));

    // Extra z after everything is stripped stays literal.
    EXPECT_EQ(render_word("aszz"), std::string("az"));
    EXPECT_EQ(render_word("z"), std::string("z"));

    // Repeated typing and removal in a single word.
    EXPECT_EQ(render_word("tieengsz"), std::string("ti\u00EAng"));
    EXPECT_EQ(render_word("tieengszz"), std::string("tieng"));
}

TEST(stability_backspace_modified_vowels_and_chains)
{
    nexkey::Engine engine;

    // Single modified vowels are removed as one visible character.
    for (const std::string_view word : {"goo", "gee", "gaa"}) {
        engine.discard();
        feed(engine, word);
        static_cast<void>(engine.backspace());
        EXPECT_EQ(engine.preedit(), std::string("g"));
        static_cast<void>(engine.backspace());
        EXPECT_EQ(engine.preedit(), std::string());
        EXPECT_FALSE(engine.composing());
    }

    // Backspace all the way through tieengs without leaving stale state.
    engine.discard();
    feed(engine, "tieengs");
    EXPECT_EQ(engine.preedit(), std::string("ti\u1EBFng"));
    for (int i = 0; i < 16 && engine.composing(); ++i) {
        static_cast<void>(engine.backspace());
    }
    EXPECT_FALSE(engine.composing());
    EXPECT_TRUE(engine.preedit().empty());
    EXPECT_FALSE(engine.backspace().handled);

    // Repeated diacritic type -> backspace -> retype.
    engine.discard();
    feed(engine, "as");
    EXPECT_EQ(engine.preedit(), std::string("\u00E1"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string());
    feed(engine, "af");
    EXPECT_EQ(engine.preedit(), std::string("\u00E0"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string());
    feed(engine, "ar");
    EXPECT_EQ(engine.preedit(), std::string("\u1EA3"));

    // Backspace on an english-fallback word ("dds") removes only the last
    // physical character instead of resurrecting "đ" (which caused "ddsđ").
    engine.discard();
    feed(engine, "dds");
    EXPECT_EQ(engine.preedit(), std::string("dds"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string("dd"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string("d"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string());
    EXPECT_FALSE(engine.composing());
}

TEST(stability_backspace_vni_doubled_vowel)
{
    auto options = method_options(nexkey::Method::Vni);
    options.english_fallback = false;
    nexkey::Engine engine(options);

    // In VNI mode, "oo" and "ee" are two distinct visible characters, so
    // Backspace must remove only one character, not both.
    feed(engine, "boo");
    EXPECT_EQ(engine.preedit(), std::string("boo"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string("bo"));

    engine.discard();
    feed(engine, "bee");
    EXPECT_EQ(engine.preedit(), std::string("bee"));
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string("be"));
}

TEST(stability_backspace_nfd_encoding)
{
    auto options = telex_options();
    options.encoding = nexkey::Encoding::UnicodeDecomposed;
    nexkey::Engine engine(options);

    feed(engine, "tieengs");
    const auto expected_nfd =
        nexkey::Converter::convert("ti\u1EBFng", nexkey::Encoding::Unicode,
                                   nexkey::Encoding::UnicodeDecomposed);
    EXPECT_EQ(engine.preedit(), expected_nfd);

    static_cast<void>(engine.backspace());
    const auto expected_after =
        nexkey::Converter::convert("ti\u00EAng", nexkey::Encoding::Unicode,
                                   nexkey::Encoding::UnicodeDecomposed);
    EXPECT_EQ(engine.preedit(), expected_after);

    engine.discard();
    feed(engine, "goo");
    static_cast<void>(engine.backspace());
    EXPECT_EQ(engine.preedit(), std::string("g"));
}

TEST(stability_focus_switch_and_control_keys)
{
    nexkey::Engine engine;

    // Simulate focus-out commit followed by a fresh word in another window.
    feed(engine, "Vieetj");
    const auto committed = engine.flush();
    EXPECT_EQ(committed.commit, std::string("Vi\u1EC7t"));
    EXPECT_FALSE(engine.composing());

    feed(engine, "Nam");
    EXPECT_EQ(engine.flush().commit, std::string("Nam"));

    // Simulate focus-out discard (no stale preedit leaks into next word).
    feed(engine, "tieengs");
    engine.discard();
    EXPECT_FALSE(engine.composing());
    EXPECT_TRUE(engine.preedit().empty());
    feed(engine, "xinchao");
    EXPECT_EQ(engine.preedit(), std::string("xinchao"));

    // Control keys flush the current composition and remain unhandled.
    engine.discard();
    feed(engine, "hoaf");
    const auto newline_step = engine.type(U'\n');
    EXPECT_EQ(newline_step.commit, std::string("ho\u00E0"));
    EXPECT_FALSE(newline_step.handled);
    EXPECT_FALSE(engine.composing());
}

TEST(stability_mode_switch_mid_word)
{
    nexkey::Engine engine;
    feed(engine, "hoaf");
    EXPECT_EQ(engine.preedit(), std::string("ho\u00E0"));

    // Switch tone style mid-word.
    auto trad = telex_options(nexkey::ToneStyle::Traditional);
    engine.set_options(trad);
    EXPECT_EQ(engine.preedit(), std::string("h\u00F2a"));

    // Switch to NFD mid-word.
    trad.encoding = nexkey::Encoding::UnicodeDecomposed;
    engine.set_options(trad);
    EXPECT_EQ(engine.preedit(),
              nexkey::Converter::convert("h\u00F2a", nexkey::Encoding::Unicode,
                                         nexkey::Encoding::UnicodeDecomposed));

    // Switch back to Unicode and flush before switching to English typing.
    auto modern = telex_options(nexkey::ToneStyle::Modern);
    engine.set_options(modern);
    EXPECT_EQ(engine.flush().commit, std::string("ho\u00E0"));
    EXPECT_FALSE(engine.composing());
}

TEST(stability_unicode_combining_marks_nfd)
{
    // Lowercase and uppercase NFC <-> NFD round-trip.
    const std::string nfc = "Ti\u1EBFng Vi\u1EC7t \u0110\u01AF\u1EE2C \u1EA4";
    const std::string nfd = nexkey::Converter::convert(
        nfc, nexkey::Encoding::Unicode, nexkey::Encoding::UnicodeDecomposed);
    EXPECT_EQ(nexkey::Converter::convert(
                  nfd, nexkey::Encoding::UnicodeDecomposed, nexkey::Encoding::Unicode),
              nfc);

    // Reversed combining order: base + tone + mark should still decode to NFC.
    const std::string reversed_nfd = "e\u0301\u0302"; // e + acute + circumflex -> ế
    EXPECT_EQ(nexkey::Converter::convert(reversed_nfd, nexkey::Encoding::UnicodeDecomposed,
                                         nexkey::Encoding::Unicode),
              std::string("\u1EBF"));

    // Lone combining mark at the beginning must not crash or vanish.
    const std::string lone_mark = "\u0301a";
    const auto decoded_lone =
        nexkey::Converter::decode(nexkey::Encoding::UnicodeDecomposed, lone_mark);
    EXPECT_EQ(decoded_lone.size(), std::size_t{2});
    EXPECT_EQ(decoded_lone[0], char32_t{0x0301});
    EXPECT_EQ(decoded_lone[1], char32_t{'a'});

    // Mixed emoji + Vietnamese NFD round-trip.
    const std::string with_emoji = "Xin ch\u00E0o \xF0\x9F\x98\x80";
    const auto emoji_nfd = nexkey::Converter::convert(
        with_emoji, nexkey::Encoding::Unicode, nexkey::Encoding::UnicodeDecomposed);
    EXPECT_EQ(nexkey::Converter::convert(emoji_nfd, nexkey::Encoding::UnicodeDecomposed,
                                         nexkey::Encoding::Unicode),
              with_emoji);

    // Trailing VIQR marks must not read past end-of-buffer.
    EXPECT_EQ(nexkey::Converter::convert("a^", nexkey::Encoding::Viqr,
                                         nexkey::Encoding::Unicode),
              std::string("\u00E2"));
    EXPECT_EQ(nexkey::Converter::convert("e^", nexkey::Encoding::Viqr,
                                         nexkey::Encoding::Unicode),
              std::string("\u00EA"));
    EXPECT_EQ(nexkey::Converter::convert("o+", nexkey::Encoding::Viqr,
                                         nexkey::Encoding::Unicode),
              std::string("\u01A1"));
    EXPECT_EQ(nexkey::Converter::convert("d-", nexkey::Encoding::Viqr,
                                         nexkey::Encoding::Unicode),
              std::string("\u0111"));
}

TEST(stability_rapid_typing_stress)
{
    nexkey::Engine engine;
    const std::string_view corpus =
        "tieengs Vieetj ass miss goolll dduwowcj truowngf nghieeng "
        "windows hello world asdf dduwowngfzz aasz eez ooo ";

    std::string out;
    for (int round = 0; round < 50; ++round) {
        for (const char ch : corpus) {
            out += engine.type(ch).commit;
            if (engine.composing() && (round % 5 == 0)) {
                static_cast<void>(engine.candidates());
            }
        }
        // Interleave backspaces and focus resets.
        feed(engine, "tieengs");
        static_cast<void>(engine.backspace());
        static_cast<void>(engine.backspace());
        out += engine.flush().commit;
        feed(engine, "discardme");
        engine.discard();
        EXPECT_FALSE(engine.composing());
    }
    EXPECT_FALSE(out.empty());

    // Pseudo-random printable ASCII fuzz (deterministic LCG) to catch UB/crashes.
    std::uint32_t state = 0x12345678U;
    for (int i = 0; i < 4000; ++i) {
        state = state * 1664525U + 1013904223U;
        const std::uint32_t pick = (state >> 24) % 100U;
        if (pick < 8U) {
            static_cast<void>(engine.backspace());
        } else if (pick < 12U) {
            static_cast<void>(engine.flush());
        } else if (pick < 15U) {
            engine.discard();
        } else if (pick < 18U) {
            static_cast<void>(engine.candidates());
        } else {
            const char ch = static_cast<char>(0x20U + (pick % 95U));
            static_cast<void>(engine.type(ch));
        }
        // Guarantee UTF-8 validity invariant of preedit at all times.
        const auto preedit = engine.preedit();
        const auto code_points = nexkey::unicode::decode(preedit);
        EXPECT_EQ(nexkey::unicode::encode(code_points), std::string(preedit));
    }
    engine.discard();
    EXPECT_FALSE(engine.composing());
}

TEST(stability_unicode_rejects_malformed_utf8)
{
    // Overlong 2-byte encoding for '/' (U+002F).
    const std::string overlong_2{"\xC0\xAF"};
    const auto d1 = nexkey::unicode::decode(overlong_2);
    EXPECT_EQ(d1.size(), std::size_t{1});
    EXPECT_EQ(d1[0], nexkey::unicode::kReplacementCharacter);

    // UTF-16 surrogate half (U+D800).
    const std::string surrogate{"\xED\xA0\x80"};
    const auto d2 = nexkey::unicode::decode(surrogate);
    EXPECT_EQ(d2.size(), std::size_t{1});
    EXPECT_EQ(d2[0], nexkey::unicode::kReplacementCharacter);

    // Above Unicode max (U+110000).
    const std::string too_large{"\xF4\x90\x80\x80"};
    const auto d3 = nexkey::unicode::decode(too_large);
    EXPECT_EQ(d3.size(), std::size_t{1});
    EXPECT_EQ(d3[0], nexkey::unicode::kReplacementCharacter);

    // Truncated 3-byte sequence followed by EOF.
    const std::string truncated{"\xE1\xBA"};
    const auto d4 = nexkey::unicode::decode(truncated);
    EXPECT_EQ(d4.size(), std::size_t{1});
    EXPECT_EQ(d4[0], nexkey::unicode::kReplacementCharacter);
}

TEST(stability_state_clean_after_toggle_and_focus_loss)
{
    nexkey::Engine engine;
    engine.set_macros({{"vn", "Vi\u1EC7t Nam"}});

    // Start composing, switch mode/options and flush: no residual history leaks.
    feed(engine, "tieengs");
    EXPECT_TRUE(engine.composing());
    auto vni = method_options(nexkey::Method::Vni);
    engine.set_options(vni);
    static_cast<void>(engine.flush());
    EXPECT_FALSE(engine.composing());
    EXPECT_TRUE(engine.raw().empty());
    EXPECT_TRUE(engine.preedit().empty());
    EXPECT_FALSE(engine.backspace().handled);

    // Start macro prefix, lose focus via discard(), then type a fresh word.
    engine.set_options(telex_options());
    feed(engine, "vn");
    engine.discard();
    EXPECT_FALSE(engine.composing());
    feed(engine, "abc");
    EXPECT_EQ(engine.flush().commit, std::string("abc"));
}

TEST(stability_concurrent_isolated_contexts)
{
    // Matches Fcitx5's design: each input context owns an independent Engine.
    // Run under TSan to verify zero shared mutable state races.
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([t]() {
            nexkey::Options options;
            options.method = (t % 2 == 0) ? nexkey::Method::Telex : nexkey::Method::Vni;
            nexkey::Engine engine(options);
            const std::string_view sample = (t % 2 == 0)
                ? "tieengs Vieetj dduwowngfzz aszz "
                : "tie6ng1 Vie6t5 boo bee ";
            for (int i = 0; i < 200; ++i) {
                for (const char ch : sample) {
                    static_cast<void>(engine.type(ch));
                }
                static_cast<void>(engine.backspace());
                static_cast<void>(engine.flush());
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
}

TEST(stability_long_running_soak)
{
    nexkey::Engine engine;
    std::uint32_t state = 0xCAFEBABEU;
    for (int cycle = 0; cycle < 2000; ++cycle) {
        // Simulate typing Vietnamese, English, edits, and context switches.
        for (const char ch : std::string_view{"tieengs dduwowngfzz ass hello "}) {
            static_cast<void>(engine.type(ch));
        }
        state = state * 1664525U + 1013904223U;
        if ((state & 1U) != 0U) {
            feed(engine, "Vieetj");
            static_cast<void>(engine.backspace());
            static_cast<void>(engine.flush());
        } else {
            feed(engine, "hoaf");
            engine.set_options(telex_options((state & 2U) != 0U
                ? nexkey::ToneStyle::Traditional
                : nexkey::ToneStyle::Modern));
            engine.discard();
        }
        EXPECT_FALSE(engine.composing());
        EXPECT_TRUE(engine.raw().empty());
        EXPECT_TRUE(engine.preedit().empty());
    }
}

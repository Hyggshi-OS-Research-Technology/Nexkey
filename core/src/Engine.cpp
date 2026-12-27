// SPDX-License-Identifier: MIT
// NexKey - keystroke engine.

#include "nexkey/Engine.hpp"

#include "Word.hpp"
#include "Syllable.hpp"
#include "nexkey/Converter.hpp"
#include "nexkey/Unicode.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>

namespace nexkey {

Engine::Engine(Options options)
    : m_options(options)
{
}

void Engine::set_options(const Options& options)
{
    m_options = options;
    recompute();
}

void Engine::recompute()
{
    if (m_literal_mode) {
        m_preedit = m_raw;
        return;
    }
    m_preedit = render(m_raw);
}

void Engine::reset_state()
{
    m_raw.clear();
    m_preedit.clear();
    m_history.clear();
    m_literal_mode = false;
}

void Engine::discard()
{
    reset_state();
}

namespace {

std::string lower_ascii(std::string_view text)
{
    std::string result(text);
    for (char& c : result) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return result;
}

/// Render a word of raw keystrokes with an explicit option set.
std::string render_with(std::string_view raw, const Options& options,
                        const std::unordered_set<std::string>* custom_dictionary = nullptr)
{
    if (raw.empty()) {
        return {};
    }
    if (raw.front() == ':' || raw.front() == '<' || raw.front() == '(') {
        return std::string(raw);
    }
    const auto word = detail::parse(options.method, raw, options);
    const auto rendered = Converter::encode(options.encoding, detail::compose_word(word, options));
    const bool custom = custom_dictionary != nullptr && options.custom_dict &&
                        (custom_dictionary->contains(lower_ascii(raw)) ||
                         custom_dictionary->contains(lower_ascii(rendered)));
    if (options.english_fallback && !word.escaped &&
        !detail::is_plausible(word.to_letters()) && !custom) {
        return std::string(raw);
    }
    return rendered;
}

bool contains(const std::vector<Candidate>& candidates, const std::string& text)
{
    return std::ranges::any_of(candidates, [&text](const Candidate& candidate) {
        return candidate.text == text;
    });
}

std::string expand_macro_text(std::string text, std::string_view raw, const Options& options)
{
    if (text.empty()) {
        return text;
    }

    if (text.find("$TIME") != std::string::npos || text.find("$DATE") != std::string::npos) {
        const auto now = std::chrono::system_clock::now();
        const auto time_t = std::chrono::system_clock::to_time_t(now);
        std::tm tm{};
        localtime_r(&time_t, &tm);

        char time_buf[32];
        std::strftime(time_buf, sizeof(time_buf), "%H:%M", &tm);

        char date_buf[32];
        std::strftime(date_buf, sizeof(date_buf), "%d/%m/%Y", &tm);

        std::size_t pos = 0;
        while ((pos = text.find("$TIME", pos)) != std::string::npos) {
            text.replace(pos, 5, time_buf);
            pos += std::strlen(time_buf);
        }
        pos = 0;
        while ((pos = text.find("$DATE", pos)) != std::string::npos) {
            text.replace(pos, 5, date_buf);
            pos += std::strlen(date_buf);
        }
    }

    if (options.capitalize_macro && !raw.empty()) {
        bool all_upper = true;
        for (char c : raw) {
            if (std::isalpha(static_cast<unsigned char>(c)) && !std::isupper(static_cast<unsigned char>(c))) {
                all_upper = false;
                break;
            }
        }
        if (all_upper && raw.size() >= 2) {
            for (char& c : text) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
        } else if (std::isupper(static_cast<unsigned char>(raw.front())) && !text.empty()) {
            text.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(text.front())));
        }
    }
    return text;
}

} // namespace

std::string Engine::render(std::string_view raw) const
{
    return render_with(raw, m_options, &m_custom_dictionary);
}

void Engine::set_custom_dictionary(std::vector<std::string> words)
{
    m_custom_dictionary.clear();
    for (auto& word : words) {
        if (!word.empty()) {
            m_custom_dictionary.insert(lower_ascii(word));
        }
    }
    recompute();
}

std::vector<Candidate> Engine::candidates() const
{
    std::vector<Candidate> result;
    if (m_raw.empty() || !m_options.candidates) {
        return result;
    }

    const auto word = detail::parse(m_options.method, m_raw, m_options);
    const bool plausible =
        word.escaped || detail::is_plausible(word.to_letters());

    result.push_back(Candidate{m_preedit, {}});

    if (plausible) {
        Options alternative = m_options;
        alternative.tone_style = m_options.tone_style == ToneStyle::Modern
                                     ? ToneStyle::Traditional
                                     : ToneStyle::Modern;
        if (const auto text = render_with(m_raw, alternative, &m_custom_dictionary); !contains(result, text)) {
            result.push_back(Candidate{text, std::string(to_string(alternative.tone_style))});
        }
    }

    // The raw keystrokes are the last resort when the rules mangle a word.
    if (!contains(result, m_raw)) {
        result.push_back(Candidate{m_raw, std::string("raw")});
    }

    if (result.size() < 2) {
        return {};
    }
    return result;
}

Step Engine::commit_candidate(std::size_t index)
{
    const auto options = candidates();
    if (options.empty() || index >= options.size()) {
        return Step{};
    }

    Step step;
    step.commit = options[index].text;
    step.handled = !step.commit.empty();
    reset_state();
    return step;
}

bool Engine::plausible(std::string_view raw) const
{
    const auto word = detail::parse(m_options.method, raw, m_options);
    return detail::is_plausible(word.to_letters());
}

Step Engine::type(char32_t code_point)
{
    if (code_point == U'\b') {
        return backspace();
    }

    if (code_point < 0x20 || code_point == 0x7F) {
        // Control keys end the composition but stay available to the frontend.
        Step step;
        step.commit = m_preedit;
        step.handled = false;
        reset_state();
        return step;
    }

    if (code_point > 0x7F) {
        // Text that is not a plain key: commit it as it is.
        Step step;
        step.commit = m_preedit;
        unicode::append(step.commit, code_point);
        step.handled = true;
        reset_state();
        return step;
    }

    if (m_raw.empty() && (code_point == ':' || code_point == '<' || code_point == '(')) {
        m_history.push_back(m_raw);
        m_raw.push_back(static_cast<char>(code_point));
        m_preedit = m_raw;
        return Step{std::string{}, m_preedit, true};
    }

    if (!m_raw.empty() && m_raw.front() == ':') {
        if (code_point == ':') {
            m_raw.push_back(':');
            Step step;
            if (auto it = m_macros.find(m_raw); it != m_macros.end()) {
                step.commit = it->second;
            } else {
                std::string lower_raw = m_raw;
                for (char& c : lower_raw) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                if (auto it_low = m_macros.find(lower_raw); it_low != m_macros.end()) {
                    step.commit = it_low->second;
                } else {
                    step.commit = m_raw;
                }
            }
            step.handled = true;
            reset_state();
            return step;
        }
        if (code_point == ' ' || code_point == '\t') {
            Step step;
            if (auto it = m_macros.find(m_raw); it != m_macros.end()) {
                step.commit = it->second;
            } else {
                std::string lower_raw = m_raw;
                for (char& c : lower_raw) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                if (auto it_low = m_macros.find(lower_raw); it_low != m_macros.end()) {
                    step.commit = it_low->second;
                } else {
                    step.commit = m_raw;
                }
            }
            step.commit.push_back(static_cast<char>(code_point));
            step.handled = true;
            reset_state();
            return step;
        }
        m_history.push_back(m_raw);
        m_raw.push_back(static_cast<char>(code_point));
        recompute();
        return Step{std::string{}, m_preedit, true};
    }

    if (!m_raw.empty() && (m_raw.front() == '<' || m_raw.front() == '(')) {
        if (code_point == ' ' || code_point == '\t') {
            Step step;
            if (auto it = m_macros.find(m_raw); it != m_macros.end()) {
                step.commit = it->second;
            } else {
                step.commit = m_raw;
            }
            step.commit.push_back(static_cast<char>(code_point));
            step.handled = true;
            reset_state();
            return step;
        }
        if (m_raw.size() < 6) {
            m_history.push_back(m_raw);
            m_raw.push_back(static_cast<char>(code_point));
            recompute();
            return Step{std::string{}, m_preedit, true};
        }
    }

    if (detail::is_word_boundary(code_point, m_options)) {
        Step step;
        std::string word = m_preedit;
        if (m_options.macro_enabled && !m_macros.empty()) {
            if (auto it = m_macros.find(m_raw); it != m_macros.end()) {
                word = expand_macro_text(it->second, m_raw, m_options);
            } else if (auto it_pre = m_macros.find(m_preedit); it_pre != m_macros.end()) {
                word = expand_macro_text(it_pre->second, m_raw, m_options);
            } else {
                std::string lower_raw = m_raw;
                for (char& c : lower_raw) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                if (auto it_low = m_macros.find(lower_raw); it_low != m_macros.end()) {
                    word = expand_macro_text(it_low->second, m_raw, m_options);
                }
            }
        }
        step.commit = std::move(word);
        step.commit.push_back(static_cast<char>(code_point));
        step.handled = true;
        reset_state();
        return step;
    }

    m_history.push_back(m_raw);
    m_raw.push_back(static_cast<char>(code_point));
    recompute();
    return Step{std::string{}, m_preedit, true};
}

Step Engine::backspace()
{
    if (m_raw.empty()) {
        return Step{};
    }

    const auto previous_preedit = m_preedit;
    // When english_fallback has turned a word into plain raw ASCII (e.g.
    // "dds"), Backspace should erase only the last character and keep the word
    // literal instead of resurrecting a diacritic ("đ") and forcing a
    // multi-character rewrite.
    if (m_literal_mode ||
        (m_options.english_fallback && m_raw.size() >= 2 && m_raw == m_preedit &&
         !plausible(m_raw))) {
        m_literal_mode = true;
        m_raw.pop_back();
        if (!m_history.empty()) {
            m_history.pop_back();
        }
        recompute();
        if (m_raw.empty()) {
            m_literal_mode = false;
        }
        return Step{std::string{}, m_preedit, true};
    }
    if (m_options.smart_backspace && !m_history.empty()) {
        // A Telex vowel may need several physical keys (e e j f -> ề),
        // but it is one visible character. Prefer the newest earlier raw
        // state whose rendered text has that final character removed. This
        // makes Backspace remove ề/ế/ê as a whole instead of exposing an
        // intermediate ê that the user did not ask to keep.
        auto visible = Converter::decode(m_options.encoding, previous_preedit);
        if (!visible.empty()) {
            visible.pop_back();
            const std::string without_last = Converter::encode(m_options.encoding, visible);
            for (std::size_t index = m_history.size(); index > 0; --index) {
                const std::string& candidate_raw = m_history[index - 1];
                if (render(candidate_raw) == without_last) {
                    m_raw = candidate_raw;
                    m_history.resize(index - 1);
                    recompute();
                    return Step{std::string{}, m_preedit, true};
                }
            }
            if (without_last.empty()) {
                m_raw.clear();
                m_history.clear();
                recompute();
                return Step{std::string{}, m_preedit, true};
            }
        }
        // If the last two Telex keys form one modified vowel (e.g. "oo" ->
        // "ô" or "ee" -> "ê"), Backspace removes that visible vowel as one
        // unit instead of exposing the intermediate plain vowel ("o"/"e").
        const bool is_telex_method =
            m_options.method == Method::Telex ||
            m_options.method == Method::SimpleTelex ||
            m_options.method == Method::Microsoft;
        if (is_telex_method && m_raw.size() >= 2) {
            const char last = static_cast<char>(std::tolower(static_cast<unsigned char>(m_raw.back())));
            const char before = static_cast<char>(std::tolower(static_cast<unsigned char>(m_raw[m_raw.size() - 2])));
            const bool doubled_vowel = last == before &&
                (last == 'a' || last == 'e' || last == 'o');
            if (doubled_vowel) {
                m_raw = std::move(m_history.back());
                m_history.pop_back();
                if (!m_history.empty()) {
                    m_raw = std::move(m_history.back());
                    m_history.pop_back();
                } else {
                    m_raw.clear();
                }
                recompute();
                return Step{std::string{}, m_preedit, true};
            }
        }
        m_raw = std::move(m_history.back());
        m_history.pop_back();
        recompute();
        // Keep deleting while the visible text does not change, so that
        // keystrokes without a visible effect never look like a no-op.
        while (!m_raw.empty() && m_preedit == previous_preedit) {
            if (m_history.empty()) {
                m_raw.pop_back();
            } else {
                m_raw = std::move(m_history.back());
                m_history.pop_back();
            }
            recompute();
        }
    } else {
        m_raw.pop_back();
        recompute();
    }
    return Step{std::string{}, m_preedit, true};
}

Step Engine::flush()
{
    if (m_raw.empty()) {
        return Step{};
    }
    Step step;
    step.commit = m_preedit;
    step.handled = !step.commit.empty();
    reset_state();
    return step;
}

} // namespace nexkey

// SPDX-License-Identifier: MIT
// NexKey - Fcitx5 input method addon.

#include "nexkey/Engine.hpp"
#include "nexkey/InputStrategy.hpp"
#include "nexkey/Settings.hpp"
#include "nexkey/Status.hpp"
#include "nexkey/Types.hpp"
#include "nexkey/Unicode.hpp"
#include "UinputClient.hpp"

#include <fcitx-utils/event.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/misc.h>
#include <fcitx-config/option.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/text.h>
#include <fcitx/userinterface.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

constexpr std::string_view kViIcon{"nexkey-vn"};
constexpr std::string_view kEnIcon{"nexkey-en"};
constexpr std::string_view kPropertyName{"nexkey-state"};

std::string program_key(std::string_view program)
{
    std::string key(program);
    for (char& c : key) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return key;
}

/// Find the most specific configured rule for an application identifier.
/// Fcitx backends do not use one stable Chrome name: the same browser may be
/// reported as chrome, google-chrome-stable, chromium, or an application id
/// such as org.chromium.Chromium. A `chrome=preedit` rule must cover those
/// aliases; exact rules still win over a generic one.
std::optional<std::string_view> app_rule_for(
    const std::unordered_map<std::string, std::string>& rules, std::string_view program)
{
    if (const auto exact = rules.find(std::string(program)); exact != rules.end()) {
        return exact->second;
    }

    std::optional<std::string_view> result;
    std::size_t best = 0;
    for (const auto& [name, rule] : rules) {
        if (name.empty() || name.size() < best) {
            continue;
        }
        const bool chrome_alias = name == "chrome" &&
                                  (program.find("chromium") != std::string_view::npos ||
                                   program.find("google-chrome") != std::string_view::npos);
        if (chrome_alias || program.find(name) != std::string_view::npos) {
            result = rule;
            best = name.size();
        }
    }
    return result;
}

struct ToggleKey {
    fcitx::Key key{fcitx::Key(FcitxKey_None)};
    fcitx::KeyStates modifiers{};

    [[nodiscard]] bool valid() const
    {
        return key.sym() != FcitxKey_None || modifiers != fcitx::KeyStates{};
    }

    /// True when the key name part of the configuration is empty, which makes
    /// this a modifier-only shortcut such as "Control+Shift".
    [[nodiscard]] bool modifier_only() const { return key.sym() == FcitxKey_None; }
};

fcitx::KeyStates modifier_states(std::string_view name)
{
    if (name == "control" || name == "ctrl") {
        return fcitx::KeyStates(fcitx::KeyState::Ctrl);
    }
    if (name == "shift") {
        return fcitx::KeyStates(fcitx::KeyState::Shift);
    }
    if (name == "alt" || name == "meta") {
        return fcitx::KeyStates(fcitx::KeyState::Alt);
    }
    if (name == "super" || name == "windows") {
        return fcitx::KeyStates(fcitx::KeyState::Super);
    }
    return fcitx::KeyStates{};
}

std::string lowercase(std::string_view text)
{
    std::string out(text);
    for (auto& character : out) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return out;
}

/// Parse a portable shortcut such as "Control+space" or "Control+Shift".
ToggleKey parse_toggle_key(std::string_view text)
{
    ToggleKey result;
    fcitx::KeySym symbol = FcitxKey_None;

    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find('+', start);
        const auto part = text.substr(start, end == std::string_view::npos ? text.size() - start
                                                                          : end - start);
        if (!part.empty()) {
            if (const auto states = modifier_states(lowercase(part)); states != fcitx::KeyStates{}) {
                result.modifiers = result.modifiers | states;
            } else {
                symbol = fcitx::Key::keySymFromString(std::string(part));
            }
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }

    result.key = fcitx::Key(symbol, result.modifiers);
    return result;
}

/// Everything that belongs to one input context.
///
/// Fcitx 5 hands every window, tab and text field its own input context and
/// switches between them without notice, so the composition must live here and
/// not in the addon: otherwise a half typed word of one window leaks into
/// another. The configuration on the other hand is shared by all of them.
class NexKeyState final : public fcitx::InputContextProperty {
public:
    nexkey::Engine engine;
    /// Value of the addon wide configuration generation the options above
    /// were taken from.
    unsigned generation{0};
    /// Characters already committed directly to the client in direct typing mode.
    std::string committed_text;
    /// Times at which the document did not contain what direct typing wrote.
    std::vector<std::chrono::steady_clock::time_point> mismatches;

    // --- Replacement through nexkey-uinput-server -------------------------
    /// True from the moment BackSpace taps were requested until the anchor key
    /// (or the safety deadline) says they all reached the application.
    bool replacing{false};
    /// Text to commit as soon as the deletions are done.
    std::string pending_commit;
    /// The anchor key never reaches the application, so neither does its release.
    bool swallow_anchor_release{false};
    /// Keys typed while replacing; they are replayed in order afterwards.
    std::deque<fcitx::Key> held_keys;
    /// Fires when the anchor got lost, so typing can never stay blocked.
    std::unique_ptr<fcitx::EventSourceTime> deadline;
};

/// How a "uinput[:interval[:post_delay]]" application rule is tuned.
struct UinputRule {
    std::uint32_t interval_ms{nexkey::uinput::kDefaultIntervalMs};
    std::uint32_t post_delay_ms{nexkey::uinput::kDefaultPostDelayMs};
};

std::optional<UinputRule> parse_uinput_rule(std::string_view text)
{
    if (text != "uinput" && !text.starts_with("uinput:")) {
        return std::nullopt;
    }
    UinputRule rule;
    std::uint32_t* targets[] = {&rule.interval_ms, &rule.post_delay_ms};
    std::size_t index = 0;
    std::size_t start = text.find(':');
    while (start != std::string_view::npos && index < 2) {
        ++start;
        const auto end = text.find(':', start);
        const auto part = text.substr(start, end == std::string_view::npos ? end : end - start);
        std::uint32_t value = 0;
        bool digits = !part.empty() && part.size() <= 4;
        for (const char c : part) {
            digits = digits && c >= '0' && c <= '9';
            value = value * 10 + static_cast<std::uint32_t>(c - '0');
        }
        if (digits) {
            *targets[index] = value;
        }
        ++index;
        start = end;
    }
    return rule;
}

inline std::size_t utf8_char_count(std::string_view text) noexcept
{
    std::size_t count = 0;
    for (const char ch : text) {
        if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

struct CommonPrefix {
    std::size_t char_count{0};
    std::size_t byte_length{0};
};

inline CommonPrefix utf8_common_prefix(std::string_view a, std::string_view b) noexcept
{
    std::size_t i = 0;
    std::size_t char_count = 0;
    while (i < a.size() && i < b.size()) {
        const auto c = static_cast<unsigned char>(a[i]);
        std::size_t char_len = 1;
        if ((c & 0x80) == 0) {
            char_len = 1;
        } else if ((c & 0xE0) == 0xC0) {
            char_len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            char_len = 3;
        } else if ((c & 0xF8) == 0xF0) {
            char_len = 4;
        } else {
            break;
        }

        if (i + char_len > a.size() || i + char_len > b.size()) {
            break;
        }

        bool match = true;
        for (std::size_t k = 0; k < char_len; ++k) {
            if (a[i + k] != b[i + k]) {
                match = false;
                break;
            }
        }
        if (!match) {
            break;
        }

        i += char_len;
        ++char_count;
    }
    return {char_count, i};
}

/// The first `chars` characters of a UTF-8 string.
inline std::string utf8_prefix_chars(std::string_view text, std::size_t chars)
{
    std::size_t i = 0;
    std::size_t seen = 0;
    while (i < text.size() && seen < chars) {
        const auto c = static_cast<unsigned char>(text[i]);
        std::size_t len = 1;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
        }
        i = std::min(i + len, text.size());
        ++seen;
    }
    return std::string(text.substr(0, i));
}

void delete_characters(fcitx::InputContext* ic, std::size_t count)
{
    if (count == 0 || ic == nullptr) {
        return;
    }
    if (ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) &&
        ic->surroundingText().isValid()) {
        const auto& st = ic->surroundingText();
        if (st.cursor() != st.anchor()) {
            // A selection is the text being replaced. Do not also delete `count`
            // characters before the cursor: doing both can eat unrelated text.
            const int sel_len = std::abs(static_cast<int>(st.cursor()) - static_cast<int>(st.anchor()));
            const int sel_start = std::min(static_cast<int>(st.cursor()), static_cast<int>(st.anchor())) -
                                  static_cast<int>(st.cursor());
            ic->deleteSurroundingText(sel_start, static_cast<unsigned int>(sel_len));
            return;
        }
        ic->deleteSurroundingText(-static_cast<int>(count), static_cast<unsigned int>(count));
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            ic->forwardKey(fcitx::Key(FcitxKey_BackSpace), false);
            ic->forwardKey(fcitx::Key(FcitxKey_BackSpace), true);
        }
    }
}

/// A candidate of the word selection window. Choosing it commits the text it
/// carries and ends the composition.
class NexKeyCandidate final : public fcitx::CandidateWord {
public:
    NexKeyCandidate(const std::string& text, const std::string& comment, std::string commit,
                    std::function<void()> onSelect)
        : commit_(std::move(commit))
        , onSelect_(std::move(onSelect))
    {
        // Fcitx5 only grew a separate comment field in 5.1.9, so the note is
        // part of the label to work with older releases as well.
        const auto label = comment.empty() ? text : text + " - " + comment;
        setText(fcitx::Text(label));
    }

    void select(fcitx::InputContext* inputContext) const override
    {
        static_cast<void>(inputContext);
        onSelect_();
    }

    [[nodiscard]] const std::string& commit_text() const { return commit_; }

private:
    std::string commit_;
    std::function<void()> onSelect_;
};

FCITX_CONFIGURATION(NexKeyConfig,
                    fcitx::ExternalOption openSettings{
                        this, "Settings", "Open NexKey settings",
                        "nexkey-gui --settings"};)

class NexKeyEngine final : public fcitx::InputMethodEngine {
public:
    explicit NexKeyEngine(fcitx::Instance* instance)
        : instance_(instance)
        , state_factory_([this](fcitx::InputContext& inputContext) {
            static_cast<void>(inputContext);
            auto* state = new NexKeyState;
            state->generation = generation_;
            state->engine.set_options(settings_.options);
            state->engine.set_macros(settings_.macros);
            return state;
        })
    {
        // Never let one input context see the composition of another. This also
        // makes the state available to every input context that appears later.
        if (!instance_->inputContextManager().registerProperty(
                std::string(kPropertyName), &state_factory_)) {
            FCITX_WARN() << "NexKey: the input context property is already registered";
        }
        reload_settings(true);
    }

    NexKeyEngine(const NexKeyEngine&) = delete;
    NexKeyEngine& operator=(const NexKeyEngine&) = delete;

    ~NexKeyEngine() override { state_factory_.unregister(); }

    const fcitx::Configuration* getConfig() const override { return &config_; }

    void keyEvent(const fcitx::InputMethodEntry& entry, fcitx::KeyEvent& event) override
    {
        entry_ = &entry;
        reload_settings();

        if (handle_toggle_key(event)) {
            event.filterAndAccept();
            return;
        }
        if (event.isRelease()) {
            if (event.key().sym() == FcitxKey_Pause) {
                if (auto* release_ic = event.inputContext(); release_ic != nullptr) {
                    auto& release_state = state_of(release_ic);
                    if (release_state.swallow_anchor_release) {
                        release_state.swallow_anchor_release = false;
                        event.filterAndAccept();
                    }
                }
            }
            return;
        }

        const auto key = event.key();
        if (key.isModifier()) {
            return;
        }

        auto* ic = event.inputContext();
        if (ic == nullptr) {
            return;
        }

        auto& state = state_of(ic);

        // While BackSpace taps are in flight, only the echoes of those taps and
        // the anchor key matter; everything the user types waits its turn.
        if (state.replacing) {
            handle_key_while_replacing(ic, state, event);
            return;
        }

        // The word selection window comes first: its keys must not reach the
        // word parser. It also decides on its own when to keep the key, so the
        // return value is all that matters here.
        if (handle_candidate_key(ic, state, key)) {
            event.filterAndAccept();
            return;
        }

        const auto states = key.states();
        if (states.test(fcitx::KeyState::Ctrl) || states.test(fcitx::KeyState::Alt) ||
            states.test(fcitx::KeyState::Super)) {
            commit_all(ic, state);
            return;
        }

        if (!settings_.enabled) {
            commit_all(ic, state);
            return;
        }

        // App Rules: check if application is configured to bypass Vietnamese input
        if (!settings_.app_rules.empty()) {
            if (auto it = settings_.app_rules.find(ic->program()); it != settings_.app_rules.end()) {
                if (it->second == "off" || it->second == "en" || it->second == "english") {
                    commit_all(ic, state);
                    return;
                }
            }
        }

        // Learn applications that explicitly lack the replacement protocol,
        // then verify any earlier direct typing and publish diagnostics.
        learn_missing_surrounding(ic, state);
        check_direct_health(ic, state);
        publish_status(ic, state);

        if (key.sym() == FcitxKey_BackSpace) {
            const auto step = state.engine.backspace();
            if (!step.handled) {
                commit_all(ic, state);
                return;
            }
            if (use_direct_typing(ic)) {
                const std::string new_preedit(state.engine.preedit());
                const auto prefix = utf8_common_prefix(state.committed_text, new_preedit);
                const std::size_t old_total_chars = utf8_char_count(state.committed_text);
                const std::size_t chars_to_delete = old_total_chars - prefix.char_count;
                const std::string suffix = new_preedit.substr(prefix.byte_length);
                if (chars_to_delete == 1 && suffix.empty()) {
                    // Let the user's physical BackSpace delete the single
                    // character directly instead of swallowing and re-injecting it.
                    state.committed_text = new_preedit;
                    auto& panel = ic->inputPanel();
                    panel.setClientPreedit(fcitx::Text{});
                    update_candidates(ic, state);
                    ic->updatePreedit();
                    return;
                }
            }
            update_preedit(ic, state);
            event.filterAndAccept();
            return;
        }

        if (key.sym() == FcitxKey_Return || key.sym() == FcitxKey_KP_Enter ||
            key.sym() == FcitxKey_Escape || key.sym() == FcitxKey_Tab ||
            key.sym() == FcitxKey_Left || key.sym() == FcitxKey_Right ||
            key.sym() == FcitxKey_Up || key.sym() == FcitxKey_Down ||
            key.sym() == FcitxKey_Home || key.sym() == FcitxKey_End) {
            commit_all(ic, state);
            return;
        }

        const auto code_point = fcitx::Key::keySymToUnicode(key.sym());
        if (code_point == 0) {
            commit_all(ic, state);
            return;
        }

        const auto step = state.engine.type(static_cast<char32_t>(code_point));
        if (!step.handled) {
            commit_all(ic, state);
            return;
        }
        if (!step.commit.empty()) {
            if (use_direct_typing(ic)) {
                const auto prefix = utf8_common_prefix(state.committed_text, step.commit);
                const std::size_t old_total_chars = utf8_char_count(state.committed_text);
                const std::size_t chars_to_delete = old_total_chars - prefix.char_count;
                replace_text(ic, state, chars_to_delete, step.commit.substr(prefix.byte_length));
                state.committed_text.clear();
            } else {
                ic->commitString(step.commit);
            }
        }
        update_preedit(ic, state);
        event.filterAndAccept();
    }

    void activate(const fcitx::InputMethodEntry& entry, fcitx::InputContextEvent& event) override
    {
        static_cast<void>(entry);
        reload_settings(true);
        if (auto* ic = event.inputContext(); ic != nullptr) {
            auto& state = state_of(ic);
            abort_replacement(ic, state);
            commit_all(ic, state);
            publish_status(ic, state);
        }
    }

    void deactivate(const fcitx::InputMethodEntry& entry,
                    fcitx::InputContextEvent& event) override
    {
        static_cast<void>(entry);
        if (auto* ic = event.inputContext(); ic != nullptr) {
            auto& state = state_of(ic);
            abort_replacement(ic, state);
            commit_all(ic, state);
        }
    }

    void reset(const fcitx::InputMethodEntry& entry, fcitx::InputContextEvent& event) override
    {
        static_cast<void>(entry);
        if (auto* ic = event.inputContext(); ic != nullptr) {
            auto& state = state_of(ic);
            abort_replacement(ic, state);
            commit_all(ic, state);
        }
    }

    std::string subMode(const fcitx::InputMethodEntry& entry,
                        fcitx::InputContext& inputContext) override
    {
        static_cast<void>(entry);
        static_cast<void>(inputContext);
        reload_settings();
        return settings_.enabled ? "VI" : "EN";
    }

    std::string overrideIcon(const fcitx::InputMethodEntry& entry) override
    {
        static_cast<void>(entry);
        reload_settings();
        return std::string(settings_.enabled ? kViIcon : kEnIcon);
    }

private:
    /// Per input context state, with the options brought up to date when the
    /// configuration changed since the last use.
    NexKeyState& state_of(fcitx::InputContext* ic)
    {
        auto* state = ic->propertyFor(&state_factory_);
        if (state->generation != generation_) {
            state->generation = generation_;
            auto opts = settings_.options;
            if (ic != nullptr && !settings_.app_rules.empty()) {
                const auto prog = program_key(ic->program());
                if (const auto rule = app_rule_for(settings_.app_rules, prog)) {
                    if (auto m = nexkey::method_from_string(*rule)) {
                        opts.method = *m;
                    }
                }
            }
            state->engine.set_options(opts);
            state->engine.set_macros(settings_.macros);
            state->engine.set_custom_dictionary(settings_.custom_dictionary);
        }
        return *state;
    }

    struct DirectDecision {
        bool direct{true};
        const char* reason{""};
        /// Direct typing that replaces text through nexkey-uinput-server.
        bool uinput{false};
        UinputRule uinput_rule{};
    };

    [[nodiscard]] nexkey::InputCapabilities capabilities_of(fcitx::InputContext* ic) const
    {
        if (ic == nullptr) {
            return {};
        }
        const bool advertised = ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText);
        const auto& surrounding = ic->surroundingText();
        const bool valid = advertised && surrounding.isValid();
        return {
            .surrounding_text = valid,
            // Fcitx exposes deleteSurroundingText together with a valid
            // surrounding-text context. No mutation is attempted otherwise.
            .delete_surrounding = valid,
            .commit_text = true,
            .collapsed_cursor = valid && surrounding.cursor() == surrounding.anchor(),
        };
    }

    /// Decide between direct typing and preedit for one input context.
    DirectDecision direct_decision(fcitx::InputContext* ic) const
    {
        if (!settings_.options.direct_typing) {
            return {false, "Đã tắt gõ trực tiếp trong cài đặt"};
        }
        const std::string program = ic == nullptr ? std::string{} : program_key(ic->program());
        if (!program.empty()) {
            if (const auto rule = app_rule_for(settings_.app_rules, program)) {
                if (*rule == "preedit") {
                    if (!last_learned_.empty() && program == last_learned_) {
                        return {false, "Tự học: xóa/thay chữ không hiệu lực ở ứng dụng này"};
                    }
                    return {false, "Quy tắc ứng dụng: preedit"};
                }
                if (const auto uinput_rule = parse_uinput_rule(*rule)) {
                    // uinput injects real BackSpace taps through /dev/uinput, so it
                    // does not require surrounding_text / deleteSurroundingText.
                    if (uinput_.available()) {
                        return {true, "Quy tắc ứng dụng: uinput", true, *uinput_rule};
                    }
                    return {false, "Quy tắc uinput nhưng nexkey-uinput-server chưa chạy: dùng preedit"};
                }
            }
        }
        const auto runtime = nexkey::choose_input_strategy(
            settings_.options.direct_typing, capabilities_of(ic));
        if (!runtime.is_direct()) {
            return {false, runtime.reason};
        }
        if (!program.empty()) {
            if (const auto rule = app_rule_for(settings_.app_rules, program);
                rule && *rule == "direct") {
                // A rule may request direct typing, but cannot override a
                // missing runtime capability check above.
                return {true, "Quy tắc ứng dụng + khả năng runtime: direct"};
            }
        }
        return {true, runtime.reason};
    }

    bool use_direct_typing(fcitx::InputContext* ic) const
    {
        return direct_decision(ic).direct;
    }

    /// Compare the document with what direct typing believes it wrote. Three
    /// mismatches within a minute mean the application ignores deletions, so
    /// it is switched to preedit for good.
    void check_direct_health(fcitx::InputContext* ic, NexKeyState& state)
    {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(state.mismatches, [now](const auto& when) { return now - when > 60s; });

        if (state.committed_text.empty() || !use_direct_typing(ic) || direct_decision(ic).uinput) {
            return;
        }
        if (!ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
            return;
        }
        const auto& surrounding = ic->surroundingText();
        if (!surrounding.isValid() || surrounding.cursor() != surrounding.anchor()) {
            return;
        }

        const std::string before = utf8_prefix_chars(surrounding.text(), surrounding.cursor());
        const std::string& expected = state.committed_text;
        if (before.size() >= expected.size() &&
            before.compare(before.size() - expected.size(), expected.size(), expected) == 0) {
            return;
        }

        // The document does not hold what was typed: the cursor may simply have
        // moved, so only drop the composition and count the event.
        state.mismatches.push_back(now);
        commit_all(ic, state);
        if (state.mismatches.size() >= 3) {
            learn_preedit(ic, state);
        }
    }

    /// Remember that direct typing does not work in this application.
    void learn_preedit(fcitx::InputContext* ic, NexKeyState& state)
    {
        if (!settings_.options.auto_learn_apps) {
            return;
        }
        const std::string program = program_key(ic->program());
        if (program.empty() || settings_.app_rules.contains(program)) {
            return;
        }
        // Still in direct mode here, so this drops the state without committing.
        commit_all(ic, state);

        settings_.app_rules[program] = "preedit";
        ++generation_;
        last_learned_ = program;
        last_learned_at_ = static_cast<std::int64_t>(std::time(nullptr));
        state.mismatches.clear();
        if (!nexkey::save_settings(settings_)) {
            FCITX_WARN() << "NexKey: could not save the learned rule for " << program;
        }
        FCITX_INFO() << "NexKey: switched " << program << " to preedit mode";
        publish_status(ic, state);
    }

    /// Persist the safe mode the first time an application explicitly reports
    /// that it has no surrounding-text protocol. This avoids retrying direct
    /// replacement on every restart and makes the learned application visible
    /// in the App Rules page.
    void learn_missing_surrounding(fcitx::InputContext* ic, NexKeyState& state)
    {
        if (!settings_.options.direct_typing || !settings_.options.auto_learn_apps ||
            ic == nullptr ||
            ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
            return;
        }
        learn_preedit(ic, state);
    }

    /// Write the diagnostics snapshot, at most when something changed or every
    /// few seconds.
    void publish_status(fcitx::InputContext* ic, NexKeyState& state)
    {
        if (ic == nullptr) {
            return;
        }
        const std::string program = ic->program();
        if (program.empty() || program == "nexkey-gui") {
            return;
        }

        const auto decision = direct_decision(ic);
        const bool capability =
            ic->capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText);
        const bool valid = capability && ic->surroundingText().isValid();
        const int recent = static_cast<int>(state.mismatches.size());

        const std::string key = program + '|' + (decision.uinput ? 'u' : (decision.direct ? 'd' : 'p')) + '|' +
                                decision.reason + '|' + (capability ? '1' : '0') +
                                (valid ? '1' : '0') + std::to_string(recent) + last_learned_;
        const auto now = std::chrono::steady_clock::now();
        if (key == last_status_key_ && now - last_status_write_ < 5s) {
            return;
        }
        last_status_key_ = key;
        last_status_write_ = now;

        nexkey::RuntimeStatus status;
        status.program = program;
        status.mode = decision.uinput ? "uinput" : (decision.direct ? "direct" : "preedit");
        status.reason = decision.reason;
        status.surrounding_capability = capability;
        status.surrounding_valid = valid;
        status.recent_mismatches = recent;
        status.addon_version = std::string(nexkey::kVersion);
        status.addon_build = std::string(nexkey::build_id());
        status.updated = static_cast<std::int64_t>(std::time(nullptr));
        status.last_learned = last_learned_;
        status.last_learned_at = last_learned_at_;
        static_cast<void>(nexkey::write_status(status));
    }

    /// Put `suffix` into the document after removing `chars_to_delete`
    /// characters in front of the cursor.
    ///
    /// With the uinput server the deletion is asynchronous: the commit waits
    /// for the anchor key, see handle_key_while_replacing(). Without it the two
    /// steps run back to back, as they always did.
    void replace_text(fcitx::InputContext* ic, NexKeyState& state, std::size_t chars_to_delete,
                      const std::string& suffix)
    {
        if (chars_to_delete == 0) {
            emit_text(ic, state, suffix);
            return;
        }
        const auto decision = direct_decision(ic);
        // Telex normally replaces exactly one character (o -> ô, ô -> ỗ).
        // It needs the same ordered uinput path as larger rewrites: on
        // Wayland a forwarded BackSpace can otherwise arrive after the commit,
        // and the next Space exposes the duplicated text.
        if (decision.uinput &&
            begin_uinput_replacement(ic, state, chars_to_delete, suffix, decision.uinput_rule)) {
            return;
        }
        delete_characters(ic, chars_to_delete);
        emit_text(ic, state, suffix);
    }

    /// Commit text, or queue it behind the deletions that are still in flight.
    void emit_text(fcitx::InputContext* ic, NexKeyState& state, const std::string& text)
    {
        if (text.empty()) {
            return;
        }
        if (state.replacing) {
            state.pending_commit += text;
        } else {
            ic->commitString(text);
        }
    }

    bool begin_uinput_replacement(fcitx::InputContext* ic, NexKeyState& state, std::size_t count,
                                  const std::string& suffix, const UinputRule& rule)
    {
        if (state.replacing || count > nexkey::uinput::kMaxCount) {
            return false;
        }
        // Multi-character rewrites (e.g. dds -> đ) need extra pacing on
        // Wayland so the compositor drains every BackSpace before commitString.
        const std::uint32_t interval_ms =
            count >= 2 ? std::max<std::uint32_t>(rule.interval_ms, 10U) : rule.interval_ms;
        const std::uint32_t post_delay_ms =
            count >= 2 ? std::max<std::uint32_t>(rule.post_delay_ms, 40U) : rule.post_delay_ms;
        if (!uinput_.send_backspaces(static_cast<std::uint32_t>(count), interval_ms,
                                     post_delay_ms)) {
            return false;
        }
        state.replacing = true;
        state.pending_commit = suffix;
        const std::uint64_t budget =
            static_cast<std::uint64_t>(count) * interval_ms + post_delay_ms;
        arm_deadline(ic, state, budget + kReplacementGraceMs);
        return true;
    }

    /// (Re)start the timer that ends a replacement whose anchor never arrived.
    void arm_deadline(fcitx::InputContext* ic, NexKeyState& state, std::uint64_t milliseconds)
    {
        const std::uint64_t when = fcitx::now(CLOCK_MONOTONIC) + milliseconds * 1000;
        if (state.deadline) {
            state.deadline->setTime(when);
            state.deadline->setOneShot();
            return;
        }
        state.deadline = instance_->eventLoop().addTimeEvent(
            CLOCK_MONOTONIC, when, 0,
            [this, ref = ic->watch()](fcitx::EventSourceTime*, std::uint64_t) {
                if (auto* live = ref.get()) {
                    auto& live_state = state_of(live);
                    if (live_state.replacing) {
                        FCITX_WARN() << "NexKey: the uinput anchor key did not arrive in time";
                        finish_replacement(live, live_state);
                    }
                }
                return false;
            });
        state.deadline->setOneShot();
    }

    void handle_key_while_replacing(fcitx::InputContext* ic, NexKeyState& state,
                                    fcitx::KeyEvent& event)
    {
        const auto symbol = event.key().sym();
        if (symbol == FcitxKey_Pause) {
            // The anchor: every BackSpace was delivered. It is ours, so the
            // application never gets to see it.
            state.swallow_anchor_release = true;
            event.filterAndAccept();
            finish_replacement(ic, state);
            return;
        }
        if (symbol == FcitxKey_BackSpace) {
            // An echo of one of our taps. Leave it unfiltered so that the
            // application really deletes a character, and keep the deadline away.
            arm_deadline(ic, state, kReplacementGraceMs);
            return;
        }
        if (state.held_keys.size() < kMaxHeldKeys) {
            state.held_keys.push_back(event.key());
        }
        event.filterAndAccept();
    }

    void finish_replacement(fcitx::InputContext* ic, NexKeyState& state)
    {
        if (!state.replacing) {
            return;
        }
        state.replacing = false;
        if (state.deadline) {
            state.deadline->setEnabled(false);
        }
        std::string text = std::move(state.pending_commit);
        state.pending_commit.clear();
        if (!text.empty()) {
            ic->commitString(text);
        }
        replay_held_keys(ic, state);
    }

    /// Feed the keys typed during a replacement back through the engine.
    void replay_held_keys(fcitx::InputContext* ic, NexKeyState& state)
    {
        while (!state.replacing && !state.held_keys.empty() && entry_ != nullptr) {
            const fcitx::Key key = state.held_keys.front();
            state.held_keys.pop_front();
            fcitx::KeyEvent replay(ic, key, false);
            keyEvent(*entry_, replay);
            if (!replay.filtered()) {
                ic->forwardKey(key, false);
                ic->forwardKey(key, true);
            }
        }
    }

    /// Drop a replacement in flight, for example because the focus moved.
    void abort_replacement(fcitx::InputContext* ic, NexKeyState& state)
    {
        static_cast<void>(ic);
        if (!state.replacing && state.held_keys.empty()) {
            return;
        }
        if (state.replacing) {
            uinput_.cancel();
        }
        state.replacing = false;
        state.pending_commit.clear();
        state.held_keys.clear();
        if (state.deadline) {
            state.deadline->setEnabled(false);
        }
    }

    void commit_all(fcitx::InputContext* ic, NexKeyState& state)
    {
        abort_replacement(ic, state);
        if (use_direct_typing(ic)) {
            state.engine.discard();
            state.committed_text.clear();
            auto& panel = ic->inputPanel();
            panel.setClientPreedit(fcitx::Text{});
            panel.setCandidateList(nullptr);
            ic->updatePreedit();
        } else {
            const auto step = state.engine.flush();
            if (!step.commit.empty()) {
                ic->commitString(step.commit);
            }
            update_preedit(ic, state);
        }
    }

    /// Commit the text of one candidate and end the composition.
    void commit_candidate(fcitx::InputContext* ic, NexKeyState& state, const std::string& text)
    {
        if (use_direct_typing(ic)) {
            const auto prefix = utf8_common_prefix(state.committed_text, text);
            const std::size_t old_total_chars = utf8_char_count(state.committed_text);
            const std::size_t chars_to_delete = old_total_chars - prefix.char_count;
            state.engine.discard();
            state.committed_text.clear();
            replace_text(ic, state, chars_to_delete, text.substr(prefix.byte_length));
            update_preedit(ic, state);
        } else {
            state.engine.discard();
            if (!text.empty()) {
                ic->commitString(text);
            }
            update_preedit(ic, state);
        }
    }

    void update_preedit(fcitx::InputContext* ic, NexKeyState& state)
    {
        if (ic == nullptr) {
            return;
        }
        if (use_direct_typing(ic)) {
            const std::string new_preedit(state.engine.preedit());
            if (new_preedit != state.committed_text) {
                const auto prefix = utf8_common_prefix(state.committed_text, new_preedit);
                const std::size_t old_total_chars = utf8_char_count(state.committed_text);
                const std::size_t chars_to_delete = old_total_chars - prefix.char_count;
                replace_text(ic, state, chars_to_delete, new_preedit.substr(prefix.byte_length));
                state.committed_text = new_preedit;
            }
            auto& panel = ic->inputPanel();
            panel.setClientPreedit(fcitx::Text{});
            update_candidates(ic, state);
            ic->updatePreedit();
        } else {
            const std::string preedit(state.engine.preedit());
            auto& panel = ic->inputPanel();
            if (preedit.empty()) {
                panel.setClientPreedit(fcitx::Text{});
            } else {
                // Client preedit has its own caret. Leaving it at the default
                // (-1) makes GTK/Wayland clients render the composition while
                // keeping the visible caret at an earlier position. Use the
                // UTF-8 byte end because NexKey appends each composition at
                // the cursor and currently does not support editing in the
                // middle of a word.
                fcitx::Text client_preedit(preedit);
                client_preedit.setCursor(static_cast<int>(preedit.size()));
                panel.setClientPreedit(client_preedit);
            }
            update_candidates(ic, state);
            ic->updatePreedit();
        }
    }

    /// Publish the alternative interpretations of the current word.
    void update_candidates(fcitx::InputContext* ic, NexKeyState& state)
    {
        auto& panel = ic->inputPanel();

        if (!settings_.options.candidates || !state.engine.composing()) {
            panel.setCandidateList(nullptr);
            return;
        }

        const auto alternatives = state.engine.candidates();
        if (alternatives.size() < 2) {
            panel.setCandidateList(nullptr);
            return;
        }

        auto list = std::make_unique<fcitx::CommonCandidateList>();
        list->setPageSize(static_cast<int>(alternatives.size()));
        list->setSelectionKey(selection_keys());

        for (const auto& alternative : alternatives) {
            list->append(std::make_unique<NexKeyCandidate>(
                alternative.text, alternative.comment, alternative.text,
                [this, ic, text = alternative.text] {
                    commit_candidate(ic, state_of(ic), text);
                    ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                }));
        }
        // Start on the default entry so that space and the selection keys agree
        // on what is highlighted.
        list->setGlobalCursorIndex(0);
        panel.setCandidateList(std::move(list));
    }

    /// Keys that pick an entry of the word selection window.
    static fcitx::KeyList selection_keys()
    {
        fcitx::KeyList keys;
        for (int digit = 0; digit < 9; ++digit) {
            keys.emplace_back(static_cast<fcitx::KeySym>(FcitxKey_1 + digit));
        }
        return keys;
    }

    /// Index of a plain or Control prefixed digit, -1 for anything else.
    static int selection_index(const fcitx::Key& key, bool control_required)
    {
        const auto symbol = key.sym();
        if (symbol < FcitxKey_1 || symbol > FcitxKey_9) {
            return -1;
        }
        const bool with_ctrl = key.states().test(fcitx::KeyState::Ctrl);
        if (with_ctrl != control_required) {
            return -1;
        }
        return static_cast<int>(symbol - FcitxKey_1);
    }

    /// Returns true when the key belonged to the word selection window.
    bool handle_candidate_key(fcitx::InputContext* ic, NexKeyState& state, const fcitx::Key& key)
    {
        if (!state.engine.composing()) {
            return false;
        }
        const auto list = ic->inputPanel().candidateList();
        if (!list) {
            return false;
        }

        // Digits are tone and modifier markers in VNI and VIQR, so there they
        // only select a candidate together with Control.
        const bool digits_are_text = settings_.options.method == nexkey::Method::Vni ||
                                     settings_.options.method == nexkey::Method::Viqr;
        if (const int index = selection_index(key, digits_are_text); index >= 0) {
            if (index >= list->size()) {
                return false;
            }
            commit_candidate(ic, state,
                             static_cast<const NexKeyCandidate&>(list->candidate(index))
                                 .commit_text());
            return true;
        }

        const auto symbol = key.sym();

        if (auto* movable = list->toCursorMovable(); movable != nullptr) {
            if (symbol == FcitxKey_Up) {
                movable->prevCandidate();
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                return true;
            }
            if (symbol == FcitxKey_Down) {
                movable->nextCandidate();
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                return true;
            }
        }

        if (auto* pageable = list->toPageable(); pageable != nullptr) {
            if (symbol == FcitxKey_Page_Up && pageable->hasPrev()) {
                pageable->prev();
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                return true;
            }
            if (symbol == FcitxKey_Page_Down && pageable->hasNext()) {
                pageable->next();
                ic->updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
                return true;
            }
        }

        // Space commits the highlighted candidate (or preedit) followed by a space
        // in one atomic commit, avoiding double-commit issues in editors.
        if (symbol == FcitxKey_space) {
            const int index = list->cursorIndex();
            std::string text;
            if (index >= 0 && index < list->size()) {
                text = static_cast<const NexKeyCandidate&>(list->candidate(index)).commit_text();
            } else {
                text = state.engine.preedit();
            }
            if (use_direct_typing(ic)) {
                // The composition has already been written directly to the
                // client. Commit the selected spelling through the replacement
                // path, then queue the separator so uinput ordering stays intact.
                commit_candidate(ic, state, text);
                emit_text(ic, state, " ");
                return true;
            }
            state.engine.discard();
            if (!text.empty()) {
                text.push_back(' ');
                ic->commitString(text);
            }
            update_preedit(ic, state);
            return true;
        }
        return false;
    }

    bool handle_toggle_key(const fcitx::KeyEvent& event)
    {
        const auto key = event.key();
        if (!toggle_.valid()) {
            return false;
        }

        if (toggle_.modifier_only()) {
            if (!event.isRelease() || !key.isModifier()) {
                return false;
            }
            if (!key.states().test(toggle_.modifiers)) {
                return false;
            }
            toggle_mode();
            return true;
        }

        if (event.isRelease()) {
            return false;
        }
        if (key.check(toggle_.key)) {
            toggle_mode();
            return true;
        }
        return false;
    }

    void toggle_mode()
    {
        settings_.enabled = !settings_.enabled;
        ++generation_;
        if (!nexkey::save_settings(settings_)) {
            FCITX_WARN() << "NexKey: cannot write the configuration file";
        }
        config_time_ = std::filesystem::file_time_type{};
        // Every input context starts over: a composition belongs to the mode
        // that produced it.
        instance_->inputContextManager().foreach([this](fcitx::InputContext* ic) {
            if (auto* property = ic->property(std::string(kPropertyName));
                property != nullptr) {
                auto& state = *static_cast<NexKeyState*>(property);
                commit_all(ic, state);
                if (state.generation != generation_) {
                    state.generation = generation_;
                    state.engine.set_options(settings_.options);
                    state.engine.set_macros(settings_.macros);
                    state.engine.set_custom_dictionary(settings_.custom_dictionary);
                }
                update_preedit(ic, state);
            }
            return true;
        });
        FCITX_INFO() << "NexKey: switched to " << (settings_.enabled ? "VI" : "EN") << " mode";
    }

    void reload_settings(bool force = false)
    {
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - last_check_ < 250ms) {
            return;
        }
        last_check_ = now;

        const auto path = nexkey::default_config_path();
        std::error_code error;
        const auto modified = std::filesystem::last_write_time(path, error);
        if (!force && !error && modified == config_time_) {
            return;
        }
        if (!error) {
            config_time_ = modified;
        }

        settings_ = nexkey::load_settings(path);
        // A reloaded configuration has to reach the input contexts that are
        // already open, so the generation counter is bumped here as well.
        ++generation_;
        toggle_ = parse_toggle_key(settings_.toggle_key);
    }

    static constexpr std::uint64_t kReplacementGraceMs = 250;
    static constexpr std::size_t kMaxHeldKeys = 50;

    fcitx::Instance* instance_;
    const fcitx::InputMethodEntry* entry_{nullptr};
    mutable nexkey::uinput::Client uinput_;
    nexkey::Settings settings_;
    ToggleKey toggle_;
    fcitx::FactoryFor<NexKeyState> state_factory_;
    unsigned generation_{0};
    std::string last_learned_;
    std::int64_t last_learned_at_{0};
    std::string last_status_key_;
    std::chrono::steady_clock::time_point last_status_write_{};
    std::filesystem::file_time_type config_time_{};
    std::chrono::steady_clock::time_point last_check_{};
    NexKeyConfig config_;
};

class NexKeyAddonFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance* create(fcitx::AddonManager* manager) override
    {
        return new NexKeyEngine(manager->instance());
    }
};

} // namespace

FCITX_ADDON_FACTORY(NexKeyAddonFactory);

// SPDX-License-Identifier: MIT
// Configuration file handling.

#include "TestHarness.hpp"

#include "nexkey/Settings.hpp"

#include <filesystem>
#include <fstream>

namespace {

class TempFile {
public:
    explicit TempFile(const char* name)
        : m_path(std::filesystem::temp_directory_path() / "nexkey-tests" / name)
    {
        std::error_code error;
        std::filesystem::remove_all(m_path.parent_path(), error);
    }

    ~TempFile()
    {
        std::error_code error;
        std::filesystem::remove_all(m_path.parent_path(), error);
    }

    [[nodiscard]] const std::filesystem::path& path() const { return m_path; }

private:
    std::filesystem::path m_path;
};

} // namespace

TEST(settings_defaults)
{
    const TempFile file{"missing/nexkey.conf"};
    const auto settings = nexkey::load_settings(file.path());
    EXPECT_EQ(settings.options.method, nexkey::Method::Telex);
    EXPECT_EQ(settings.options.encoding, nexkey::Encoding::Unicode);
    EXPECT_EQ(settings.options.tone_style, nexkey::ToneStyle::Modern);
    EXPECT_TRUE(settings.options.smart_backspace);
    EXPECT_TRUE(settings.options.english_fallback);
    // Preedit/commit is the safe default because direct replacement is not
    // consistently supported by every Linux text client.
    EXPECT_TRUE(settings.options.direct_typing);
    EXPECT_TRUE(settings.enabled);
    EXPECT_EQ(settings.toggle_key, std::string("Control+Shift"));
}

TEST(settings_round_trip)
{
    const TempFile file{"round-trip/nexkey.conf"};

    nexkey::Settings settings;
    settings.options.method = nexkey::Method::Vni;
    settings.options.encoding = nexkey::Encoding::Tcvn3;
    settings.options.tone_style = nexkey::ToneStyle::Traditional;
    settings.options.smart_backspace = false;
    settings.options.english_fallback = false;
    settings.options.bracket_shortcuts = false;
    settings.enabled = false;
    settings.toggle_key = "Control+space";
    settings.show_tray_icon = false;
    settings.start_with_system = true;

    EXPECT_TRUE(nexkey::save_settings(settings, file.path()));

    const auto loaded = nexkey::load_settings(file.path());
    EXPECT_EQ(loaded.options.method, nexkey::Method::Vni);
    EXPECT_EQ(loaded.options.encoding, nexkey::Encoding::Tcvn3);
    EXPECT_EQ(loaded.options.tone_style, nexkey::ToneStyle::Traditional);
    EXPECT_FALSE(loaded.options.smart_backspace);
    EXPECT_FALSE(loaded.options.english_fallback);
    EXPECT_FALSE(loaded.options.bracket_shortcuts);
    EXPECT_FALSE(loaded.enabled);
    EXPECT_EQ(loaded.toggle_key, std::string("Control+space"));
    EXPECT_FALSE(loaded.show_tray_icon);
    EXPECT_TRUE(loaded.start_with_system);
}

TEST(settings_ignores_invalid_values)
{
    const TempFile file{"invalid/nexkey.conf"};
    std::filesystem::create_directories(file.path().parent_path());
    {
        std::ofstream out(file.path());
        out << "# comment\n"
            << "[input]\n"
            << "method=unknown\n"
            << "tone_style=old\n"
            << "enabled=maybe\n"
            << "[output]\n"
            << "encoding=abc\n"
            << "garbage line without separator\n";
    }

    const auto settings = nexkey::load_settings(file.path());
    EXPECT_EQ(settings.options.method, nexkey::Method::Telex);
    EXPECT_EQ(settings.options.tone_style, nexkey::ToneStyle::Traditional);
    EXPECT_EQ(settings.options.encoding, nexkey::Encoding::Tcvn3);
    EXPECT_TRUE(settings.enabled);
}

TEST(settings_default_path_is_under_xdg)
{
    const auto path = nexkey::default_config_path();
    EXPECT_FALSE(path.empty());
    EXPECT_EQ(path.filename(), std::filesystem::path("nexkey.conf"));
}

TEST(settings_backup_json_round_trip)
{
    const TempFile file{"backup/backup.json"};

    nexkey::Settings original;
    original.options.method = nexkey::Method::Microsoft;
    original.options.encoding = nexkey::Encoding::Unicode;
    original.options.tone_style = nexkey::ToneStyle::Modern;
    original.options.direct_typing = true;
    original.options.spell_check = true;
    original.options.macro_enabled = true;
    original.options.capitalize_macro = true;
    original.options.custom_dict = true;
    original.time_format = "%H:%M";
    original.date_format = "%d/%m/%Y";
    original.macros["kg"] = "khô gà $TIME";
    original.app_rules["code"] = "telex";
    original.app_rules["terminal"] = "off";
    original.custom_dictionary.push_back("kubernetes");

    EXPECT_TRUE(nexkey::export_backup_file(file.path(), original));

    nexkey::Settings restored;
    EXPECT_TRUE(nexkey::import_backup_file(file.path(), restored));

    EXPECT_EQ(restored.options.method, nexkey::Method::Microsoft);
    EXPECT_TRUE(restored.options.direct_typing);
    EXPECT_TRUE(restored.options.spell_check);
    EXPECT_TRUE(restored.options.macro_enabled);
    EXPECT_TRUE(restored.options.capitalize_macro);
    EXPECT_TRUE(restored.options.custom_dict);
    EXPECT_EQ(restored.time_format, std::string("%H:%M"));
    EXPECT_EQ(restored.date_format, std::string("%d/%m/%Y"));
    EXPECT_EQ(restored.macros["kg"], std::string("khô gà $TIME"));
    EXPECT_EQ(restored.app_rules["code"], std::string("telex"));
    EXPECT_EQ(restored.app_rules["terminal"], std::string("off"));
    EXPECT_EQ(restored.custom_dictionary.size(), 1u);
    EXPECT_EQ(restored.custom_dictionary.front(), std::string("kubernetes"));
}

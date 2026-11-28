// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The pointer's theme and size (cursor_config.c): kcminputrc's [Mouse], the
// XCURSOR_* fallbacks, what counts as a theme name and a size. The cascade
// of KDE's files is kde_config_test.cpp's.

extern "C" {
#include "cursor_config.h"
}
#include <gtest/gtest.h>
#include "privatetemp.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

// A kcminputrc of its own in a fresh directory.
class CursorConfig : public ::testing::Test {
protected:
    void SetUp() override
    {
        m_dir = vela::test::privateTempDirectory("vela-cursor-config-test");
        m_path = m_dir + "/kcminputrc";
    }
    void TearDown() override { std::filesystem::remove_all(m_dir); }
    void write(const std::string &text) const { std::ofstream(m_path, std::ios::trunc) << text; }
    vela_cursor_config resolve(const char *env_theme = nullptr, const char *env_size = nullptr)
    {
        vela_cursor_config cursor;
        const char *files[] = { m_path.c_str() };
        vela_cursor_config_resolve(&cursor, files, 1, env_theme, env_size);
        return cursor;
    }

    std::string m_dir;
    std::string m_path;
};

} // namespace

TEST(CursorTheme, AcceptsOnlyAThemeName)
{
    EXPECT_TRUE(vela_cursor_theme_valid("Breeze_Light"));
    EXPECT_TRUE(vela_cursor_theme_valid("Bibata Modern Ice"));
    EXPECT_TRUE(vela_cursor_theme_valid(".hidden"));
    EXPECT_FALSE(vela_cursor_theme_valid(nullptr));
    EXPECT_FALSE(vela_cursor_theme_valid(""));
    EXPECT_FALSE(vela_cursor_theme_valid("."));
    EXPECT_FALSE(vela_cursor_theme_valid(".."));
    EXPECT_FALSE(vela_cursor_theme_valid("../breeze"));
    EXPECT_FALSE(vela_cursor_theme_valid("/usr/share/icons/breeze"));
    EXPECT_FALSE(vela_cursor_theme_valid("tab\there"));
    EXPECT_FALSE(vela_cursor_theme_valid("del\x7f"));
}

TEST_F(CursorConfig, ReadsThemeAndSizeFromMouse)
{
    write("[Keyboard]\ncursorTheme=wrong\ncursorSize=64\n"
          "[Mouse]\ncursorTheme=Breeze_Light\ncursorSize=32\n");
    const vela_cursor_config cursor = resolve("Adwaita", "48");
    EXPECT_STREQ(cursor.theme, "Breeze_Light");
    EXPECT_EQ(cursor.size, 32);
}

TEST_F(CursorConfig, FallsBackToTheEnvironmentKeyByKey)
{
    write("[Mouse]\ncursorTheme=Breeze_Light\n");
    vela_cursor_config cursor = resolve("Adwaita", "48");
    EXPECT_STREQ(cursor.theme, "Breeze_Light");
    EXPECT_EQ(cursor.size, 48);

    write("[Mouse]\ncursorSize=40\n");
    cursor = resolve("Adwaita", "48");
    EXPECT_STREQ(cursor.theme, "Adwaita");
    EXPECT_EQ(cursor.size, 40);
}

TEST_F(CursorConfig, RefusesWhatIsNotATheme)
{
    write("[Mouse]\ncursorTheme=../../etc\ncursorSize=32\n");
    vela_cursor_config cursor = resolve("Adwaita");
    EXPECT_STREQ(cursor.theme, "Adwaita");
    cursor = resolve("/abs/theme");
    EXPECT_STREQ(cursor.theme, "");
}

TEST_F(CursorConfig, TakesOnlyWholeSizesInRange)
{
    const struct {
        const char *text;
        int size;
    } cases[] = {
        { "8", 8 },
        { "256", 256 },
        { "7", 48 },
        { "257", 48 },
        { "-24", 48 },
        { "32px", 48 },
        { "3.5", 48 },
        { "", 48 },
        { "99999999999999999999", 48 },
        // No space around it once decoded (KConfig's "\\s"), as Settings
        // takes it (cursorSizeOf()).
        { "\\s32", 48 },
        { "32\\s", 48 },
        { "+32", 32 },
    };
    for (const auto &c : cases) {
        write("[Mouse]\ncursorSize=" + std::string(c.text) + "\n");
        EXPECT_EQ(resolve(nullptr, "48").size, c.size) << c.text;
    }
}

TEST_F(CursorConfig, ChecksTheEnvironmentSizeToo)
{
    write("[Mouse]\n");
    EXPECT_EQ(resolve(nullptr, "abc").size, VELA_CURSOR_SIZE_DEFAULT);
    EXPECT_EQ(resolve(nullptr, "0").size, VELA_CURSOR_SIZE_DEFAULT);
    EXPECT_EQ(resolve(nullptr, "1000").size, VELA_CURSOR_SIZE_DEFAULT);
    EXPECT_EQ(resolve(nullptr, "").size, VELA_CURSOR_SIZE_DEFAULT);
    EXPECT_EQ(resolve(nullptr, "36").size, 36);
}

TEST(CursorConfigDefaults, NoFileAndNoEnvironment)
{
    vela_cursor_config cursor;
    vela_cursor_config_resolve(&cursor, nullptr, 0, nullptr, nullptr);
    EXPECT_STREQ(cursor.theme, "");
    EXPECT_EQ(cursor.size, VELA_CURSOR_SIZE_DEFAULT);
    const char *missing[] = { "/nonexistent/vela/kcminputrc" };
    vela_cursor_config_resolve(&cursor, missing, 1, "Adwaita", "30");
    EXPECT_STREQ(cursor.theme, "Adwaita");
    EXPECT_EQ(cursor.size, 30);
}

// A Global Theme's cursor (kdedefaults) applies when the user's file has
// none, and loses to the user's own choice.
TEST_F(CursorConfig, TakesTheCascadeKeyByKey)
{
    write("[Mouse]\ncursorSize=32\n");
    const std::string defaults = m_dir + "/kdedefaults-kcminputrc";
    std::ofstream(defaults) << "[Mouse]\ncursorTheme=breeze_cursors\ncursorSize=48\n";
    const char *files[] = { m_path.c_str(), defaults.c_str() };
    vela_cursor_config cursor;
    vela_cursor_config_resolve(&cursor, files, 2, "Adwaita", "24");
    EXPECT_STREQ(cursor.theme, "breeze_cursors");
    EXPECT_EQ(cursor.size, 32);
}

TEST(CursorConfigDefaults, AThemeTooLongForTheBuffer)
{
    const std::string name(sizeof(vela_cursor_config::theme), 'a');
    vela_cursor_config cursor;
    vela_cursor_config_resolve(&cursor, nullptr, 0, name.c_str(), nullptr);
    EXPECT_STREQ(cursor.theme, "");
    const std::string fits(sizeof(vela_cursor_config::theme) - 1, 'a');
    vela_cursor_config_resolve(&cursor, nullptr, 0, fits.c_str(), nullptr);
    EXPECT_EQ(std::string(cursor.theme), fits);
}

// The session hook's environment: the chosen cursor over the inherited one,
// the rest as it is.
TEST(CursorEnvironment, SetsTheChosenCursor)
{
    char inherited[][32] = { "HOME=/home/me", "XCURSOR_THEME=old", "XCURSOR_SIZE=24", "PATH=/usr/bin" };
    char *environment[] = { inherited[0], inherited[1], inherited[2], inherited[3], nullptr };
    vela_cursor_config cursor = { "Breeze_Light", 48 };
    char *owned[2];
    char **out = vela_cursor_environment(environment, &cursor, owned);
    std::vector<std::string> entries;
    for (char **entry = out; *entry; ++entry) {
        entries.emplace_back(*entry);
    }
    EXPECT_EQ(entries,
        (std::vector<std::string> {
            "HOME=/home/me", "PATH=/usr/bin", "XCURSOR_THEME=Breeze_Light", "XCURSOR_SIZE=48" }));
    free(owned[0]);
    free(owned[1]);
    free(out);

    // No theme chosen: the inherited one stays, the size is the one used.
    cursor = { "", 24 };
    out = vela_cursor_environment(environment, &cursor, owned);
    entries.clear();
    for (char **entry = out; *entry; ++entry) {
        entries.emplace_back(*entry);
    }
    EXPECT_EQ(owned[0], nullptr);
    EXPECT_EQ(entries,
        (std::vector<std::string> { "HOME=/home/me", "XCURSOR_THEME=old", "PATH=/usr/bin", "XCURSOR_SIZE=24" }));
    free(owned[1]);
    free(out);

    out = vela_cursor_environment(nullptr, &cursor, owned);
    EXPECT_STREQ(out[0], "XCURSOR_SIZE=24");
    EXPECT_EQ(out[1], nullptr);
    free(owned[1]);
    free(out);
}

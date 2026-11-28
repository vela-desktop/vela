// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The pointer's theme and size (cursor_config.c): kcminputrc's [Mouse], the
// XCURSOR_* fallbacks, what counts as a theme name and a size.

extern "C" {
#include "cursor_config.h"
}
#include <gtest/gtest.h>
#include "privatetemp.h"

#include <filesystem>
#include <fstream>
#include <string>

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
        vela_cursor_config_resolve(&cursor, m_path.c_str(), env_theme, env_size);
        return cursor;
    }

    std::string m_dir;
    std::string m_path;
};

} // namespace

TEST(CursorConfigPath, PrefersAnAbsoluteXdgConfigHome)
{
    char out[64];
    ASSERT_TRUE(vela_cursor_config_path(out, sizeof(out), "/cfg", "/home/me"));
    EXPECT_STREQ(out, "/cfg/kcminputrc");
    ASSERT_TRUE(vela_cursor_config_path(out, sizeof(out), nullptr, "/home/me"));
    EXPECT_STREQ(out, "/home/me/.config/kcminputrc");
    ASSERT_TRUE(vela_cursor_config_path(out, sizeof(out), "", "/home/me"));
    EXPECT_STREQ(out, "/home/me/.config/kcminputrc");
}

TEST(CursorConfigPath, IgnoresRelativeBases)
{
    char out[64] = "unchanged";
    ASSERT_TRUE(vela_cursor_config_path(out, sizeof(out), "cfg", "/home/me"));
    EXPECT_STREQ(out, "/home/me/.config/kcminputrc");
    EXPECT_FALSE(vela_cursor_config_path(out, sizeof(out), "cfg", "home"));
    EXPECT_STREQ(out, "");
    EXPECT_FALSE(vela_cursor_config_path(out, sizeof(out), nullptr, nullptr));
}

TEST(CursorConfigPath, RefusesAPathThatDoesNotFit)
{
    char out[16];
    EXPECT_FALSE(vela_cursor_config_path(out, sizeof(out), "/a/long/config/home", nullptr));
    EXPECT_STREQ(out, "");
    // Exactly the room it needs, the terminator included.
    char exact[sizeof("/c/kcminputrc")];
    EXPECT_TRUE(vela_cursor_config_path(exact, sizeof(exact), "/c", nullptr));
    EXPECT_STREQ(exact, "/c/kcminputrc");
    EXPECT_FALSE(vela_cursor_config_path(exact, sizeof(exact) - 1, "/c", nullptr));
    EXPECT_FALSE(vela_cursor_config_path(nullptr, 64, "/c", nullptr));
    EXPECT_FALSE(vela_cursor_config_path(exact, 0, "/c", nullptr));
}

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
    vela_cursor_config_resolve(&cursor, nullptr, nullptr, nullptr);
    EXPECT_STREQ(cursor.theme, "");
    EXPECT_EQ(cursor.size, VELA_CURSOR_SIZE_DEFAULT);
    vela_cursor_config_resolve(&cursor, "/nonexistent/vela/kcminputrc", "Adwaita", "30");
    EXPECT_STREQ(cursor.theme, "Adwaita");
    EXPECT_EQ(cursor.size, 30);
}

TEST(CursorConfigDefaults, AThemeTooLongForTheBuffer)
{
    const std::string name(sizeof(vela_cursor_config::theme), 'a');
    vela_cursor_config cursor;
    vela_cursor_config_resolve(&cursor, nullptr, name.c_str(), nullptr);
    EXPECT_STREQ(cursor.theme, "");
    const std::string fits(sizeof(vela_cursor_config::theme) - 1, 'a');
    vela_cursor_config_resolve(&cursor, nullptr, fits.c_str(), nullptr);
    EXPECT_EQ(std::string(cursor.theme), fits);
}

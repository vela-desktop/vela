// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// KDE's files as the compositor reads them (kde_config.c): the cascade's
// order, KConfig's syntax, immutable and deleted keys, escapes. The same
// rules as common/tests/kdeconfig_test.cpp's.

extern "C" {
#include "kde_config.h"
}
#include <gtest/gtest.h>
#include "privatetemp.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

class KdeConfig : public ::testing::Test {
protected:
    void SetUp() override { m_dir = vela::test::privateTempDirectory("vela-kde-config-test"); }
    void TearDown() override { std::filesystem::remove_all(m_dir); }

    // A file of the cascade, by its place: 0 is the most important.
    std::string file(int place, const std::string &text)
    {
        const std::string path = m_dir + "/" + std::to_string(place);
        std::ofstream(path, std::ios::trunc) << text;
        if (m_files.size() <= size_t(place)) {
            m_files.resize(place + 1);
        }
        m_files[place] = path;
        return path;
    }
    std::string read(const char *group, const char *key)
    {
        std::vector<const char *> files;
        for (const std::string &path : m_files) {
            files.push_back(path.empty() ? "/nonexistent" : path.c_str());
        }
        const char *keys[] = { key };
        char values[1][256];
        m_ok = vela_kde_read_files(files.data(), int(files.size()), group, keys, values, 1);
        return values[0];
    }

    std::string m_dir;
    std::vector<std::string> m_files;
    bool m_ok = false;
};

std::vector<std::string> filesOf(const char *config_home, const char *home, const char *dirs)
{
    char **files = nullptr;
    const int count = vela_kde_config_files(&files, "kdeglobals", config_home, home, dirs);
    std::vector<std::string> out(files, files + count);
    vela_kde_files_free(files, count);
    return out;
}

} // namespace

TEST(KdeConfigFiles, UserThenGlobalThemeThenSystem)
{
    EXPECT_EQ(filesOf("/cfg", "/home/me", "/etc/xdg:/opt/xdg"),
        (std::vector<std::string> {
            "/cfg/kdeglobals", "/cfg/kdedefaults/kdeglobals", "/etc/xdg/kdeglobals", "/opt/xdg/kdeglobals" }));
    EXPECT_EQ(filesOf(nullptr, "/home/me", nullptr),
        (std::vector<std::string> {
            "/home/me/.config/kdeglobals", "/home/me/.config/kdedefaults/kdeglobals", "/etc/xdg/kdeglobals" }));
}

TEST(KdeConfigFiles, RelativeBasesAndRepeatsDontCount)
{
    // Plasma's session puts kdedefaults in XDG_CONFIG_DIRS: read once, where
    // it counts most.
    EXPECT_EQ(filesOf("cfg", "/home/me", "relative::/cfg/kdedefaults:/etc/xdg"),
        (std::vector<std::string> { "/home/me/.config/kdeglobals", "/home/me/.config/kdedefaults/kdeglobals",
            "/cfg/kdedefaults/kdeglobals", "/etc/xdg/kdeglobals" }));
    EXPECT_EQ(filesOf("/c", nullptr, "/c/kdedefaults"),
        (std::vector<std::string> { "/c/kdeglobals", "/c/kdedefaults/kdeglobals" }));
    EXPECT_EQ(filesOf(nullptr, "home", ":"), (std::vector<std::string> { "/etc/xdg/kdeglobals" }));
    // Two spellings of one directory are one, where it counts most: a lower
    // alias can't lock what the higher one sets.
    EXPECT_EQ(filesOf("/cfg/", nullptr, "/etc//xdg/:/cfg//kdedefaults:/etc/./xdg:/opt/a/../b"),
        (std::vector<std::string> {
            "/cfg/kdeglobals", "/cfg/kdedefaults/kdeglobals", "/etc/xdg/kdeglobals", "/opt/b/kdeglobals" }));
}

TEST(KdeConfigSession, PutsTheGlobalThemesDefaultsFirst)
{
    const auto dirs = [](const char *config_home, const char *home, const char *current) {
        char *value = vela_kde_session_config_dirs(config_home, home, current);
        const std::string out = value ? value : "(unchanged)";
        free(value);
        return out;
    };
    EXPECT_EQ(dirs("/cfg", "/home/me", nullptr), "/cfg/kdedefaults:/etc/xdg");
    EXPECT_EQ(dirs(nullptr, "/home/me", ""), "/home/me/.config/kdedefaults:/etc/xdg");
    EXPECT_EQ(dirs("/cfg", nullptr, "/etc/xdg:/opt/xdg"), "/cfg/kdedefaults:/etc/xdg:/opt/xdg");
    // Already first (a restarted compositor, Plasma's session): as it is.
    EXPECT_EQ(dirs("/cfg", nullptr, "/cfg/kdedefaults:/etc/xdg"), "(unchanged)");
    EXPECT_EQ(dirs("/cfg", nullptr, "/cfg//kdedefaults/:/etc/xdg"), "(unchanged)");
    // Lower: moved first, once.
    EXPECT_EQ(dirs("/cfg", nullptr, "/etc/xdg:/cfg/kdedefaults"), "/cfg/kdedefaults:/etc/xdg");
    EXPECT_EQ(dirs("/cfg", nullptr, "/etc/xdg:/cfg//kdedefaults:/opt"), "/cfg/kdedefaults:/etc/xdg:/opt");
    EXPECT_EQ(dirs("/cfg", nullptr, "/cfg/kdedefaults2"), "/cfg/kdedefaults:/cfg/kdedefaults2");
    // No other absolute directory: the readers' /etc/xdg stays.
    EXPECT_EQ(dirs("/cfg", nullptr, "relative"), "/cfg/kdedefaults:/etc/xdg");
    EXPECT_EQ(dirs("/cfg", nullptr, "/cfg/kdedefaults"), "/cfg/kdedefaults:/etc/xdg");
    EXPECT_EQ(dirs("cfg", "home", nullptr), "(unchanged)");
}

TEST_F(KdeConfig, TheMoreImportantFileWinsKeyByKey)
{
    file(0, "[Icons]\nTheme=Papirus\n");
    file(1, "[Icons]\nTheme=breeze\n[General]\nfont=Noto Sans,10\n");
    file(2, "[General]\nfont=DejaVu Sans,9\n");
    EXPECT_EQ(read("Icons", "Theme"), "Papirus");
    EXPECT_EQ(read("General", "font"), "Noto Sans,10");
    EXPECT_TRUE(m_ok);
    EXPECT_EQ(read("General", "missing"), "");
}

TEST_F(KdeConfig, ReadsKConfigSyntax)
{
    file(0,
        "# comment\n"
        "  [Icons]  \n"
        "  Theme = breeze \n"
        "Theme[it]=italiano\n"
        "[Icons][Sub]\n"
        "Theme=subgroup\n"
        "[Other]\n"
        "Theme=other\n"
        "[Icons]\n"
        "Name=\\sspaced\\s\\tand\\\\\\xc3\\xa9\\q\n");
    EXPECT_EQ(read("Icons", "Theme"), "breeze");
    EXPECT_EQ(read("Icons", "Name"), " spaced \tand\\\xc3\xa9\\q");
}

TEST_F(KdeConfig, TheLastLineOfAKeyWins)
{
    file(0, "[Mouse]\ncursorTheme=first\n[Keyboard]\n[Mouse]\ncursorTheme=second\n");
    EXPECT_EQ(read("Mouse", "cursorTheme"), "second");
}

TEST_F(KdeConfig, LongSuffixesPreserveFlagsAndStillRejectLocales)
{
    // Include both sides of the old 15-character flag limit.
    for (int length : { 14, 15, 256 }) {
        file(0, "[Icons]\nTheme[$" + std::string(length, 'x') + "][$i]=first\nTheme=later\n");
        EXPECT_EQ(read("Icons", "Theme"), "first") << length;
    }
    const std::string prefix(256, 'x');
    file(0, "[Icons][$" + prefix + "i]\nTheme=locked\nTheme=later\n");
    EXPECT_EQ(read("Icons", "Theme"), "locked");
    file(0, "[Icons]\nTheme=original\nTheme[$" + prefix + "][$d]\n");
    EXPECT_EQ(read("Icons", "Theme"), "");
    file(0, "[Icons]\nTheme=original\nTheme[$i][$" + prefix + "][it]=localized\n");
    EXPECT_EQ(read("Icons", "Theme"), "original");
}

// Each spelling on its own: KConfig writes "key[$d]", with no '='.
TEST_F(KdeConfig, ADeletedKeyHidesTheOnesBelow)
{
    for (const char *deleted : { "Theme[$d]", "Theme[$d]=" }) {
        file(0, std::string("[Icons]\n") + deleted + "\n");
        file(1, "[Icons]\nTheme=breeze\n");
        EXPECT_EQ(read("Icons", "Theme"), "") << deleted;
        EXPECT_TRUE(m_ok);
    }
    // Any other line without '=' is no entry.
    file(0, "[Icons]\nTheme\nTheme[$i]\n");
    EXPECT_EQ(read("Icons", "Theme"), "breeze");
}

// An immutable entry keeps its value over the same key later in the file,
// the group's too; an unlocked key's last line still wins.
TEST_F(KdeConfig, TheFirstImmutableEntryStays)
{
    file(0, "");
    file(1, "[Icons]\nTheme[$i]=locked\nTheme=later\nOther=first\nOther=last\n");
    EXPECT_EQ(read("Icons", "Theme"), "locked");
    EXPECT_EQ(read("Icons", "Other"), "last");
    file(1, "[Icons][$i]\nTheme=locked\n[Icons]\nTheme=later\n");
    EXPECT_EQ(read("Icons", "Theme"), "locked");
    file(0, "[Icons]\nTheme=user\n");
    EXPECT_EQ(read("Icons", "Theme"), "locked");
}

// Decoded whole, then measured: 64 "\x41" fit as 64 'A', and a value too
// long once decoded is none rather than a part of it.
TEST_F(KdeConfig, AValueIsDecodedBeforeItIsMeasured)
{
    std::string escaped;
    for (int i = 0; i < 64; ++i) {
        escaped += "\\x41";
    }
    file(0, "[Mouse]\ncursorTheme=" + escaped + "\n");
    EXPECT_EQ(read("Mouse", "cursorTheme"), std::string(64, 'A'));
    file(0, "[Mouse]\ncursorTheme=" + std::string(300, 'B') + "\n");
    file(1, "[Mouse]\ncursorTheme=below\n");
    EXPECT_EQ(read("Mouse", "cursorTheme"), "");
}

TEST_F(KdeConfig, ImmutableBelowCantBeOverridden)
{
    // A key.
    file(0, "[Icons]\nTheme=user\nOther=user\n");
    file(1, "[Icons]\nTheme[$i]=admin\nOther=admin\n");
    EXPECT_EQ(read("Icons", "Theme"), "admin");
    EXPECT_EQ(read("Icons", "Other"), "user");
    // A group.
    file(1, "[Icons][$i]\nTheme=admin\n");
    EXPECT_EQ(read("Icons", "Theme"), "admin");
    EXPECT_EQ(read("Icons", "Other"), "");
    // The whole file.
    file(1, "[$i]\n[General]\nfont=admin\n");
    EXPECT_EQ(read("Icons", "Theme"), "");
    EXPECT_EQ(read("General", "font"), "admin");
    // Immutable in the user's own file: nothing above it to stop.
    file(1, "");
    file(0, "[Icons][$i]\nTheme=user\n");
    EXPECT_EQ(read("Icons", "Theme"), "user");
}

TEST_F(KdeConfig, MissingAndUnreadableFilesAreSkipped)
{
    file(1, "[Icons]\nTheme=breeze\n");
    m_files[0] = "";
    EXPECT_EQ(read("Icons", "Theme"), "breeze");
    EXPECT_TRUE(m_ok);
    // A directory where the file should be: skipped as well.
    m_files[0] = m_dir;
    EXPECT_EQ(read("Icons", "Theme"), "breeze");
}

TEST(KdeConfigUnescape, KeepsWhatIsNotAnEscape)
{
    char text[] = "a\\xzz\\x4\\x41\\";
    vela_kde_unescape(text);
    EXPECT_STREQ(text, "a\\xzz\\x4A\\");
}

// KDE's platform plugin wherever a distribution puts Qt's plugins, or
// QT_PLUGIN_PATH names.
TEST_F(KdeConfig, FindsThePlatformPlugin)
{
    const std::string lib64 = m_dir + "/usr/lib64/qt6/plugins";
    const std::string custom = m_dir + "/custom";
    const char *dirs[] = { "/nonexistent/qt6/plugins", lib64.c_str(), nullptr };
    EXPECT_FALSE(vela_kde_platform_theme_in(nullptr, dirs));
    std::filesystem::create_directories(lib64 + "/platformthemes");
    std::ofstream(lib64 + "/platformthemes/KDEPlasmaPlatformTheme6.so") << "";
    EXPECT_TRUE(vela_kde_platform_theme_in(nullptr, dirs));
    const char *none[] = { nullptr };
    EXPECT_FALSE(vela_kde_platform_theme_in(("::" + custom).c_str(), none));
    std::filesystem::create_directories(custom + "/platformthemes");
    std::ofstream(custom + "/platformthemes/KDEPlasmaPlatformTheme6.so") << "";
    EXPECT_TRUE(vela_kde_platform_theme_in(("/elsewhere:" + custom).c_str(), none));
}

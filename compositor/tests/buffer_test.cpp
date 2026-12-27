// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Growing text (buffer.c), used to build the messages to the shell and the
// state JSON, and the session's desktop names (util.c).

extern "C" {
#include "buffer.h"
#include "util.h"
}

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace {

std::string text(const vela_buffer& buffer)
{
    return vela_buffer_text(&buffer);
}

TEST(Buffer, StartsEmptyAndGrows)
{
    vela_buffer buffer = {};
    EXPECT_EQ(text(buffer), "");
    vela_buffer_append(&buffer, "switcher-");
    vela_buffer_appendf(&buffer, "%s %d", "show", 2);
    EXPECT_EQ(text(buffer), "switcher-show 2");
    EXPECT_EQ(buffer.length, 15u);
    // Much more than the initial capacity.
    std::string expected = text(buffer);
    for (int i = 0; i < 1000; ++i) {
        vela_buffer_appendf(&buffer, " %d", i);
        expected += " " + std::to_string(i);
    }
    EXPECT_EQ(text(buffer), expected);
    vela_buffer_finish(&buffer);
    EXPECT_EQ(buffer.data, nullptr);
    EXPECT_EQ(buffer.length, 0u);
}

TEST(Buffer, GrowsThroughTheSizeCore)
{
    // vela_grow's size_t form: 8 bytes at first, then doubling, tail zeroed.
    vela_buffer buffer = {};
    vela_buffer_append(&buffer, "1234567");
    EXPECT_EQ(buffer.capacity, 8u);
    vela_buffer_append(&buffer, "8");
    EXPECT_EQ(buffer.capacity, 16u);
    for (size_t i = buffer.length + 1; i < buffer.capacity; ++i) {
        EXPECT_EQ(buffer.data[i], '\0');
    }
    vela_buffer_append(&buffer, std::string(40, 'x').c_str());
    EXPECT_EQ(buffer.capacity, 64u);
    EXPECT_EQ(text(buffer), "12345678" + std::string(40, 'x'));
    vela_buffer_finish(&buffer);
}

TEST(BufferDeathTest, LengthOverflowAborts)
{
    vela_buffer buffer = {};
    vela_buffer_append(&buffer, "x");
    size_t length = buffer.length;
    // A length that the next append would wrap: the addition is checked.
    buffer.length = SIZE_MAX - 1;
    EXPECT_DEATH(vela_buffer_append(&buffer, "ab"), "vela: size overflow \\(18446744073709551614 \\+ 2\\) at .*buffer\\.c:");
    buffer.length = length;
    vela_buffer_finish(&buffer);
}

TEST(Buffer, JsonStringsAreEscaped)
{
    vela_buffer buffer = {};
    vela_buffer_append_json(&buffer, "Desktop \"1\"\\ok\n\r\t\b\fend\x01");
    EXPECT_EQ(text(buffer), "\"Desktop \\\"1\\\"\\\\ok\\n\\r\\t\\b\\fend\\u0001\"");
    vela_buffer_finish(&buffer);
    vela_buffer_append_json(&buffer, nullptr);
    vela_buffer_append_json(&buffer, "è");
    EXPECT_EQ(text(buffer), "\"\"\"è\"");
    vela_buffer_finish(&buffer);
}

TEST(Buffer, JsonReplacesInvalidUtf8)
{
    vela_buffer buffer = {};
    // Lone invalid byte (0xFF), Latin-1 'é' (0xE9), overlong 2-byte (0xC0 0xAF),
    // and UTF-16 surrogate (0xED 0xA0 0x80) must become U+FFFD so JSON stays valid.
    vela_buffer_append_json(&buffer,
        "a\xff"
        "b\xe9"
        "c\xc0\xaf"
        "d\xed\xa0\x80"
        "e");
    EXPECT_EQ(text(buffer),
        "\"a\xef\xbf\xbd"
        "b\xef\xbf\xbd"
        "c\xef\xbf\xbd\xef\xbf\xbd"
        "d\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd"
        "e\"");
    vela_buffer_finish(&buffer);
    // Valid 4-byte emoji (U+1F600) is preserved verbatim.
    vela_buffer_append_json(&buffer, "\xf0\x9f\x98\x80");
    EXPECT_EQ(text(buffer), "\"\xf0\x9f\x98\x80\"");
    vela_buffer_finish(&buffer);
}

TEST(Buffer, Utf8Boundaries)
{
    const unsigned char last[] = { 0xf4, 0x8f, 0xbf, 0xbf };
    for (size_t n = 0; n < sizeof(last); ++n) EXPECT_EQ(vela_utf8_char_length(last, n), 0u);
    EXPECT_EQ(vela_utf8_char_length(last, sizeof(last)), 4u);
    const unsigned char invalid[] = { 0xf4, 0x90, 0x80, 0x80 };
    EXPECT_EQ(vela_utf8_char_length(invalid, sizeof(invalid)), 0u);
}

TEST(Strings, SplitPreservesOrderAndOptionalDuplicates)
{
    vela_strings list = {};
    vela_strings_split(&list, ":a::b:a:", ':', false);
    vela_strings_split(&list, "b,c,c", ',', true);
    ASSERT_EQ(list.count, 4);
    EXPECT_STREQ(list.items[0], "a");
    EXPECT_STREQ(list.items[1], "b");
    EXPECT_STREQ(list.items[2], "a");
    EXPECT_STREQ(list.items[3], "c");
    vela_strings_free(&list);
}

TEST(EnvOne, MatchesExactOne)
{
    setenv("VELA_TEST_ENV_ONE", "1", 1);
    EXPECT_TRUE(vela_env_one("VELA_TEST_ENV_ONE"));
    setenv("VELA_TEST_ENV_ONE", "10", 1);
    EXPECT_FALSE(vela_env_one("VELA_TEST_ENV_ONE"));
    unsetenv("VELA_TEST_ENV_ONE");
    EXPECT_FALSE(vela_env_one("VELA_TEST_ENV_ONE"));
}

TEST(DesktopNames, SeparatedByColons)
{
    char out[64];
    ASSERT_TRUE(vela_desktop_names("Vela;KDE;", out, sizeof(out)));
    EXPECT_STREQ(out, "Vela:KDE");
    ASSERT_TRUE(vela_desktop_names("Vela:KDE", out, sizeof(out)));
    EXPECT_STREQ(out, "Vela:KDE");
    ASSERT_TRUE(vela_desktop_names(";;KDE;;Vela", out, sizeof(out)));
    EXPECT_STREQ(out, "KDE:Vela");
    ASSERT_TRUE(vela_desktop_names("", out, sizeof(out)));
    EXPECT_STREQ(out, "");
    ASSERT_TRUE(vela_desktop_names(nullptr, out, sizeof(out)));
    EXPECT_STREQ(out, "");
    EXPECT_FALSE(vela_desktop_names("Vela;KDE", out, 5));
}

} // namespace

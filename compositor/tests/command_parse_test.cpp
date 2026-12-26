// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The command socket's dispatcher (compositor/src/command_parse.c): command.c
// classifies every line with vela_command_parse_line and acts on the result.

extern "C" {
#include "command_parse.h"
}

#include <gtest/gtest.h>
#include <cstring>

namespace {

vela_command_parsed parse(const char *line)
{
    vela_command_parsed parsed;
    const vela_command_kind kind = vela_command_parse_line(line, &parsed);
    EXPECT_EQ(kind, parsed.kind) << line;
    return parsed;
}

} // namespace

// Verbs that share a prefix: the longer one, a question or a connection line
// never reaches the shorter command.
TEST(CommandParse, SharedPrefixes)
{
    EXPECT_EQ(parse("brightness").kind, VELA_CMD_QUERY_BRIGHTNESS);
    EXPECT_EQ(parse("brightness-live on").kind, VELA_CMD_BRIGHTNESS_LIVE);
    EXPECT_TRUE(parse("brightness-live on").data.flag);
    EXPECT_FALSE(parse("brightness-live off").data.flag);
    EXPECT_EQ(parse("brightness-live maybe").kind, VELA_CMD_UNKNOWN);
    EXPECT_EQ(parse("brightness-probe DP-1").kind, VELA_CMD_BRIGHTNESS_PROBE);
    EXPECT_STREQ(parse("brightness-probe DP-1").data.text, "DP-1");
    EXPECT_EQ(parse("brightness DP-1 0.5").kind, VELA_CMD_BRIGHTNESS);
    EXPECT_EQ(parse("caffeine status").kind, VELA_CMD_QUERY_CAFFEINE_STATUS);
    EXPECT_EQ(parse("caffeine-set on").kind, VELA_CMD_CAFFEINE_SET);
    EXPECT_EQ(parse("caffeine on").kind, VELA_CMD_CAFFEINE);
    EXPECT_EQ(parse("workspaces").kind, VELA_CMD_QUERY_WORKSPACES);
    EXPECT_EQ(parse("workspace new").kind, VELA_CMD_WORKSPACE);
    EXPECT_EQ(parse("window-rects").kind, VELA_CMD_QUERY_WINDOW_RECTS);
    EXPECT_EQ(parse("window active close").kind, VELA_CMD_WINDOW);
    const vela_command_parsed end_task = parse("window top-1 end-task");
    EXPECT_EQ(end_task.kind, VELA_CMD_WINDOW);
    EXPECT_TRUE(end_task.valid);
    EXPECT_EQ(end_task.data.window.parsed_action.kind, VELA_WINDOW_ACTION_END_TASK);
    EXPECT_EQ(parse("watch lock").kind, VELA_CMD_WATCH);
    EXPECT_STREQ(parse("watch lock").data.text, "lock");
    EXPECT_EQ(parse("").kind, VELA_CMD_EMPTY);
    EXPECT_EQ(parse("logout now").kind, VELA_CMD_UNKNOWN);
}

TEST(CommandParse, AllowActivation)
{
    const vela_command_parsed parsed = parse("allow-activation 1234");
    EXPECT_EQ(parsed.kind, VELA_CMD_ALLOW_ACTIVATION);
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.pid, 1234);
    // Refused, but still answered: the shell waits for a line.
    for (const char *line : { "allow-activation 0", "allow-activation 1", "allow-activation -5", "allow-activation 12x",
             "allow-activation 99999999999", "allow-activation " }) {
        EXPECT_EQ(parse(line).kind, VELA_CMD_ALLOW_ACTIVATION) << line;
        EXPECT_FALSE(parse(line).valid) << line;
    }
    EXPECT_EQ(parse("allow-activation").kind, VELA_CMD_UNKNOWN);
}

TEST(CommandParse, TestOnlyCommands)
{
    EXPECT_TRUE(parse("test-power on").test_only);
    EXPECT_EQ(parse("test-power on").kind, VELA_CMD_TEST_POWER);
    EXPECT_TRUE(parse("test-power on").data.flag);
    // Refused like the others even though no command takes it bare.
    EXPECT_TRUE(parse("test-output").test_only);
    EXPECT_EQ(parse("test-output").kind, VELA_CMD_UNKNOWN);
    EXPECT_FALSE(parse("test-outputs x").test_only);
    EXPECT_FALSE(parse("theme dark dark").test_only);
}

TEST(CommandParse, Caffeine)
{
    vela_command_parsed parsed = parse("caffeine on 90");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.caffeine.action, VELA_CAFFEINE_ON_FOR);
    EXPECT_DOUBLE_EQ(parsed.data.caffeine.minutes, 90.0);
    EXPECT_EQ(parse("caffeine toggle").data.caffeine.action, VELA_CAFFEINE_TOGGLE);
    for (const char *line : { "caffeine on 0", "caffeine on 1441", "caffeine on nan", "caffeine on 5x",
             "caffeine maybe", "caffeine-set on -1" }) {
        parsed = parse(line);
        EXPECT_FALSE(parsed.valid) << line;
        // command.c still applies it: it logs and answers {"ok":false}.
        EXPECT_EQ(parsed.data.caffeine.action, VELA_CAFFEINE_INVALID) << line;
    }
}

TEST(CommandParse, Colors)
{
    vela_command_parsed parsed = parse("mica #ff8000 #000000");
    ASSERT_TRUE(parsed.valid);
    EXPECT_FLOAT_EQ(parsed.data.mica.active.r, 1.0f);
    EXPECT_FLOAT_EQ(parsed.data.mica.active.g, 128.0f / 255.0f);
    EXPECT_FLOAT_EQ(parsed.data.mica.active.b, 0.0f);
    EXPECT_FALSE(parse("mica #ff8000").valid);
    EXPECT_FALSE(parse("mica #ff800 #000000").valid);
    EXPECT_FALSE(parse("mica #gg8000 #000000").valid);

    parsed = parse("theme light dark #0078d4");
    ASSERT_TRUE(parsed.valid);
    EXPECT_TRUE(parsed.data.theme.shell_light);
    EXPECT_FALSE(parsed.data.theme.apps_light);
    EXPECT_TRUE(parsed.data.theme.has_accent);
    // An older shell sends no accent, a broken one a bad one: the modes apply.
    parsed = parse("theme dark light");
    ASSERT_TRUE(parsed.valid);
    EXPECT_FALSE(parsed.data.theme.has_accent);
    parsed = parse("theme dark light blue");
    ASSERT_TRUE(parsed.valid);
    EXPECT_FALSE(parsed.data.theme.has_accent);
    EXPECT_FALSE(parse("theme dark").valid);
}

TEST(CommandParse, BlurLook)
{
    vela_command_parsed parsed = parse("blur-look * 1.4 -1 0.5 1");
    ASSERT_TRUE(parsed.valid);
    EXPECT_STREQ(parsed.data.blur_look.scope, "*");
    EXPECT_FLOAT_EQ(parsed.data.blur_look.saturation, 1.4f);
    EXPECT_FLOAT_EQ(parsed.data.blur_look.strength, -1.0f);
    EXPECT_TRUE(parsed.data.blur_look.glass);
    EXPECT_FALSE(parse("blur-look * 1.4 -1 0.5").valid);
    EXPECT_FALSE(parse("blur-look * inf -1 0.5 0").valid);
    EXPECT_FALSE(parse("blur-look * 1 1 1 99999999999").valid);
}

TEST(CommandParse, Workspaces)
{
    vela_command_parsed parsed = parse("workspace rename 2 Work  stuff");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.workspace.verb, VELA_WORKSPACE_RENAME);
    EXPECT_EQ(parsed.data.workspace.a, 2);
    EXPECT_STREQ(parsed.data.workspace.name, "Work  stuff");
    parsed = parse("workspace move 1 3");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.workspace.b, 3);
    EXPECT_TRUE(parse("workspace new switch").data.workspace.switch_to_new);
    EXPECT_FALSE(parse("workspace new").data.workspace.switch_to_new);
    EXPECT_FALSE(parse("workspace switch x").valid);
    EXPECT_FALSE(parse("workspace switch 3x").valid);
    EXPECT_FALSE(parse("workspace close 99999999999").valid);
    EXPECT_FALSE(parse("workspace dance").valid);
    parsed = parse("workspace rename @18446744073709551615 Name");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.workspace.id, UINT64_MAX);
    EXPECT_STREQ(parsed.data.workspace.name, "Name");
    EXPECT_EQ(parse("workspace switch @42").data.workspace.id, 42u);
    EXPECT_EQ(parse("workspace move @2 left").data.workspace.b, -1);
    EXPECT_EQ(parse("workspace move @2 right").data.workspace.b, 1);
    EXPECT_EQ(parse("window active move-to @123").data.window.parsed_action.workspace_id, 123u);
    for (const char *bad : { "workspace move @2 0", "workspace close @", "workspace switch @0", "workspace switch @-1",
             "workspace rename @2x hi", "workspace close @1 extra", "workspace move @18446744073709551616 right" }) {
        EXPECT_FALSE(parse(bad).valid) << bad;
    }
}

TEST(CommandParse, Brightness)
{
    vela_command_parsed parsed = parse("brightness HDMI-A-1 0.25");
    ASSERT_TRUE(parsed.valid);
    EXPECT_STREQ(parsed.data.brightness.output, "HDMI-A-1");
    EXPECT_DOUBLE_EQ(parsed.data.brightness.value, 0.25);
    EXPECT_FALSE(parse("brightness 0.25").valid);
    EXPECT_FALSE(parse("brightness DP-1 nan").valid);
    EXPECT_FALSE(parse("brightness DP-1 1e999").valid);
}

TEST(CommandParse, SwitcherPick)
{
    EXPECT_EQ(parse("switcher-pick 3").data.index, 3);
    EXPECT_TRUE(parse("switcher-pick 3").valid);
    // atoi took these as 0: the first window.
    EXPECT_FALSE(parse("switcher-pick x").valid);
    EXPECT_FALSE(parse("switcher-pick 99999999999").valid);
}

TEST(CommandParse, WindowActions)
{
    vela_command_parsed parsed = parse("window 1a2b snap 0 0 6 12 quiet 3c4d");
    ASSERT_TRUE(parsed.valid);
    const vela_window_args &window = parsed.data.window;
    EXPECT_EQ(window.id_length, 4u);
    EXPECT_EQ(std::strncmp(window.id, "1a2b", 4), 0);
    EXPECT_FALSE(window.active);
    EXPECT_EQ(window.parsed_action.kind, VELA_WINDOW_ACTION_SNAP);
    EXPECT_EQ(window.parsed_action.snap_x1, 6);
    EXPECT_EQ(window.parsed_action.snap_y1, 12);
    EXPECT_TRUE(window.parsed_action.quiet);
    EXPECT_TRUE(window.parsed_action.has_origin);
    EXPECT_STREQ(window.parsed_action.origin, "3c4d");

    parsed = parse("window active snap 0 0 6 12");
    EXPECT_TRUE(parsed.data.window.active);
    EXPECT_FALSE(parsed.data.window.parsed_action.quiet);
    EXPECT_EQ(parse("window active move-to 2").data.window.parsed_action.workspace, 2);
    EXPECT_EQ(parse("window active app-unsticky").data.window.parsed_action.kind, VELA_WINDOW_ACTION_APP_UNSTICKY);
    // Out of the twelfths, an empty tile, a workspace atoi read as 0: nothing.
    for (const char *line : { "window active snap 0 0 13 12", "window active snap 6 0 6 12", "window active snap 0 0 6",
             "window active move-to abc", "window active move-to @0", "window active move-to @1 @2",
             "window active dance" }) {
        parsed = parse(line);
        EXPECT_TRUE(parsed.valid) << line;
        EXPECT_EQ(parsed.data.window.parsed_action.kind, VELA_WINDOW_ACTION_UNKNOWN) << line;
    }
    EXPECT_FALSE(parse("window active").valid);
}

TEST(CommandParse, LineFraming)
{
    char buffer[] = "state\nbad\0line\npartial";
    const size_t length = sizeof(buffer) - 1;
    size_t used = 0;
    const char *line = nullptr;
    ASSERT_EQ(vela_command_next_line(buffer, length, &used, &line), VELA_COMMAND_LINE_OK);
    EXPECT_STREQ(line, "state");
    EXPECT_EQ(vela_command_next_line(buffer, length, &used, &line), VELA_COMMAND_LINE_MALFORMED);
    EXPECT_EQ(line, nullptr);
    EXPECT_EQ(vela_command_next_line(buffer, length, &used, &line), VELA_COMMAND_LINE_NEED_MORE);
    EXPECT_STREQ(buffer + used, "partial");
}

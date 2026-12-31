// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The command socket's dispatcher (compositor/src/command_parse.c): command.c
// classifies every line with vela_command_parse_line and acts on the result.

extern "C" {
#include "command_parse.h"
}

#include <gtest/gtest.h>
#include <cstring>
#include <string>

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

TEST(CommandParse, TestTouch)
{
    vela_command_parsed parsed = parse("test-touch add screen internal");
    EXPECT_TRUE(parsed.test_only);
    ASSERT_EQ(parsed.kind, VELA_CMD_TEST_INPUT);
    ASSERT_TRUE(parsed.valid);
    const vela_test_input &add = parsed.data.test_input;
    EXPECT_FALSE(add.pen);
    EXPECT_EQ(add.verb, VELA_TEST_INPUT_ADD);
    EXPECT_STREQ(add.name, "screen");
    EXPECT_TRUE(add.internal);
    EXPECT_FALSE(parse("test-touch add screen").data.test_input.internal);

    parsed = parse("test-touch screen down 3 0.25 0.75");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.test_input.verb, VELA_TEST_INPUT_DOWN);
    EXPECT_EQ(parsed.data.test_input.id, 3);
    EXPECT_DOUBLE_EQ(parsed.data.test_input.x, 0.25);
    EXPECT_DOUBLE_EQ(parsed.data.test_input.y, 0.75);
    EXPECT_FALSE(parsed.data.test_input.defer_frame);
    for (const char *line : { "test-touch screen down 3 0.25 0.75 defer", "test-touch screen move 3 1 0 defer",
             "test-touch screen up 3 defer" }) {
        parsed = parse(line);
        ASSERT_TRUE(parsed.valid) << line;
        EXPECT_TRUE(parsed.data.test_input.defer_frame);
        EXPECT_EQ(parsed.data.test_input.id, 3);
    }
    EXPECT_EQ(parse("test-touch screen move 3 1 0").data.test_input.verb, VELA_TEST_INPUT_MOVE);
    EXPECT_EQ(parse("test-touch screen up 3").data.test_input.verb, VELA_TEST_INPUT_UP);
    EXPECT_EQ(parse("test-touch screen cancel").data.test_input.verb, VELA_TEST_INPUT_CANCEL);
    EXPECT_EQ(parse("test-touch screen remove").data.test_input.verb, VELA_TEST_INPUT_REMOVE);

    for (const char *line : { "test-touch", "test-touch add", "test-touch add a b", "test-touch add bad/name",
             "test-touch screen down 1 0.5", "test-touch screen down 1 1.5 0.5", "test-touch screen down -1 0 0",
             "test-touch screen down 64 0 0", "test-touch screen down 1.5 0 0", "test-touch screen down 1 nan 0",
             "test-touch screen up", "test-touch screen cancel 1", "test-touch screen tilt 0 0",
             "test-touch screen cancel defer", "test-touch screen up 1 defer defer", "test-touch screen down 1 0 defer",
             "test-touch screen  up 1", "test-touch screen up 1 ", "test-touch add 0123456789012345678901234567890123",
             "test-touch screen down 1 0 0 0 0 0", "test-touch screen down 1 0.5 2", "test-touch screen down 1 1x 0",
             "test-touch screen down 1 abc 0", "test-touch screen down 1 1e999 0", "test-touch screen down 1 inf 0",
             "test-touch screen remove 1", "test-touch bad/name up 1", "test-touch add bad.name" }) {
        parsed = parse(line);
        EXPECT_EQ(parsed.kind, line[10] ? VELA_CMD_TEST_INPUT : VELA_CMD_UNKNOWN) << line;
        EXPECT_FALSE(parsed.valid) << line;
    }
}

TEST(CommandParse, TestPen)
{
    vela_command_parsed parsed = parse("test-pen add pen");
    ASSERT_TRUE(parsed.valid);
    EXPECT_TRUE(parsed.data.test_input.pen);
    EXPECT_EQ(parse("test-pen pen in 0.5 0.5").data.test_input.verb, VELA_TEST_INPUT_IN);
    EXPECT_EQ(parse("test-pen pen move 0 1").data.test_input.verb, VELA_TEST_INPUT_MOVE);
    EXPECT_EQ(parse("test-pen pen down").data.test_input.verb, VELA_TEST_INPUT_TIP);
    EXPECT_EQ(parse("test-pen pen up").data.test_input.verb, VELA_TEST_INPUT_UP);
    EXPECT_EQ(parse("test-pen pen out").data.test_input.verb, VELA_TEST_INPUT_OUT);
    parsed = parse("test-pen pen button 2 pressed");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.test_input.button, 0x14cu); // BTN_STYLUS2
    EXPECT_TRUE(parsed.data.test_input.pressed);
    EXPECT_FALSE(parse("test-pen pen button 1 released").data.test_input.pressed);
    EXPECT_TRUE(parse("test-pen pen tool eraser").data.test_input.eraser);
    EXPECT_FALSE(parse("test-pen pen tool pen").data.test_input.eraser);
    EXPECT_DOUBLE_EQ(parse("test-pen pen pressure 0.4").data.test_input.value, 0.4);
    EXPECT_DOUBLE_EQ(parse("test-pen pen distance 1").data.test_input.value, 1.0);
    EXPECT_DOUBLE_EQ(parse("test-pen pen rotation 270").data.test_input.value, 270.0);
    parsed = parse("test-pen pen tilt -30 45");
    ASSERT_TRUE(parsed.valid);
    EXPECT_DOUBLE_EQ(parsed.data.test_input.x, -30.0);
    EXPECT_DOUBLE_EQ(parsed.data.test_input.y, 45.0);

    for (const char *line : { "test-pen pen down 1 0 0", "test-pen pen button 4 pressed", "test-pen pen button 1 held",
             "test-pen pen tool brush", "test-pen pen pressure 1.5", "test-pen pen tilt 91 0",
             "test-pen pen rotation 361", "test-pen pen cancel", "test-pen pen in 0.5", "test-pen pen button 1",
             "test-pen pen button 1.5 pressed", "test-pen pen tool", "test-pen pen pressure", "test-pen pen distance",
             "test-pen pen distance 2", "test-pen pen rotation", "test-pen pen tilt 0", "test-pen pen tilt 0 91",
             "test-pen bad/name down" }) {
        EXPECT_FALSE(parse(line).valid) << line;
    }
}

TEST(CommandParse, TestInputNames)
{
    // Letters, digits, '-' and '_' only.
    vela_command_parsed parsed = parse("test-touch add my-screen_2");
    ASSERT_TRUE(parsed.valid);
    EXPECT_STREQ(parsed.data.test_input.name, "my-screen_2");
    EXPECT_TRUE(parse("test-touch my-screen_2 up 1").valid);
    // No arguments at all.
    vela_test_input input;
    EXPECT_FALSE(vela_command_parse_test_input(nullptr, false, &input));
    EXPECT_FALSE(vela_command_parse_test_input(nullptr, true, &input));
}

TEST(CommandParse, TestInputAddIsNoName)
{
    // "add" itself would make "test-touch add remove" a device named
    // "remove", and every command for "add" a creation.
    vela_test_input input;
    EXPECT_FALSE(vela_command_parse_test_input("add add", false, &input));
    EXPECT_FALSE(vela_command_parse_test_input("add add internal", true, &input));
    EXPECT_TRUE(vela_command_parse_test_input("add adder", false, &input));
    EXPECT_FALSE(vela_command_parse_test_input("add down 0 0.5 0.5", false, &input));
}

TEST(CommandParse, TestOutputAdd)
{
    vela_test_output_add add;
    ASSERT_TRUE(vela_command_parse_test_output_add("add 1920x1080", &add));
    EXPECT_EQ(add.width, 1920);
    EXPECT_EQ(add.height, 1080);
    EXPECT_EQ(add.hz, 0.0);
    EXPECT_STREQ(add.name, "");
    ASSERT_TRUE(vela_command_parse_test_output_add("add 1920x1080@180 eDP-1", &add));
    EXPECT_EQ(add.hz, 180.0);
    EXPECT_STREQ(add.name, "eDP-1");
    // Spaces before the size: the refresh rate is still the size's, not
    // taken for a name.
    ASSERT_TRUE(vela_command_parse_test_output_add("add  1280x720@180", &add));
    EXPECT_EQ(add.width, 1280);
    EXPECT_EQ(add.hz, 180.0);
    EXPECT_STREQ(add.name, "");
    ASSERT_TRUE(vela_command_parse_test_output_add("add 1280x720 eDP-1 ", &add));
    EXPECT_STREQ(add.name, "eDP-1");
    for (const char *bad : { "add 0x720", "add 1280x-1", "add 1280", "remove 1280x720", "add 1280x720@",
             "add 1280x720@0", "add 1280x720@nan", "add 1280x720@5000", "add 1280x720@60Hz", "add 1280x720x3",
             "add 1280x720 eDP-1 extra", "add 1280x720 HEADLESS-3" }) {
        EXPECT_FALSE(vela_command_parse_test_output_add(bad, &add)) << bad;
    }
    EXPECT_FALSE(vela_command_parse_test_output_add(nullptr, &add));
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
             "window active move-to abc", "window active dance" }) {
        parsed = parse(line);
        EXPECT_TRUE(parsed.valid) << line;
        EXPECT_EQ(parsed.data.window.parsed_action.kind, VELA_WINDOW_ACTION_UNKNOWN) << line;
    }
    EXPECT_FALSE(parse("window active").valid);
}

TEST(CommandParse, AppMenu)
{
    vela_command_parsed parsed = parse("app-menu 1a2b 7 1:e:66:File 7:d:0:Save%20As%e2%80%a6 9:e:e8:\xc3\xa8%25");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.kind, VELA_CMD_APP_MENU);
    EXPECT_EQ(parsed.data.app_menu.id_length, 4u);
    EXPECT_EQ(parsed.data.app_menu.serial, 7u);
    const char *items = parsed.data.app_menu.items;
    vela_app_menu_item item;
    ASSERT_TRUE(vela_command_next_app_menu_item(&items, &item));
    EXPECT_EQ(item.id, 1);
    EXPECT_TRUE(item.enabled);
    EXPECT_EQ(item.access_key, uint32_t('f'));
    EXPECT_STREQ(item.label, "File");
    ASSERT_TRUE(vela_command_next_app_menu_item(&items, &item));
    EXPECT_FALSE(item.enabled);
    EXPECT_EQ(item.access_key, 0u);
    EXPECT_STREQ(item.label, "Save As…");
    ASSERT_TRUE(vela_command_next_app_menu_item(&items, &item));
    EXPECT_EQ(item.access_key, 0xe8u);
    EXPECT_STREQ(item.label, "è%");
    EXPECT_FALSE(vela_command_next_app_menu_item(&items, &item));

    EXPECT_TRUE(parse("app-menu 1a2b 7").valid); // nothing to show
    // A bad entry refuses the line: half a menu bar would be a wrong one.
    for (const char *line :
        { "app-menu ", "app-menu 1a2b", "app-menu 1a2b ", "app-menu 1a2b 7 ", "app-menu 1a2b x 1:e:0:File",
            "app-menu 1a2b 4294967296", "app-menu 1a2b 7 0:e:0:File", "app-menu 1a2b 7 -1:e:0:File",
            "app-menu 1a2b 7 1:x:0:File", "app-menu 1a2b 7 1:e:110000:File", "app-menu 1a2b 7 1:e::File",
            "app-menu 1a2b 7 1:e:0:%4", "app-menu 1a2b 7 1:e:0:%zz", "app-menu 1a2b 7 1:e:0:%ff",
            "app-menu 1a2b 7 1:e:0:%c3", "app-menu 1a2b 7 1:e:0:File 2", "app-menu 1a2b 7 2147483648:e:0:File" }) {
        EXPECT_FALSE(parse(line).valid) << line;
    }
}

TEST(CommandParse, AppMenuLabels)
{
    // Control characters go; a long label is cut between characters.
    std::string line = "app-menu w 7 1:e:0:a%0ab%c2%85c%7f";
    const char *items = parse(line.c_str()).data.app_menu.items;
    vela_app_menu_item item;
    ASSERT_TRUE(vela_command_next_app_menu_item(&items, &item));
    EXPECT_STREQ(item.label, "abc");
    line = "app-menu w 7 1:e:0:a";
    for (int i = 0; i < 60; ++i) {
        line += "è";
    }
    items = parse(line.c_str()).data.app_menu.items;
    ASSERT_TRUE(vela_command_next_app_menu_item(&items, &item));
    EXPECT_EQ(std::strlen(item.label), 95u);
    EXPECT_STREQ(item.label + 93, "è");
}

TEST(CommandParse, AppMenuActive)
{
    EXPECT_EQ(parse("app-menu-active 1a2b 7 0").data.app_menu_active.item, 0);
    EXPECT_EQ(parse("app-menu-active 1a2b 7 0").data.app_menu_active.serial, 7u);
    EXPECT_EQ(parse("app-menu-active 1a2b 7 12").data.app_menu_active.item, 12);
    EXPECT_EQ(parse("app-menu-active 1a2b 7 none").data.app_menu_active.item, -1);
    EXPECT_TRUE(parse("app-menu-active 1a2b 7 none").valid);
    for (const char *line :
        { "app-menu-active 1a2b", "app-menu-active 1a2b 7", "app-menu-active 1a2b none", "app-menu-active 1a2b 7 x",
            "app-menu-active 1a2b 7 -1", "app-menu-active 1a2b 7 1 2", "app-menu-active  7 1" }) {
        EXPECT_FALSE(parse(line).valid) << line;
    }
}

TEST(CommandParse, AppMenuRegistrations)
{
    vela_command_parsed parsed = parse("app-menu-register 4194311 42 :1.7 /MenuBar/1");
    ASSERT_TRUE(parsed.valid);
    EXPECT_EQ(parsed.data.app_menu_registration.window, 4194311u);
    EXPECT_EQ(parsed.data.app_menu_registration.pid, 42);
    EXPECT_STREQ(parsed.data.app_menu_registration.service, ":1.7");
    EXPECT_STREQ(parsed.data.app_menu_registration.path, "/MenuBar/1");
    EXPECT_TRUE(parse("app-menu-unregister 1 :1.7").valid);
    EXPECT_EQ(parse("app-menu-registrar").kind, VELA_CMD_APP_MENU_REGISTRAR);
    for (const char *line : { "app-menu-register 1 42 :1.7", "app-menu-register 1 42 :1.7 MenuBar",
             "app-menu-register 1 42 nodots /MenuBar", "app-menu-register 1 -1 :1.7 /MenuBar",
             "app-menu-register 4294967296 42 :1.7 /MenuBar", "app-menu-register 1 42 :1.7 /MenuBar extra",
             "app-menu-unregister 1", "app-menu-unregister x :1.7" }) {
        EXPECT_FALSE(parse(line).valid) << line;
    }
}

TEST(CommandParse, DBusNames)
{
    for (const char *name : { ":1.7", "org.example.App", "org.example-x._y" }) {
        EXPECT_TRUE(vela_dbus_name_valid(name)) << name;
    }
    for (const char *name : { "", "org", ":1", "org..App", ".org.App", "org.App.", "org.7zip", "org.exa mple" }) {
        EXPECT_FALSE(vela_dbus_name_valid(name)) << name;
    }
    for (const char *path : { "/", "/MenuBar/1", "/_a" }) {
        EXPECT_TRUE(vela_dbus_path_valid(path)) << path;
    }
    for (const char *path : { "", "MenuBar", "/MenuBar/", "//", "/Menu Bar", "/Menu-Bar", "/a//b" }) {
        EXPECT_FALSE(vela_dbus_path_valid(path)) << path;
    }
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

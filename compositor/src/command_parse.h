// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_COMMAND_PARSE_H
#define VELA_COMMAND_PARSE_H

// Pure C17 framing and parsing for the compositor's Unix command socket
// (compositor/src/command.c). Kept free of wlroots so both production code
// and libFuzzer exercise the exact same parser.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VELA_COMMAND_MAX_LINE 4096 // a connection sending more is closed
// 24 hours; an integer, so command.c can _Static_assert it matches VELA_CAFFEINE_MAX_MINUTES
#define VELA_COMMAND_CAFFEINE_MAX_MINUTES 1440

struct vela_command_color {
    float r;
    float g;
    float b;
    float a;
};

enum vela_command_line_status {
    VELA_COMMAND_LINE_NEED_MORE, // no '\n' yet
    VELA_COMMAND_LINE_OK, // *line_out is a clean NUL-terminated line
    VELA_COMMAND_LINE_MALFORMED, // contained embedded NUL; discarded
};

// Extract the next '\n'-delimited line from buffer[0..length), updating *used.
// Replaces the terminating '\n' with '\0' in place.
enum vela_command_line_status vela_command_next_line(char *buffer, size_t length, size_t *used, const char **line_out);

// Parse "#rrggbb" as an opaque sRGB color in [0, 1].
bool vela_command_parse_color(const char *text, struct vela_command_color *color);

// Parse a decimal integer within [INT_MIN, INT_MAX] with no trailing garbage.
bool vela_command_parse_int(const char *text, int *out);

// Parse "on", "off" or "toggle" (anything else resolves to OFF, matching command.c).
enum vela_command_toggle {
    VELA_COMMAND_TOGGLE_OFF,
    VELA_COMMAND_TOGGLE_ON,
    VELA_COMMAND_TOGGLE_FLIP,
};

enum vela_command_toggle vela_command_parse_toggle(const char *text);

// Parse "on", "off", "toggle", or "on <minutes>" (0 < minutes <= VELA_COMMAND_CAFFEINE_MAX_MINUTES).
enum vela_caffeine_action {
    VELA_CAFFEINE_INVALID,
    VELA_CAFFEINE_ON,
    VELA_CAFFEINE_OFF,
    VELA_CAFFEINE_TOGGLE,
    VELA_CAFFEINE_ON_FOR,
};

struct vela_caffeine_request {
    enum vela_caffeine_action action;
    double minutes;
};

bool vela_command_parse_caffeine(const char *arg, struct vela_caffeine_request *out);

// mica <#active> <#inactive>
struct vela_mica_args {
    struct vela_command_color active;
    struct vela_command_color inactive;
};

bool vela_command_parse_mica(const char *arguments, struct vela_mica_args *out);

// theme <shell> <apps> [<accent>]
struct vela_theme_args {
    bool shell_light;
    bool apps_light;
    bool has_accent;
    struct vela_command_color accent;
};

bool vela_command_parse_theme(const char *arguments, struct vela_theme_args *out);

// blur-look <scope> <saturation> <strength> <tint> <glass>
struct vela_blur_look_args {
    char scope[48];
    float saturation;
    float strength;
    float tint;
    bool glass;
};

bool vela_command_parse_blur_look(const char *arguments, struct vela_blur_look_args *out);

// workspace switch|close <n>, new [switch], rename <n> <name>, move <from> <to>
enum vela_workspace_verb {
    VELA_WORKSPACE_INVALID,
    VELA_WORKSPACE_SWITCH,
    VELA_WORKSPACE_NEW,
    VELA_WORKSPACE_CLOSE,
    VELA_WORKSPACE_RENAME,
    VELA_WORKSPACE_MOVE,
};

struct vela_workspace_args {
    enum vela_workspace_verb verb;
    int a;
    int b;
    bool switch_to_new;
    const char *name; // points into the input line for VELA_WORKSPACE_RENAME
};

bool vela_command_parse_workspace(const char *arguments, struct vela_workspace_args *out);

// brightness <output> <value>
struct vela_brightness_args {
    char output[64];
    double value;
};

bool vela_command_parse_brightness(const char *arguments, struct vela_brightness_args *out);

// window <id|active> <action>
enum vela_window_action_kind {
    VELA_WINDOW_ACTION_UNKNOWN,
    VELA_WINDOW_ACTION_ACTIVATE,
    VELA_WINDOW_ACTION_RESTORE,
    VELA_WINDOW_ACTION_MINIMIZE,
    VELA_WINDOW_ACTION_MAXIMIZE,
    VELA_WINDOW_ACTION_CLOSE,
    VELA_WINDOW_ACTION_MOVE,
    VELA_WINDOW_ACTION_RESIZE,
    VELA_WINDOW_ACTION_SNAP_LEFT,
    VELA_WINDOW_ACTION_SNAP_RIGHT,
    VELA_WINDOW_ACTION_SNAP,
    VELA_WINDOW_ACTION_ACTIVATE_GROUP,
    VELA_WINDOW_ACTION_MOVE_TO,
    VELA_WINDOW_ACTION_MOVE_TO_NEW,
    VELA_WINDOW_ACTION_STICKY,
    VELA_WINDOW_ACTION_UNSTICKY,
    VELA_WINDOW_ACTION_APP_STICKY,
    VELA_WINDOW_ACTION_APP_UNSTICKY,
    VELA_WINDOW_ACTION_END_TASK,
};

struct vela_window_action_args {
    enum vela_window_action_kind kind;
    int snap_x0;
    int snap_y0;
    int snap_x1;
    int snap_y1;
    bool quiet;
    bool has_origin;
    char origin[128];
    int workspace;
};

bool vela_command_parse_window_action(const char *action, struct vela_window_action_args *out);

struct vela_window_args {
    const char *id; // points into the input line
    size_t id_length;
    bool active;
    const char *action; // points into the input line
    struct vela_window_action_args parsed_action; // kind UNKNOWN: nothing to do
};

bool vela_command_parse_window(const char *arguments, struct vela_window_args *out);

// app-menu <window> <serial> [<item>...]: the entries of the app's menu bar, for
// the window's title bar (docs/renderer.md §9.7); none: nothing to show. The
// serial is the menu's in the "app-menus" topic: a line about the menu the window
// had before doesn't count. An item is
// <id>:<e|d>:<access key>:<label>: its dbusmenu id, enabled or disabled, the
// code point of its access key in lowercase hexadecimal (0: none), and the
// label, with spaces, control characters and "%" percent-encoded.
#define VELA_APP_MENU_ITEMS 32 // with more, the title bar has a "…"
#define VELA_APP_MENU_LABEL 96 // bytes; a longer label is cut

struct vela_app_menu_item {
    int id; // > 0
    bool enabled;
    uint32_t access_key;
    char label[VELA_APP_MENU_LABEL + 1]; // valid UTF-8, no control characters
};

struct vela_app_menu_args {
    const char *id; // the window, points into the input line
    size_t id_length;
    uint32_t serial;
    const char *items; // points into the input line
};

bool vela_command_parse_app_menu(const char *arguments, struct vela_app_menu_args *out);
// The next item of `*items`, which moves past it. false at the end, or if it
// is malformed.
bool vela_command_next_app_menu_item(const char **items, struct vela_app_menu_item *out);

// app-menu-active <window> <serial> <id|none>: the entry whose menu is open.
struct vela_app_menu_active_args {
    const char *id; // points into the input line
    size_t id_length;
    uint32_t serial;
    int item; // -1: none
};

bool vela_command_parse_app_menu_active(const char *arguments, struct vela_app_menu_active_args *out);

// app-menu-register <window> <pid> <service> <path> and app-menu-unregister
// <window> <service>: what an app told com.canonical.AppMenu.Registrar.
struct vela_app_menu_registration_args {
    uint32_t window; // an X11 window, or a number Qt makes up on Wayland
    int pid;
    char service[256];
    char path[256];
};

bool vela_command_parse_app_menu_register(const char *arguments, struct vela_app_menu_registration_args *out);
bool vela_command_parse_app_menu_unregister(const char *arguments, struct vela_app_menu_registration_args *out);

// A D-Bus bus name and object path, as the specification writes them.
bool vela_dbus_name_valid(const char *name);
bool vela_dbus_path_valid(const char *path);

// test-touch and test-pen (docs/touch.md §10): touch and pen devices for the
// functional tests, refused outside headless test sessions.
enum vela_test_input_verb {
    VELA_TEST_INPUT_ADD, // add NAME [internal]
    VELA_TEST_INPUT_REMOVE, // NAME remove
    VELA_TEST_INPUT_DOWN, // NAME down ID X Y (touch)
    VELA_TEST_INPUT_MOVE, // NAME move ID X Y (touch), NAME move X Y (pen)
    VELA_TEST_INPUT_UP, // NAME up ID (touch), NAME up (pen: the tip)
    VELA_TEST_INPUT_CANCEL, // NAME cancel (touch: every finger down)
    VELA_TEST_INPUT_IN, // NAME in X Y (pen: into proximity)
    VELA_TEST_INPUT_OUT, // NAME out (pen)
    VELA_TEST_INPUT_TIP, // NAME down (pen: the tip)
    VELA_TEST_INPUT_BUTTON, // NAME button N pressed|released (pen)
    VELA_TEST_INPUT_TOOL, // NAME tool pen|eraser (pen)
    VELA_TEST_INPUT_PRESSURE, // NAME pressure P (pen, 0-1)
    VELA_TEST_INPUT_TILT, // NAME tilt X Y (pen, degrees)
    VELA_TEST_INPUT_DISTANCE, // NAME distance D (pen, 0-1)
    VELA_TEST_INPUT_ROTATION, // NAME rotation R (pen, degrees)
};

#define VELA_TEST_INPUT_NAME 32

struct vela_test_input {
    bool pen; // test-pen, not test-touch
    enum vela_test_input_verb verb;
    char name[VELA_TEST_INPUT_NAME]; // letters, digits, - and _
    bool internal; // add: the device is built in
    bool defer_frame; // touch: combine with the next event in the same frame
    int id; // touch: the finger
    double x, y; // the device's own range, 0-1; tilt: degrees
    double value; // pressure, distance, rotation
    uint32_t button; // a Linux button code
    bool pressed;
    bool eraser; // tool
};

// "test-output add WIDTHxHEIGHT[@HZ] [NAME]" (the arguments after
// "test-output "): HZ 0 for the backend's own, NAME empty for its own.
struct vela_test_output_add {
    int width, height;
    double hz;
    char name[64];
};
bool vela_command_parse_test_output_add(const char *arguments, struct vela_test_output_add *out);

// The arguments after "test-touch " (pen false) or "test-pen " (pen true).
bool vela_command_parse_test_input(const char *arguments, bool pen, struct vela_test_input *out);

// Complete line classification across connection lines, queries, and commands:
// command.c parses each socket line once with vela_command_parse_line and
// dispatches on the result. The fuzzer calls the same classifier, so it covers
// the parsing the compositor relies on, not the handlers, their order, or
// their side effects.
enum vela_command_kind {
    VELA_CMD_EMPTY,
    VELA_CMD_UNKNOWN,
    VELA_CMD_WATCH,
    VELA_CMD_BRIGHTNESS_LIVE,
    VELA_CMD_QUERY_MODIFIERS,
    VELA_CMD_QUERY_WORKSPACES,
    VELA_CMD_QUERY_WINDOW_RECTS,
    VELA_CMD_QUERY_STATE,
    VELA_CMD_QUERY_SCANOUT_POLICY,
    VELA_CMD_QUERY_BRIGHTNESS,
    VELA_CMD_QUERY_LOCK_STATE,
    VELA_CMD_QUERY_CAFFEINE_STATUS,
    VELA_CMD_QUERY_ACCESSIBILITY,
    VELA_CMD_CAFFEINE_SET,
    VELA_CMD_ALLOW_ACTIVATION,
    VELA_CMD_LOGOUT,
    VELA_CMD_MICA,
    VELA_CMD_THEME,
    VELA_CMD_BLUR_LOOK,
    VELA_CMD_PASTE,
    VELA_CMD_BRIGHTNESS_PROBE,
    VELA_CMD_BRIGHTNESS,
    VELA_CMD_RELOAD_CURSOR,
    VELA_CMD_RELOAD_ICONS,
    VELA_CMD_RELOAD_FONT,
    VELA_CMD_WORKSPACE,
    VELA_CMD_RELOAD_CONFIG,
    VELA_CMD_NIGHT_LIGHT,
    VELA_CMD_COLOR_FILTER,
    VELA_CMD_MAGNIFIER,
    VELA_CMD_STICKY_KEYS,
    VELA_CMD_CAFFEINE,
    VELA_CMD_SWITCHER_PICK,
    VELA_CMD_TEST_SHELL,
    VELA_CMD_TEST_OUTPUT,
    VELA_CMD_TEST_TITLE_LINE_BOX,
    VELA_CMD_TEST_POWER,
    VELA_CMD_TEST_INPUT, // test-touch, test-pen: answered
    VELA_CMD_LOCK,
    VELA_CMD_WINDOW,
    VELA_CMD_APP_MENU,
    VELA_CMD_APP_MENU_ACTIVE,
    VELA_CMD_APP_MENU_REGISTRAR,
    VELA_CMD_APP_MENU_REGISTER,
    VELA_CMD_APP_MENU_UNREGISTER,
    VELA_CMD_END_TASK,
};

struct vela_command_parsed {
    enum vela_command_kind kind;
    // False when the verb matched but its arguments were invalid. For window
    // commands it covers only the "window <id> <action>" shape: an action that
    // is not recognized is still valid, with kind VELA_WINDOW_ACTION_UNKNOWN,
    // and dispatching it does nothing.
    bool valid;
    bool test_only;
    union {
        const char *text; // watch topic, brightness-probe output, test-shell, test-output, end-task
        bool flag; // brightness-live, test-title-line-box, test-power
        enum vela_command_toggle toggle; // night-light, color-filter, magnifier, sticky-keys
        int index; // switcher-pick
        int pid; // allow-activation
        struct vela_caffeine_request caffeine;
        struct vela_mica_args mica;
        struct vela_theme_args theme;
        struct vela_blur_look_args blur_look;
        struct vela_workspace_args workspace;
        struct vela_brightness_args brightness;
        struct vela_window_args window;
        struct vela_app_menu_args app_menu;
        struct vela_app_menu_active_args app_menu_active;
        struct vela_app_menu_registration_args app_menu_registration;
        struct vela_test_input test_input;
    } data;
};

enum vela_command_kind vela_command_parse_line(const char *line, struct vela_command_parsed *out);

#endif

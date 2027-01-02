// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "command_parse.h"
#include "util.h"

#include "security_policy.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *p)
{
    while (*p && isspace((unsigned char)*p)) {
        ++p;
    }
    return p;
}

// Copy the next whitespace-delimited token into out[0..out_size).
// Returns false if there is no token or the token does not fit.
static bool next_token(const char **cursor, char *out, size_t out_size)
{
    const char *p = skip_ws(*cursor);
    const char *start = p;
    while (*p && !isspace((unsigned char)*p)) {
        ++p;
    }
    const size_t len = (size_t)(p - start);
    if (len == 0 || len >= out_size) {
        return false;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    *cursor = p;
    return true;
}

// Parse the next whitespace-delimited signed 32-bit decimal integer.
static bool next_int(const char **cursor, int *out)
{
    const char *p = *cursor;
    char *end = NULL;
    errno = 0;
    const long v = strtol(p, &end, 10);
    if (end == p || (*end != '\0' && !isspace((unsigned char)*end)) || errno == ERANGE || v < INT_MIN || v > INT_MAX) {
        return false;
    }
    *out = (int)v;
    *cursor = end;
    return true;
}

// Index-based commands still work for scripts and shortcuts. An @id
// names a desktop for this compositor session, even after reordering.
static bool next_desktop(const char **cursor, int *index, uint64_t *id)
{
    const char *p = skip_ws(*cursor);
    if (*p != '@') {
        return next_int(cursor, index);
    }
    ++p;
    if (*p < '0' || *p > '9') {
        return false;
    }
    uint64_t value = 0;
    while (*p >= '0' && *p <= '9') {
        const unsigned digit = (unsigned)(*p++ - '0');
        if (value > (UINT64_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    if (!value || (*p && !isspace((unsigned char)*p))) {
        return false;
    }
    *id = value;
    *cursor = p;
    return true;
}

// Parse the next whitespace-delimited finite float.
static bool next_float(const char **cursor, float *out)
{
    const char *p = *cursor;
    char *end = NULL;
    errno = 0;
    const float v = strtof(p, &end);
    if (end == p || (*end != '\0' && !isspace((unsigned char)*end)) || errno == ERANGE || !isfinite(v)) {
        return false;
    }
    *out = v;
    *cursor = end;
    return true;
}

enum vela_command_line_status vela_command_next_line(char *buffer, size_t length, size_t *used, const char **line_out)
{
    *line_out = NULL;
    if (!buffer || !used || *used >= length) {
        return VELA_COMMAND_LINE_NEED_MORE;
    }
    char *line = buffer + *used;
    char *end = memchr(line, '\n', length - *used);
    if (!end) {
        return VELA_COMMAND_LINE_NEED_MORE;
    }
    const size_t line_length = (size_t)(end - line);
    *end = '\0';
    *used += line_length + 1;
    if (memchr(line, '\0', line_length)) {
        return VELA_COMMAND_LINE_MALFORMED;
    }
    *line_out = line;
    return VELA_COMMAND_LINE_OK;
}

// An opaque sRGB color, #rrggbb.
static bool next_color(const char **cursor, struct vela_command_color *color)
{
    char text[8];
    if (!next_token(cursor, text, sizeof(text)) || text[0] != '#' || strlen(text) != 7) {
        return false;
    }
    unsigned rgb = 0;
    for (int i = 1; i < 7; ++i) {
        const int digit = vela_hex_digit(text[i]);
        if (digit < 0) {
            return false;
        }
        rgb = (rgb << 4) | (unsigned)digit;
    }
    *color = (struct vela_command_color) {
        .r = ((rgb >> 16) & 0xffu) / 255.0f,
        .g = ((rgb >> 8) & 0xffu) / 255.0f,
        .b = (rgb & 0xffu) / 255.0f,
        .a = 1.0f,
    };
    return true;
}

static bool parse_int(const char *text, int *out)
{
    int value;
    if (!next_int(&text, &value) || *skip_ws(text)) {
        return false;
    }
    *out = value;
    return true;
}

// Indexed by the corresponding enum. Unlisted words use index zero.
static int lookup(const char *text, const char *const *names, size_t count)
{
    for (size_t i = 1; i < count; ++i) {
        if (names[i] && strcmp(text, names[i]) == 0) {
            return (int)i;
        }
    }
    return 0;
}

// A finite number with no trailing whitespace, unlike next_float().
static bool parse_double(const char *text, double *out)
{
    char *end;
    errno = 0;
    double value = strtod(text, &end);
    if (end == text || *end || errno == ERANGE || !isfinite(value)) {
        return false;
    }
    *out = value;
    return true;
}

static bool parse_caffeine(const char *arg, struct vela_caffeine_request *out)
{
    static const char *const actions[] = {
        [VELA_CAFFEINE_ON] = "on",
        [VELA_CAFFEINE_OFF] = "off",
        [VELA_CAFFEINE_TOGGLE] = "toggle",
    };
    *out = (struct vela_caffeine_request) { .action = VELA_CAFFEINE_INVALID };
    if (!vela_starts_with(arg, "on ")) {
        out->action = lookup(arg, actions, sizeof(actions) / sizeof(actions[0]));
        return out->action != VELA_CAFFEINE_INVALID;
    }
    double minutes;
    if (!parse_double(arg + 3, &minutes) || minutes <= 0.0 || minutes > VELA_COMMAND_CAFFEINE_MAX_MINUTES) {
        return false;
    }
    out->action = VELA_CAFFEINE_ON_FOR;
    out->minutes = minutes;
    return true;
}

static bool parse_mica(const char *arguments, struct vela_mica_args *out)
{
    struct vela_mica_args colors;
    if (!next_color(&arguments, &colors.active) || !next_color(&arguments, &colors.inactive)) {
        return false;
    }
    *out = colors;
    return true;
}

static bool parse_theme(const char *arguments, struct vela_theme_args *out)
{
    *out = (struct vela_theme_args) { 0 };
    const char *cursor = arguments;
    char shell_mode[16];
    char app_mode[16];
    if (!next_token(&cursor, shell_mode, sizeof(shell_mode)) || !next_token(&cursor, app_mode, sizeof(app_mode))) {
        return false;
    }
    out->shell_light = strcmp(shell_mode, "light") == 0;
    out->apps_light = strcmp(app_mode, "light") == 0;
    out->has_accent = next_color(&cursor, &out->accent);
    return true;
}

static bool parse_blur_look(const char *arguments, struct vela_blur_look_args *out)
{
    *out = (struct vela_blur_look_args) { 0 };
    const char *cursor = arguments;
    int glass = 0;
    if (!next_token(&cursor, out->scope, sizeof(out->scope)) || !next_float(&cursor, &out->saturation)
        || !next_float(&cursor, &out->strength) || !next_float(&cursor, &out->tint) || !next_int(&cursor, &glass)) {
        return false;
    }
    out->glass = glass != 0;
    return true;
}

static bool parse_workspace(const char *arguments, struct vela_workspace_args *out)
{
    static const char *const verbs[] = {
        [VELA_WORKSPACE_SWITCH] = "switch",
        [VELA_WORKSPACE_NEW] = "new",
        [VELA_WORKSPACE_CLOSE] = "close",
        [VELA_WORKSPACE_RENAME] = "rename",
        [VELA_WORKSPACE_MOVE] = "move",
    };
    *out = (struct vela_workspace_args) { .verb = VELA_WORKSPACE_INVALID, .a = -1, .b = -1 };
    char word[16];
    if (!next_token(&arguments, word, sizeof(word))) {
        return false;
    }
    enum vela_workspace_verb verb = lookup(word, verbs, sizeof(verbs) / sizeof(verbs[0]));
    if (verb == VELA_WORKSPACE_NEW) {
        out->switch_to_new = strcmp(skip_ws(arguments), "switch") == 0;
    } else if (verb == VELA_WORKSPACE_INVALID || !next_desktop(&arguments, &out->a, &out->id)) {
        return false;
    } else if (verb == VELA_WORKSPACE_RENAME) {
        out->name = skip_ws(arguments);
    } else if (verb == VELA_WORKSPACE_MOVE && out->id) {
        char direction[8];
        if (!next_token(&arguments, direction, sizeof(direction)) || *skip_ws(arguments)) {
            return false;
        }
        if (strcmp(direction, "left") == 0) {
            out->b = -1;
        } else if (strcmp(direction, "right") == 0) {
            out->b = 1;
        } else {
            return false;
        }
    } else if (verb == VELA_WORKSPACE_MOVE) {
        if (!next_int(&arguments, &out->b)) {
            return false;
        }
    } else if (out->id && *skip_ws(arguments)) {
        return false;
    }
    out->verb = verb;
    return true;
}

static bool parse_brightness(const char *arguments, struct vela_brightness_args *out)
{
    *out = (struct vela_brightness_args) { 0 };
    const char *space = strrchr(arguments, ' ');
    if (!space || space == arguments || (size_t)(space - arguments) >= sizeof(out->output)) {
        return false;
    }
    if (!parse_double(space + 1, &out->value)) {
        return false;
    }
    memcpy(out->output, arguments, (size_t)(space - arguments));
    return true;
}

static void parse_window_action(const char *action, struct vela_window_action_args *out)
{
    static const char *const names[] = {
        [VELA_WINDOW_ACTION_ACTIVATE] = "activate",
        [VELA_WINDOW_ACTION_RESTORE] = "restore",
        [VELA_WINDOW_ACTION_MINIMIZE] = "minimize",
        [VELA_WINDOW_ACTION_MAXIMIZE] = "maximize",
        [VELA_WINDOW_ACTION_CLOSE] = "close",
        [VELA_WINDOW_ACTION_MOVE] = "move",
        [VELA_WINDOW_ACTION_RESIZE] = "resize",
        [VELA_WINDOW_ACTION_SNAP_LEFT] = "snap-left",
        [VELA_WINDOW_ACTION_SNAP_RIGHT] = "snap-right",
        [VELA_WINDOW_ACTION_ACTIVATE_GROUP] = "activate-group",
        [VELA_WINDOW_ACTION_MOVE_TO_NEW] = "move-to-new",
        [VELA_WINDOW_ACTION_STICKY] = "sticky",
        [VELA_WINDOW_ACTION_UNSTICKY] = "unsticky",
        [VELA_WINDOW_ACTION_APP_STICKY] = "app-sticky",
        [VELA_WINDOW_ACTION_APP_UNSTICKY] = "app-unsticky",
        [VELA_WINDOW_ACTION_END_TASK] = "end-task",
    };
    out->kind = lookup(action, names, sizeof(names) / sizeof(names[0]));
    if (out->kind != VELA_WINDOW_ACTION_UNKNOWN) {
        return;
    }
    if (vela_starts_with(action, "snap ")) {
        const char *cursor = action + 5;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!next_int(&cursor, &x0) || !next_int(&cursor, &y0) || !next_int(&cursor, &x1) || !next_int(&cursor, &y1)) {
            return;
        }
        if (x0 < 0 || y0 < 0 || x1 > 12 || y1 > 12 || x1 <= x0 || y1 <= y0) {
            return;
        }
        out->kind = VELA_WINDOW_ACTION_SNAP;
        out->snap_x0 = x0;
        out->snap_y0 = y0;
        out->snap_x1 = x1;
        out->snap_y1 = y1;
        char quiet[8] = "";
        if (next_token(&cursor, quiet, sizeof(quiet))) {
            out->quiet = strcmp(quiet, "quiet") == 0;
            if (out->quiet && next_token(&cursor, out->origin, sizeof(out->origin))) {
                out->has_origin = true;
            }
        }
    } else if (vela_starts_with(action, "move-to ")) {
        const char *p = action + 8;
        if (next_desktop(&p, &out->workspace, &out->workspace_id) && !*skip_ws(p)) {
            out->kind = VELA_WINDOW_ACTION_MOVE_TO;
        }
    }
}

static bool parse_window(const char *arguments, struct vela_window_args *out)
{
    *out = (struct vela_window_args) { 0 };
    const char *space = strchr(arguments, ' ');
    if (!space) {
        return false;
    }
    out->id = arguments;
    out->id_length = (size_t)(space - arguments);
    out->active = out->id_length == 6 && strncmp(out->id, "active", 6) == 0;
    out->action = space + 1;
    parse_window_action(out->action, &out->parsed_action);
    return true;
}

// ----------------------------------------------- test-touch and test-pen --

#define TEST_INPUT_WORDS 6

// Splits `text` at single spaces into at most TEST_INPUT_WORDS words of at
// most 31 characters: the number of words, or -1 if it doesn't fit.
static int test_input_words(const char *text, char words[TEST_INPUT_WORDS][VELA_TEST_INPUT_NAME])
{
    int count = 0;
    for (;;) {
        size_t length = strcspn(text, " ");
        if (length == 0 || length >= VELA_TEST_INPUT_NAME || count == TEST_INPUT_WORDS) {
            return -1;
        }
        memcpy(words[count], text, length);
        words[count][length] = '\0';
        ++count;
        if (!text[length]) {
            return count;
        }
        text += length + 1;
    }
}

static bool test_input_name(const char *name)
{
    for (const char *c = name; *c; ++c) {
        if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') {
            return false;
        }
    }
    return true;
}

bool vela_command_parse_test_output_add(const char *arguments, struct vela_test_output_add *out)
{
    *out = (struct vela_test_output_add) { 0 };
    int consumed = 0;
    if (!arguments || sscanf(arguments, "add %dx%d%n", &out->width, &out->height, &consumed) != 2 || out->width <= 0
        || out->height <= 0) {
        return false;
    }
    // From where the size ends, not from the first space: "add  1280x720"
    // has one before it.
    const char *rest = arguments + consumed;
    if (*rest == '@') {
        char *end = NULL;
        out->hz = strtod(rest + 1, &end);
        if (end == rest + 1 || !(out->hz > 0.0) || out->hz > 1000.0) {
            return false;
        }
        rest = end;
    }
    if (*rest && !isspace((unsigned char)*rest)) {
        return false; // "add 1280x720x3", "add 1280x720@60Hz"
    }
    char extra[2];
    int fields = sscanf(rest, " %63s %1s", out->name, extra);
    // Reserve the backend's generated names for unnamed outputs, including
    // ones plugged in later in the same session.
    return fields <= 1 && strncmp(out->name, "HEADLESS-", 9) != 0;
}

static bool test_input_number(const char *text, double min, double max, double *out)
{
    double value;
    if (!parse_double(text, &value) || value < min || value > max) {
        return false;
    }
    *out = value;
    return true;
}

static bool test_input_point(const char *x, const char *y, struct vela_test_input *out)
{
    return test_input_number(x, 0.0, 1.0, &out->x) && test_input_number(y, 0.0, 1.0, &out->y);
}

static bool test_input_finger(const char *text, struct vela_test_input *out)
{
    double id = 0.0;
    if (!test_input_number(text, 0.0, 63.0, &id) || id != floor(id)) {
        return false;
    }
    out->id = (int)id;
    return true;
}

static bool parse_test_touch(char words[TEST_INPUT_WORDS][VELA_TEST_INPUT_NAME], int count, struct vela_test_input *out)
{
    const char *verb = words[1];
    if (strcmp(verb, "remove") == 0 && count == 2) {
        out->verb = VELA_TEST_INPUT_REMOVE;
        return true;
    }
    if (strcmp(verb, "cancel") == 0 && count == 2) {
        out->verb = VELA_TEST_INPUT_CANCEL;
        return true;
    }
    if (strcmp(words[count - 1], "defer") == 0) {
        out->defer_frame = true;
        --count;
    }
    if (strcmp(verb, "up") == 0 && count == 3) {
        out->verb = VELA_TEST_INPUT_UP;
        return test_input_finger(words[2], out);
    }
    if ((strcmp(verb, "down") == 0 || strcmp(verb, "move") == 0) && count == 5) {
        out->verb = strcmp(verb, "down") == 0 ? VELA_TEST_INPUT_DOWN : VELA_TEST_INPUT_MOVE;
        return test_input_finger(words[2], out) && test_input_point(words[3], words[4], out);
    }
    return false;
}

static bool parse_test_pen(char words[TEST_INPUT_WORDS][VELA_TEST_INPUT_NAME], int count, struct vela_test_input *out)
{
    const char *verb = words[1];
    static const char *const bare[] = {
        [VELA_TEST_INPUT_REMOVE] = "remove",
        [VELA_TEST_INPUT_OUT] = "out",
        [VELA_TEST_INPUT_TIP] = "down",
        [VELA_TEST_INPUT_UP] = "up",
    };
    int match = lookup(verb, bare, sizeof(bare) / sizeof(bare[0]));
    if (match) {
        out->verb = match;
        return count == 2;
    }
    if ((strcmp(verb, "in") == 0 || strcmp(verb, "move") == 0) && count == 4) {
        out->verb = strcmp(verb, "in") == 0 ? VELA_TEST_INPUT_IN : VELA_TEST_INPUT_MOVE;
        return test_input_point(words[2], words[3], out);
    }
    if (strcmp(verb, "button") == 0 && count == 4) {
        // The barrel buttons, from the tip: BTN_STYLUS, BTN_STYLUS2,
        // BTN_STYLUS3 (linux/input-event-codes.h).
        static const uint32_t codes[] = { 0x14b, 0x14c, 0x149 };
        double number = 0.0;
        if (!test_input_number(words[2], 1.0, 3.0, &number) || number != floor(number)) {
            return false;
        }
        out->verb = VELA_TEST_INPUT_BUTTON;
        out->button = codes[(int)number - 1];
        out->pressed = strcmp(words[3], "pressed") == 0;
        return out->pressed || strcmp(words[3], "released") == 0;
    }
    if (strcmp(verb, "tool") == 0 && count == 3) {
        out->verb = VELA_TEST_INPUT_TOOL;
        out->eraser = strcmp(words[2], "eraser") == 0;
        return out->eraser || strcmp(words[2], "pen") == 0;
    }
    static const char *const axes[] = {
        [VELA_TEST_INPUT_PRESSURE] = "pressure",
        [VELA_TEST_INPUT_DISTANCE] = "distance",
        [VELA_TEST_INPUT_ROTATION] = "rotation",
    };
    if (count == 3) {
        int axis = lookup(verb, axes, sizeof(axes) / sizeof(axes[0]));
        if (!axis) {
            return false;
        }
        out->verb = axis;
        double max = axis == VELA_TEST_INPUT_ROTATION ? 360.0 : 1.0;
        return test_input_number(words[2], 0.0, max, &out->value);
    }
    if (strcmp(verb, "tilt") == 0 && count == 4) {
        out->verb = VELA_TEST_INPUT_TILT;
        return test_input_number(words[2], -90.0, 90.0, &out->x) && test_input_number(words[3], -90.0, 90.0, &out->y);
    }
    return false;
}

bool vela_command_parse_test_input(const char *arguments, bool pen, struct vela_test_input *out)
{
    *out = (struct vela_test_input) { .pen = pen };
    char words[TEST_INPUT_WORDS][VELA_TEST_INPUT_NAME];
    int count = arguments ? test_input_words(arguments, words) : -1;
    if (count < 2) {
        return false;
    }
    if (strcmp(words[0], "add") == 0) {
        out->verb = VELA_TEST_INPUT_ADD;
        out->internal = count == 3 && strcmp(words[2], "internal") == 0;
        snprintf(out->name, sizeof(out->name), "%s", words[1]);
        // "add" itself is no name: "test-touch add remove" would create a
        // device named "remove", and commands for "add" would create one.
        return test_input_name(out->name) && strcmp(out->name, "add") != 0 && (count == 2 || out->internal);
    }
    if (!test_input_name(words[0])) {
        return false;
    }
    snprintf(out->name, sizeof(out->name), "%s", words[0]);
    return pen ? parse_test_pen(words, count, out) : parse_test_touch(words, count, out);
}

// Only matched prefixes reach here. The argument can be empty, never NULL.
static bool parse_arguments(const char *arg, struct vela_command_parsed *out)
{
    switch (out->kind) {
    case VELA_CMD_CAFFEINE:
    case VELA_CMD_CAFFEINE_SET: return parse_caffeine(arg, &out->data.caffeine);
    case VELA_CMD_ALLOW_ACTIVATION: return parse_int(arg, &out->data.pid) && out->data.pid > 1;
    case VELA_CMD_MICA: return parse_mica(arg, &out->data.mica);
    case VELA_CMD_THEME: return parse_theme(arg, &out->data.theme);
    case VELA_CMD_BLUR_LOOK: return parse_blur_look(arg, &out->data.blur_look);
    case VELA_CMD_BRIGHTNESS: return parse_brightness(arg, &out->data.brightness);
    case VELA_CMD_WORKSPACE: return parse_workspace(arg, &out->data.workspace);
    case VELA_CMD_SWITCHER_PICK: return parse_int(arg, &out->data.index);
    case VELA_CMD_WINDOW: return parse_window(arg, &out->data.window);
    default: return false;
    }
}

enum vela_command_kind vela_command_parse_line(const char *line, struct vela_command_parsed *out)
{
    *out = (struct vela_command_parsed) { .kind = VELA_CMD_EMPTY, .valid = false };
    if (!line || !line[0]) {
        return out->kind;
    }
    out->test_only = vela_command_test_only(line);

    // A trailing space is part of each prefix. Match complete queries
    // (notably "caffeine status") before parsing structured arguments.
    static const struct {
        const char *name;
        enum vela_command_kind kind;
        enum { EXACT, TEXT, TOGGLE, FLAG, ARGS, TOUCH, PEN } match;
    } commands[] = {
        { "watch ", VELA_CMD_WATCH, TEXT },
        { "brightness-live ", VELA_CMD_BRIGHTNESS_LIVE, FLAG },
        { "test-title-line-box ", VELA_CMD_TEST_TITLE_LINE_BOX, FLAG },
        { "test-power ", VELA_CMD_TEST_POWER, FLAG },
        { "modifiers", VELA_CMD_QUERY_MODIFIERS, EXACT },
        { "workspaces", VELA_CMD_QUERY_WORKSPACES, EXACT },
        { "window-rects", VELA_CMD_QUERY_WINDOW_RECTS, EXACT },
        { "state", VELA_CMD_QUERY_STATE, EXACT },
        { "scanout-policy", VELA_CMD_QUERY_SCANOUT_POLICY, EXACT },
        { "brightness", VELA_CMD_QUERY_BRIGHTNESS, EXACT },
        { "lock-state", VELA_CMD_QUERY_LOCK_STATE, EXACT },
        { "caffeine status", VELA_CMD_QUERY_CAFFEINE_STATUS, EXACT },
        { "accessibility", VELA_CMD_QUERY_ACCESSIBILITY, EXACT },
        { "logout", VELA_CMD_LOGOUT, EXACT },
        { "paste", VELA_CMD_PASTE, EXACT },
        { "brightness-probe ", VELA_CMD_BRIGHTNESS_PROBE, TEXT },
        { "reload-cursor", VELA_CMD_RELOAD_CURSOR, EXACT },
        { "reload-icons", VELA_CMD_RELOAD_ICONS, EXACT },
        { "reload-font", VELA_CMD_RELOAD_FONT, EXACT },
        { "reload-config", VELA_CMD_RELOAD_CONFIG, EXACT },
        { "night-light ", VELA_CMD_NIGHT_LIGHT, TOGGLE },
        { "color-filter ", VELA_CMD_COLOR_FILTER, TOGGLE },
        { "magnifier ", VELA_CMD_MAGNIFIER, TOGGLE },
        { "sticky-keys ", VELA_CMD_STICKY_KEYS, TOGGLE },
        { "test-shell ", VELA_CMD_TEST_SHELL, TEXT },
        { "test-output ", VELA_CMD_TEST_OUTPUT, TEXT },
        { "lock", VELA_CMD_LOCK, EXACT },
        { "end-task ", VELA_CMD_END_TASK, TEXT },
        { "caffeine-set ", VELA_CMD_CAFFEINE_SET, ARGS },
        { "allow-activation ", VELA_CMD_ALLOW_ACTIVATION, ARGS },
        { "mica ", VELA_CMD_MICA, ARGS },
        { "theme ", VELA_CMD_THEME, ARGS },
        { "blur-look ", VELA_CMD_BLUR_LOOK, ARGS },
        { "brightness ", VELA_CMD_BRIGHTNESS, ARGS },
        { "workspace ", VELA_CMD_WORKSPACE, ARGS },
        { "caffeine ", VELA_CMD_CAFFEINE, ARGS },
        { "switcher-pick ", VELA_CMD_SWITCHER_PICK, ARGS },
        { "test-touch ", VELA_CMD_TEST_INPUT, TOUCH },
        { "test-pen ", VELA_CMD_TEST_INPUT, PEN },
        { "window ", VELA_CMD_WINDOW, ARGS },
    };
    static const char *const toggles[] = {
        [VELA_COMMAND_TOGGLE_ON] = "on",
        [VELA_COMMAND_TOGGLE_FLIP] = "toggle",
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        const char *name = commands[i].name;
        if (*name != *line) continue;
        if (commands[i].match == EXACT ? strcmp(line, name) != 0 : !vela_starts_with(line, name)) continue;
        const char *arg = line + strlen(name);
        if (commands[i].match == FLAG && strcmp(arg, "on") != 0 && strcmp(arg, "off") != 0) continue;
        out->kind = commands[i].kind;
        out->valid = true;
        switch (commands[i].match) {
        case EXACT: break;
        case FLAG: out->data.flag = strcmp(arg, "on") == 0; break;
        case TEXT: out->data.text = arg; break;
        case TOGGLE: out->data.toggle = lookup(arg, toggles, sizeof(toggles) / sizeof(toggles[0])); break;
        case ARGS: out->valid = parse_arguments(arg, out); break;
        case TOUCH:
        case PEN:
            out->valid = vela_command_parse_test_input(arg, commands[i].match == PEN, &out->data.test_input);
            break;
        }
        return out->kind;
    }
    out->kind = VELA_CMD_UNKNOWN;
    return out->kind;
}

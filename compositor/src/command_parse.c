// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "command_parse.h"

#include "security_policy.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool starts_with(const char *text, const char *prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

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
    if (!*p) {
        return false;
    }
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
    const char *p = skip_ws(*cursor);
    if (!*p) {
        return false;
    }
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

// Parse the next whitespace-delimited finite float.
static bool next_float(const char **cursor, float *out)
{
    const char *p = skip_ws(*cursor);
    if (!*p) {
        return false;
    }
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

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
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

bool vela_command_parse_color(const char *text, struct vela_command_color *color)
{
    if (!text || text[0] != '#' || strlen(text) != 7) {
        return false;
    }
    unsigned rgb = 0;
    for (int i = 1; i < 7; ++i) {
        const int digit = hex_digit(text[i]);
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

bool vela_command_parse_int(const char *text, int *out)
{
    if (!text) {
        return false;
    }
    const char *cursor = text;
    int value = 0;
    if (!next_int(&cursor, &value)) {
        return false;
    }
    if (*skip_ws(cursor) != '\0') {
        return false;
    }
    *out = value;
    return true;
}

enum vela_command_toggle vela_command_parse_toggle(const char *text)
{
    if (!text) {
        return VELA_COMMAND_TOGGLE_OFF;
    }
    if (strcmp(text, "toggle") == 0) {
        return VELA_COMMAND_TOGGLE_FLIP;
    }
    if (strcmp(text, "on") == 0) {
        return VELA_COMMAND_TOGGLE_ON;
    }
    return VELA_COMMAND_TOGGLE_OFF;
}

bool vela_command_parse_caffeine(const char *arg, struct vela_caffeine_request *out)
{
    *out = (struct vela_caffeine_request) { .action = VELA_CAFFEINE_INVALID, .minutes = 0.0 };
    if (!arg) {
        return false;
    }
    if (starts_with(arg, "on ")) {
        const char *value = arg + 3;
        char *end = NULL;
        errno = 0;
        const double minutes = strtod(value, &end);
        if (end == value || *end != '\0' || errno == ERANGE || !isfinite(minutes) || minutes <= 0.0
            || minutes > VELA_COMMAND_CAFFEINE_MAX_MINUTES) {
            return false;
        }
        out->action = VELA_CAFFEINE_ON_FOR;
        out->minutes = minutes;
        return true;
    }
    if (strcmp(arg, "on") == 0) {
        out->action = VELA_CAFFEINE_ON;
        return true;
    }
    if (strcmp(arg, "off") == 0) {
        out->action = VELA_CAFFEINE_OFF;
        return true;
    }
    if (strcmp(arg, "toggle") == 0) {
        out->action = VELA_CAFFEINE_TOGGLE;
        return true;
    }
    return false;
}

bool vela_command_parse_mica(const char *arguments, struct vela_mica_args *out)
{
    if (!arguments) {
        return false;
    }
    const char *cursor = arguments;
    char active_text[16];
    char inactive_text[16];
    struct vela_command_color active = { 0 };
    struct vela_command_color inactive = { 0 };
    if (!next_token(&cursor, active_text, sizeof(active_text))
        || !next_token(&cursor, inactive_text, sizeof(inactive_text)) || !vela_command_parse_color(active_text, &active)
        || !vela_command_parse_color(inactive_text, &inactive)) {
        return false;
    }
    out->active = active;
    out->inactive = inactive;
    return true;
}

bool vela_command_parse_theme(const char *arguments, struct vela_theme_args *out)
{
    *out = (struct vela_theme_args) { 0 };
    if (!arguments) {
        return false;
    }
    const char *cursor = arguments;
    char shell_mode[16];
    char app_mode[16];
    char accent_text[16];
    if (!next_token(&cursor, shell_mode, sizeof(shell_mode)) || !next_token(&cursor, app_mode, sizeof(app_mode))) {
        return false;
    }
    out->shell_light = strcmp(shell_mode, "light") == 0;
    out->apps_light = strcmp(app_mode, "light") == 0;
    if (next_token(&cursor, accent_text, sizeof(accent_text)) && vela_command_parse_color(accent_text, &out->accent)) {
        out->has_accent = true;
    }
    return true;
}

bool vela_command_parse_blur_look(const char *arguments, struct vela_blur_look_args *out)
{
    *out = (struct vela_blur_look_args) { 0 };
    if (!arguments) {
        return false;
    }
    const char *cursor = arguments;
    int glass = 0;
    if (!next_token(&cursor, out->scope, sizeof(out->scope)) || !next_float(&cursor, &out->saturation)
        || !next_float(&cursor, &out->strength) || !next_float(&cursor, &out->tint) || !next_int(&cursor, &glass)) {
        return false;
    }
    out->glass = glass != 0;
    return true;
}

bool vela_command_parse_workspace(const char *arguments, struct vela_workspace_args *out)
{
    *out = (struct vela_workspace_args) { .verb = VELA_WORKSPACE_INVALID, .a = -1, .b = -1 };
    if (!arguments) {
        return false;
    }
    const char *cursor = arguments;
    char verb[16];
    if (!next_token(&cursor, verb, sizeof(verb))) {
        return false;
    }
    const char *rest = skip_ws(cursor);
    if (strcmp(verb, "switch") == 0) {
        const char *p = rest;
        if (!next_int(&p, &out->a)) {
            return false;
        }
        out->verb = VELA_WORKSPACE_SWITCH;
        return true;
    }
    if (strcmp(verb, "new") == 0) {
        out->verb = VELA_WORKSPACE_NEW;
        out->switch_to_new = strcmp(rest, "switch") == 0;
        return true;
    }
    if (strcmp(verb, "close") == 0) {
        const char *p = rest;
        if (!next_int(&p, &out->a)) {
            return false;
        }
        out->verb = VELA_WORKSPACE_CLOSE;
        return true;
    }
    if (strcmp(verb, "rename") == 0) {
        const char *p = rest;
        if (!next_int(&p, &out->a)) {
            return false;
        }
        out->verb = VELA_WORKSPACE_RENAME;
        out->name = skip_ws(p);
        return true;
    }
    if (strcmp(verb, "move") == 0) {
        const char *p = rest;
        if (!next_int(&p, &out->a) || !next_int(&p, &out->b)) {
            return false;
        }
        out->verb = VELA_WORKSPACE_MOVE;
        return true;
    }
    return false;
}

bool vela_command_parse_brightness(const char *arguments, struct vela_brightness_args *out)
{
    *out = (struct vela_brightness_args) { 0 };
    if (!arguments) {
        return false;
    }
    const char *space = strrchr(arguments, ' ');
    if (!space || space == arguments || (size_t)(space - arguments) >= sizeof(out->output)) {
        return false;
    }
    char *end = NULL;
    errno = 0;
    const double value = strtod(space + 1, &end);
    if (end == space + 1 || *end != '\0' || errno == ERANGE || !isfinite(value)) {
        return false;
    }
    memcpy(out->output, arguments, (size_t)(space - arguments));
    out->output[space - arguments] = '\0';
    out->value = value;
    return true;
}

bool vela_command_parse_window_action(const char *action, struct vela_window_action_args *out)
{
    *out = (struct vela_window_action_args) { .kind = VELA_WINDOW_ACTION_UNKNOWN };
    if (!action) {
        return false;
    }
    if (strcmp(action, "activate") == 0) {
        out->kind = VELA_WINDOW_ACTION_ACTIVATE;
    } else if (strcmp(action, "restore") == 0) {
        out->kind = VELA_WINDOW_ACTION_RESTORE;
    } else if (strcmp(action, "minimize") == 0) {
        out->kind = VELA_WINDOW_ACTION_MINIMIZE;
    } else if (strcmp(action, "maximize") == 0) {
        out->kind = VELA_WINDOW_ACTION_MAXIMIZE;
    } else if (strcmp(action, "close") == 0) {
        out->kind = VELA_WINDOW_ACTION_CLOSE;
    } else if (strcmp(action, "move") == 0) {
        out->kind = VELA_WINDOW_ACTION_MOVE;
    } else if (strcmp(action, "resize") == 0) {
        out->kind = VELA_WINDOW_ACTION_RESIZE;
    } else if (strcmp(action, "snap-left") == 0) {
        out->kind = VELA_WINDOW_ACTION_SNAP_LEFT;
    } else if (strcmp(action, "snap-right") == 0) {
        out->kind = VELA_WINDOW_ACTION_SNAP_RIGHT;
    } else if (starts_with(action, "snap ")) {
        const char *cursor = action + 5;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!next_int(&cursor, &x0) || !next_int(&cursor, &y0) || !next_int(&cursor, &x1) || !next_int(&cursor, &y1)) {
            return false;
        }
        if (x0 < 0 || y0 < 0 || x1 > 12 || y1 > 12 || x1 <= x0 || y1 <= y0) {
            return false;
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
    } else if (strcmp(action, "activate-group") == 0) {
        out->kind = VELA_WINDOW_ACTION_ACTIVATE_GROUP;
    } else if (starts_with(action, "move-to ")) {
        int workspace = 0;
        if (!vela_command_parse_int(action + 8, &workspace)) {
            return false;
        }
        out->kind = VELA_WINDOW_ACTION_MOVE_TO;
        out->workspace = workspace;
    } else if (strcmp(action, "move-to-new") == 0) {
        out->kind = VELA_WINDOW_ACTION_MOVE_TO_NEW;
    } else if (strcmp(action, "sticky") == 0) {
        out->kind = VELA_WINDOW_ACTION_STICKY;
    } else if (strcmp(action, "unsticky") == 0) {
        out->kind = VELA_WINDOW_ACTION_UNSTICKY;
    } else if (strcmp(action, "app-sticky") == 0) {
        out->kind = VELA_WINDOW_ACTION_APP_STICKY;
    } else if (strcmp(action, "app-unsticky") == 0) {
        out->kind = VELA_WINDOW_ACTION_APP_UNSTICKY;
    } else if (strcmp(action, "end-task") == 0) {
        out->kind = VELA_WINDOW_ACTION_END_TASK;
    } else {
        return false;
    }
    return true;
}

bool vela_command_parse_window(const char *arguments, struct vela_window_args *out)
{
    *out = (struct vela_window_args) { 0 };
    if (!arguments) {
        return false;
    }
    const char *space = strchr(arguments, ' ');
    if (!space) {
        return false;
    }
    out->id = arguments;
    out->id_length = (size_t)(space - arguments);
    out->active = out->id_length == 6 && strncmp(out->id, "active", 6) == 0;
    out->action = space + 1;
    (void)vela_command_parse_window_action(out->action, &out->parsed_action);
    return true;
}

// ----------------------------------------------- test-touch and test-pen --

#define TEST_INPUT_WORDS 6

// Splits `text` at single spaces into at most TEST_INPUT_WORDS words of at
// most 31 characters: the number of words, or -1 if it doesn't fit.
static int test_input_words(const char *text, char words[TEST_INPUT_WORDS][VELA_TEST_INPUT_NAME])
{
    int count = 0;
    while (*text) {
        const char *end = strchr(text, ' ');
        size_t length = end ? (size_t)(end - text) : strlen(text);
        if (length == 0 || length >= VELA_TEST_INPUT_NAME || count == TEST_INPUT_WORDS) {
            return -1;
        }
        memcpy(words[count], text, length);
        words[count][length] = '\0';
        ++count;
        text += length;
        if (*text == ' ') {
            ++text;
            if (!*text) {
                return -1; // a trailing space
            }
        }
    }
    return count;
}

static bool test_input_name(const char *name)
{
    if (!*name) {
        return false;
    }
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
    char *end = NULL;
    errno = 0;
    double value = strtod(text, &end);
    if (end == text || *end || errno == ERANGE || !isfinite(value) || value < min || value > max) {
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
    static const struct {
        const char *word;
        enum vela_test_input_verb verb;
    } bare[] = {
        { "remove", VELA_TEST_INPUT_REMOVE },
        { "out", VELA_TEST_INPUT_OUT },
        { "down", VELA_TEST_INPUT_TIP },
        { "up", VELA_TEST_INPUT_UP },
    };
    for (size_t i = 0; i < sizeof(bare) / sizeof(bare[0]); ++i) {
        if (strcmp(verb, bare[i].word) == 0) {
            out->verb = bare[i].verb;
            return count == 2;
        }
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
    if (strcmp(verb, "pressure") == 0 && count == 3) {
        out->verb = VELA_TEST_INPUT_PRESSURE;
        return test_input_number(words[2], 0.0, 1.0, &out->value);
    }
    if (strcmp(verb, "distance") == 0 && count == 3) {
        out->verb = VELA_TEST_INPUT_DISTANCE;
        return test_input_number(words[2], 0.0, 1.0, &out->value);
    }
    if (strcmp(verb, "rotation") == 0 && count == 3) {
        out->verb = VELA_TEST_INPUT_ROTATION;
        return test_input_number(words[2], 0.0, 360.0, &out->value);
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

// ------------------------------------------------------------- app menus --

bool vela_dbus_name_valid(const char *name)
{
    if (!name || !name[0] || strlen(name) > 255) {
        return false;
    }
    // ":1.42" or "org.example.App": at least two elements, none empty; only a
    // unique name's may start with a digit.
    const bool unique = name[0] == ':';
    const char *element = unique ? name + 1 : name;
    int elements = 0;
    for (;;) {
        const size_t length = strcspn(element, ".");
        if (length == 0 || (!unique && isdigit((unsigned char)element[0]))) {
            return false;
        }
        for (size_t i = 0; i < length; ++i) {
            const unsigned char c = (unsigned char)element[i];
            if (c >= 0x80 || (!isalnum(c) && c != '_' && c != '-')) {
                return false;
            }
        }
        ++elements;
        if (!element[length]) {
            return elements >= 2;
        }
        element += length + 1;
    }
}

bool vela_dbus_path_valid(const char *path)
{
    if (!path || path[0] != '/' || strlen(path) > 255) {
        return false;
    }
    if (!path[1]) {
        return true;
    }
    for (const char *at = path; *at; ++at) {
        const unsigned char c = (unsigned char)*at;
        if (c == '/' ? at[1] == '/' || !at[1] : c >= 0x80 || (!isalnum(c) && c != '_')) {
            return false;
        }
    }
    return true;
}

// The label up to a space or the end of the line, decoded; `*text` moves past it.
static bool app_menu_label(const char **text, char out[VELA_APP_MENU_LABEL + 1])
{
    size_t used = 0;
    bool full = false;
    const char *at = *text;
    while (*at && *at != ' ') {
        // One whole character at a time: a cut label is still valid UTF-8.
        unsigned char bytes[4];
        size_t count = 0;
        size_t length = 0;
        do {
            if (!*at || *at == ' ') {
                return false; // cut within a character
            }
            if (*at == '%') {
                const int high = hex_digit(at[1]);
                const int low = high < 0 ? -1 : hex_digit(at[2]);
                if (low < 0) {
                    return false;
                }
                bytes[count++] = (unsigned char)(high << 4 | low);
                at += 3;
            } else {
                bytes[count++] = (unsigned char)*at++;
            }
            const unsigned char first = bytes[0];
            length = first < 0x80 ? 1 : first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : 2;
        } while (count < length);
        if (vela_utf8_char_length(bytes, count) != count) {
            return false;
        }
        // Control characters: C0, DEL and C1.
        if (bytes[0] < 0x20 || bytes[0] == 0x7f || (bytes[0] == 0xc2 && bytes[1] < 0xa0)) {
            continue;
        }
        full = full || used + count > VELA_APP_MENU_LABEL;
        if (!full) {
            memcpy(out + used, bytes, count);
            used += count;
        }
    }
    out[used] = '\0';
    *text = at;
    return true;
}

static bool app_menu_number(const char **text, int base, unsigned long max, char end, unsigned long *out)
{
    // strtoul would take spaces, a sign and "0x".
    size_t digits = 0;
    unsigned long value = 0;
    for (;; ++digits) {
        const int digit = hex_digit((*text)[digits]);
        if (digit < 0 || digit >= base) {
            break;
        }
        if (value > (max - (unsigned long)digit) / (unsigned long)base) {
            return false;
        }
        value = value * (unsigned long)base + (unsigned long)digit;
    }
    if (digits == 0 || (*text)[digits] != end) {
        return false;
    }
    *text += digits + (end ? 1 : 0);
    *out = value;
    return true;
}

// "<window> <serial>": `*rest` is what follows them, from the space on.
static bool app_menu_window(const char *arguments, const char **id, size_t *length, uint32_t *serial, const char **rest)
{
    if (!arguments) {
        return false;
    }
    *id = arguments;
    *length = strcspn(arguments, " ");
    if (*length == 0 || arguments[*length] != ' ') {
        return false;
    }
    const char *number = arguments + *length + 1;
    const char *end = number + strcspn(number, " ");
    unsigned long value = 0;
    if (!app_menu_number(&number, 10, UINT32_MAX, *end, &value)) {
        return false;
    }
    *serial = (uint32_t)value;
    *rest = end;
    return true;
}

bool vela_command_next_app_menu_item(const char **items, struct vela_app_menu_item *out)
{
    *out = (struct vela_app_menu_item) { 0 };
    const char *at = *items;
    if (!at || *at != ' ') {
        return false;
    }
    ++at;
    unsigned long id = 0;
    unsigned long key = 0;
    if (!app_menu_number(&at, 10, INT_MAX, ':', &id) || id == 0) {
        return false;
    }
    if ((at[0] != 'e' && at[0] != 'd') || at[1] != ':') {
        return false;
    }
    out->enabled = at[0] == 'e';
    at += 2;
    if (!app_menu_number(&at, 16, 0x10ffff, ':', &key) || !app_menu_label(&at, out->label)) {
        return false;
    }
    out->id = (int)id;
    out->access_key = (uint32_t)key;
    *items = at;
    return true;
}

bool vela_command_parse_app_menu(const char *arguments, struct vela_app_menu_args *out)
{
    *out = (struct vela_app_menu_args) { 0 };
    if (!app_menu_window(arguments, &out->id, &out->id_length, &out->serial, &out->items)) {
        return false;
    }
    const char *items = out->items;
    struct vela_app_menu_item item;
    while (vela_command_next_app_menu_item(&items, &item)) { }
    return !*items; // all or nothing
}

bool vela_command_parse_app_menu_active(const char *arguments, struct vela_app_menu_active_args *out)
{
    *out = (struct vela_app_menu_active_args) { .item = -1 };
    const char *rest = NULL;
    if (!app_menu_window(arguments, &out->id, &out->id_length, &out->serial, &rest) || *rest != ' ') {
        return false;
    }
    ++rest;
    unsigned long item = 0;
    if (strcmp(rest, "none") == 0) {
        return true;
    }
    if (!app_menu_number(&rest, 10, INT_MAX, '\0', &item)) {
        return false;
    }
    out->item = (int)item;
    return true;
}

static bool registration_window(const char **cursor, uint32_t *out)
{
    char word[16];
    const char *text = word;
    unsigned long window = 0;
    if (!next_token(cursor, word, sizeof(word)) || !app_menu_number(&text, 10, UINT32_MAX, '\0', &window)) {
        return false;
    }
    *out = (uint32_t)window;
    return true;
}

bool vela_command_parse_app_menu_register(const char *arguments, struct vela_app_menu_registration_args *out)
{
    *out = (struct vela_app_menu_registration_args) { 0 };
    const char *cursor = arguments;
    return cursor && registration_window(&cursor, &out->window) && next_int(&cursor, &out->pid) && out->pid >= 0
        && next_token(&cursor, out->service, sizeof(out->service)) && vela_dbus_name_valid(out->service)
        && next_token(&cursor, out->path, sizeof(out->path)) && vela_dbus_path_valid(out->path) && !*skip_ws(cursor);
}

bool vela_command_parse_app_menu_unregister(const char *arguments, struct vela_app_menu_registration_args *out)
{
    *out = (struct vela_app_menu_registration_args) { 0 };
    const char *cursor = arguments;
    return cursor && registration_window(&cursor, &out->window)
        && next_token(&cursor, out->service, sizeof(out->service)) && vela_dbus_name_valid(out->service)
        && !*skip_ws(cursor);
}

enum vela_command_kind vela_command_parse_line(const char *line, struct vela_command_parsed *out)
{
    *out = (struct vela_command_parsed) { .kind = VELA_CMD_EMPTY, .valid = false };
    if (!line || !line[0]) {
        return out->kind;
    }
    out->test_only = vela_command_test_only(line);

    if (starts_with(line, "watch ")) {
        out->kind = VELA_CMD_WATCH;
        out->data.text = line + 6;
        out->valid = true;
    } else if (strcmp(line, "brightness-live on") == 0 || strcmp(line, "brightness-live off") == 0) {
        out->kind = VELA_CMD_BRIGHTNESS_LIVE;
        out->data.flag = strcmp(line, "brightness-live on") == 0;
        out->valid = true;
    } else if (strcmp(line, "modifiers") == 0) {
        out->kind = VELA_CMD_QUERY_MODIFIERS;
        out->valid = true;
    } else if (strcmp(line, "workspaces") == 0) {
        out->kind = VELA_CMD_QUERY_WORKSPACES;
        out->valid = true;
    } else if (strcmp(line, "window-rects") == 0) {
        out->kind = VELA_CMD_QUERY_WINDOW_RECTS;
        out->valid = true;
    } else if (strcmp(line, "state") == 0) {
        out->kind = VELA_CMD_QUERY_STATE;
        out->valid = true;
    } else if (strcmp(line, "scanout-policy") == 0) {
        out->kind = VELA_CMD_QUERY_SCANOUT_POLICY;
        out->valid = true;
    } else if (strcmp(line, "brightness") == 0) {
        out->kind = VELA_CMD_QUERY_BRIGHTNESS;
        out->valid = true;
    } else if (strcmp(line, "lock-state") == 0) {
        out->kind = VELA_CMD_QUERY_LOCK_STATE;
        out->valid = true;
    } else if (strcmp(line, "caffeine status") == 0) {
        out->kind = VELA_CMD_QUERY_CAFFEINE_STATUS;
        out->valid = true;
    } else if (strcmp(line, "accessibility") == 0) {
        out->kind = VELA_CMD_QUERY_ACCESSIBILITY;
        out->valid = true;
    } else if (starts_with(line, "caffeine-set ")) {
        out->kind = VELA_CMD_CAFFEINE_SET;
        out->valid = vela_command_parse_caffeine(line + 13, &out->data.caffeine);
    } else if (starts_with(line, "allow-activation ")) {
        out->kind = VELA_CMD_ALLOW_ACTIVATION;
        out->valid = vela_command_parse_int(line + 17, &out->data.pid) && out->data.pid > 1;
    } else if (strcmp(line, "logout") == 0) {
        out->kind = VELA_CMD_LOGOUT;
        out->valid = true;
    } else if (starts_with(line, "mica ")) {
        out->kind = VELA_CMD_MICA;
        out->valid = vela_command_parse_mica(line + 5, &out->data.mica);
    } else if (starts_with(line, "theme ")) {
        out->kind = VELA_CMD_THEME;
        out->valid = vela_command_parse_theme(line + 6, &out->data.theme);
    } else if (starts_with(line, "blur-look ")) {
        out->kind = VELA_CMD_BLUR_LOOK;
        out->valid = vela_command_parse_blur_look(line + 10, &out->data.blur_look);
    } else if (strcmp(line, "paste") == 0) {
        out->kind = VELA_CMD_PASTE;
        out->valid = true;
    } else if (starts_with(line, "brightness-probe ")) {
        out->kind = VELA_CMD_BRIGHTNESS_PROBE;
        out->data.text = line + 17;
        out->valid = true;
    } else if (starts_with(line, "brightness ")) {
        out->kind = VELA_CMD_BRIGHTNESS;
        out->valid = vela_command_parse_brightness(line + 11, &out->data.brightness);
    } else if (strcmp(line, "reload-cursor") == 0) {
        out->kind = VELA_CMD_RELOAD_CURSOR;
        out->valid = true;
    } else if (strcmp(line, "reload-icons") == 0) {
        out->kind = VELA_CMD_RELOAD_ICONS;
        out->valid = true;
    } else if (strcmp(line, "reload-font") == 0) {
        out->kind = VELA_CMD_RELOAD_FONT;
        out->valid = true;
    } else if (starts_with(line, "workspace ")) {
        out->kind = VELA_CMD_WORKSPACE;
        out->valid = vela_command_parse_workspace(line + 10, &out->data.workspace);
    } else if (strcmp(line, "reload-config") == 0) {
        out->kind = VELA_CMD_RELOAD_CONFIG;
        out->valid = true;
    } else if (starts_with(line, "night-light ")) {
        out->kind = VELA_CMD_NIGHT_LIGHT;
        out->data.toggle = vela_command_parse_toggle(line + 12);
        out->valid = true;
    } else if (starts_with(line, "color-filter ")) {
        out->kind = VELA_CMD_COLOR_FILTER;
        out->data.toggle = vela_command_parse_toggle(line + 13);
        out->valid = true;
    } else if (starts_with(line, "magnifier ")) {
        out->kind = VELA_CMD_MAGNIFIER;
        out->data.toggle = vela_command_parse_toggle(line + 10);
        out->valid = true;
    } else if (starts_with(line, "sticky-keys ")) {
        out->kind = VELA_CMD_STICKY_KEYS;
        out->data.toggle = vela_command_parse_toggle(line + 12);
        out->valid = true;
    } else if (starts_with(line, "caffeine ")) {
        out->kind = VELA_CMD_CAFFEINE;
        out->valid = vela_command_parse_caffeine(line + 9, &out->data.caffeine);
    } else if (starts_with(line, "switcher-pick ")) {
        out->kind = VELA_CMD_SWITCHER_PICK;
        out->valid = vela_command_parse_int(line + 14, &out->data.index);
    } else if (starts_with(line, "test-shell ")) {
        out->kind = VELA_CMD_TEST_SHELL;
        out->data.text = line + 11;
        out->valid = true;
    } else if (starts_with(line, "test-output ")) {
        out->kind = VELA_CMD_TEST_OUTPUT;
        out->data.text = line + 12;
        out->valid = true;
    } else if (starts_with(line, "test-touch ") || starts_with(line, "test-pen ")) {
        const bool pen = starts_with(line, "test-pen ");
        out->kind = VELA_CMD_TEST_INPUT;
        out->valid = vela_command_parse_test_input(line + (pen ? 9 : 11), pen, &out->data.test_input);
    } else if (strcmp(line, "test-title-line-box on") == 0 || strcmp(line, "test-title-line-box off") == 0) {
        out->kind = VELA_CMD_TEST_TITLE_LINE_BOX;
        out->data.flag = strcmp(line, "test-title-line-box on") == 0;
        out->valid = true;
    } else if (strcmp(line, "test-power off") == 0 || strcmp(line, "test-power on") == 0) {
        out->kind = VELA_CMD_TEST_POWER;
        out->data.flag = strcmp(line, "test-power on") == 0;
        out->valid = true;
    } else if (strcmp(line, "lock") == 0) {
        out->kind = VELA_CMD_LOCK;
        out->valid = true;
    } else if (starts_with(line, "window ")) {
        out->kind = VELA_CMD_WINDOW;
        out->valid = vela_command_parse_window(line + 7, &out->data.window);
    } else if (starts_with(line, "app-menu ")) {
        out->kind = VELA_CMD_APP_MENU;
        out->valid = vela_command_parse_app_menu(line + 9, &out->data.app_menu);
    } else if (starts_with(line, "app-menu-active ")) {
        out->kind = VELA_CMD_APP_MENU_ACTIVE;
        out->valid = vela_command_parse_app_menu_active(line + 16, &out->data.app_menu_active);
    } else if (strcmp(line, "app-menu-registrar") == 0) {
        out->kind = VELA_CMD_APP_MENU_REGISTRAR;
        out->valid = true;
    } else if (starts_with(line, "app-menu-register ")) {
        out->kind = VELA_CMD_APP_MENU_REGISTER;
        out->valid = vela_command_parse_app_menu_register(line + 18, &out->data.app_menu_registration);
    } else if (starts_with(line, "app-menu-unregister ")) {
        out->kind = VELA_CMD_APP_MENU_UNREGISTER;
        out->valid = vela_command_parse_app_menu_unregister(line + 20, &out->data.app_menu_registration);
    } else if (starts_with(line, "end-task ")) {
        out->kind = VELA_CMD_END_TASK;
        out->data.text = line + 9;
        out->valid = true;
    } else {
        out->kind = VELA_CMD_UNKNOWN;
    }
    return out->kind;
}

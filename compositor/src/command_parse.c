// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "command_parse.h"

#include "security_policy.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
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
        if (!next_desktop(&p, &out->a, &out->id) || (out->id && *skip_ws(p))) {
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
        if (!next_desktop(&p, &out->a, &out->id) || (out->id && *skip_ws(p))) {
            return false;
        }
        out->verb = VELA_WORKSPACE_CLOSE;
        return true;
    }
    if (strcmp(verb, "rename") == 0) {
        const char *p = rest;
        if (!next_desktop(&p, &out->a, &out->id)) {
            return false;
        }
        out->verb = VELA_WORKSPACE_RENAME;
        out->name = skip_ws(p);
        return true;
    }
    if (strcmp(verb, "move") == 0) {
        const char *p = rest;
        if (!next_desktop(&p, &out->a, &out->id)) {
            return false;
        }
        if (out->id) {
            char direction[8];
            if (!next_token(&p, direction, sizeof(direction)) || *skip_ws(p)) {
                return false;
            }
            if (strcmp(direction, "left") == 0) {
                out->b = -1;
            } else if (strcmp(direction, "right") == 0) {
                out->b = 1;
            } else {
                return false;
            }
        } else if (!next_int(&p, &out->b)) {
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
        const char *p = action + 8;
        if (!next_desktop(&p, &out->workspace, &out->workspace_id) || *skip_ws(p)) {
            return false;
        }
        out->kind = VELA_WINDOW_ACTION_MOVE_TO;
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
    } else if (starts_with(line, "end-task ")) {
        out->kind = VELA_CMD_END_TASK;
        out->data.text = line + 9;
        out->valid = true;
    } else {
        out->kind = VELA_CMD_UNKNOWN;
    }
    return out->kind;
}

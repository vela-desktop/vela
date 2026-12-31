// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The compositor's Unix IPC command parser and line framer
// (compositor/src/command_parse.c): arbitrary byte streams split into lines
// with embedded-NUL rejection, plus direct parsing of every command verb and
// argument shape.

#include "command_parse.h"
#include "fuzz.h"
#include "security_policy.h"

#include <math.h>
#include <string.h>

static void check_color(struct vela_command_color c)
{
    if (!isfinite(c.r) || !isfinite(c.g) || !isfinite(c.b) || !isfinite(c.a) || c.r < 0.0f || c.r > 1.0f || c.g < 0.0f
        || c.g > 1.0f || c.b < 0.0f || c.b > 1.0f || c.a != 1.0f) {
        __builtin_trap();
    }
}

static void check_line(const char *line)
{
    const size_t len = strlen(line);
    struct vela_command_parsed parsed;
    const enum vela_command_kind kind = vela_command_parse_line(line, &parsed);
    if (parsed.test_only != vela_command_test_only(line)) {
        __builtin_trap();
    }
    if ((kind == VELA_CMD_TEST_SHELL || kind == VELA_CMD_TEST_OUTPUT || kind == VELA_CMD_TEST_TITLE_LINE_BOX
            || kind == VELA_CMD_TEST_POWER)
        && !parsed.test_only) {
        __builtin_trap();
    }
    if (!parsed.valid) {
        return;
    }
    switch (kind) {
    case VELA_CMD_MICA:
        check_color(parsed.data.mica.active);
        check_color(parsed.data.mica.inactive);
        break;
    case VELA_CMD_THEME:
        if (parsed.data.theme.has_accent) {
            check_color(parsed.data.theme.accent);
        }
        break;
    case VELA_CMD_BLUR_LOOK:
        if (!parsed.data.blur_look.scope[0]
            || strnlen(parsed.data.blur_look.scope, sizeof(parsed.data.blur_look.scope))
                >= sizeof(parsed.data.blur_look.scope)
            || !isfinite(parsed.data.blur_look.saturation) || !isfinite(parsed.data.blur_look.strength)
            || !isfinite(parsed.data.blur_look.tint)) {
            __builtin_trap();
        }
        break;
    case VELA_CMD_BRIGHTNESS:
        if (!parsed.data.brightness.output[0]
            || strnlen(parsed.data.brightness.output, sizeof(parsed.data.brightness.output))
                >= sizeof(parsed.data.brightness.output)
            || !isfinite(parsed.data.brightness.value)) {
            __builtin_trap();
        }
        break;
    case VELA_CMD_CAFFEINE:
    case VELA_CMD_CAFFEINE_SET:
        if (parsed.data.caffeine.action == VELA_CAFFEINE_ON_FOR
            && (!isfinite(parsed.data.caffeine.minutes) || parsed.data.caffeine.minutes <= 0.0
                || parsed.data.caffeine.minutes > VELA_COMMAND_CAFFEINE_MAX_MINUTES)) {
            __builtin_trap();
        }
        break;
    case VELA_CMD_WORKSPACE:
        if (parsed.data.workspace.verb == VELA_WORKSPACE_RENAME
            && (parsed.data.workspace.name < line || parsed.data.workspace.name > line + len)) {
            __builtin_trap();
        }
        break;
    case VELA_CMD_APP_MENU: {
        // A valid line is items to its end, with labels that fit.
        const char *items = parsed.data.app_menu.items;
        struct vela_app_menu_item item;
        while (vela_command_next_app_menu_item(&items, &item)) {
            if (item.id <= 0 || strnlen(item.label, sizeof(item.label)) > VELA_APP_MENU_LABEL) {
                __builtin_trap();
            }
        }
        if (*items) {
            __builtin_trap();
        }
        break;
    }
    case VELA_CMD_WINDOW: {
        const struct vela_window_args *w = &parsed.data.window;
        if (w->id < line || w->id + w->id_length > line + len || w->action < line || w->action > line + len) {
            __builtin_trap();
        }
        if (w->parsed_action.kind == VELA_WINDOW_ACTION_SNAP) {
            const struct vela_window_action_args *a = &w->parsed_action;
            if (a->snap_x0 < 0 || a->snap_y0 < 0 || a->snap_x1 > 12 || a->snap_y1 > 12 || a->snap_x1 <= a->snap_x0
                || a->snap_y1 <= a->snap_y0 || strnlen(a->origin, sizeof(a->origin)) >= sizeof(a->origin)) {
                __builtin_trap();
            }
        }
        break;
    }
    default: break;
    }
}

static void feed_stream(const uint8_t *data, size_t size, size_t chunk_size)
{
    char buffer[VELA_COMMAND_MAX_LINE];
    size_t length = 0;
    size_t offset = 0;
    while (offset < size) {
        size_t take = size - offset;
        if (take > chunk_size) {
            take = chunk_size;
        }
        if (take > sizeof(buffer) - length) {
            take = sizeof(buffer) - length;
        }
        memcpy(buffer + length, data + offset, take);
        length += take;
        offset += take;

        size_t used = 0;
        for (;;) {
            const char *line = NULL;
            const enum vela_command_line_status status = vela_command_next_line(buffer, length, &used, &line);
            if (status == VELA_COMMAND_LINE_NEED_MORE) {
                break;
            }
            if (status == VELA_COMMAND_LINE_OK) {
                check_line(line);
            }
        }
        length -= used;
        memmove(buffer, buffer + used, length);
        if (!used && length == sizeof(buffer)) {
            // Production closes connections whose single line fills MAX_LINE.
            break;
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    // 1. Direct single-line parse (with NUL terminator).
    char single[VELA_COMMAND_MAX_LINE + 1];
    const size_t copy = size < VELA_COMMAND_MAX_LINE ? size : VELA_COMMAND_MAX_LINE;
    memcpy(single, data, copy);
    single[copy] = '\0';
    check_line(single);

    // 2. Stream framing: full chunks and small fragmented reads.
    if (size > 0) {
        feed_stream(data, size, VELA_COMMAND_MAX_LINE);
        feed_stream(data, size, 1u + (size_t)(data[0] % 31u));
    }
    return 0;
}

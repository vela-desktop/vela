// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "lines.h"

#include "../../common/brightness_protocol.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// "<word> on|off" (or the two given words).
static bool parse_switch(const char *rest, const char *yes, const char *no, bool *on)
{
    if (strcmp(rest, yes) == 0) {
        *on = true;
    } else if (strcmp(rest, no) == 0) {
        *on = false;
    } else {
        return false;
    }
    return true;
}

struct vela_command vela_parse_command(const char *line)
{
    struct vela_command command = { .kind = VELA_COMMAND_INVALID };
    const char *rest;
    if (strcmp(line, "probe") == 0) {
        command.kind = VELA_COMMAND_PROBE;
    } else if ((rest = brightness_after(line, "sample")) || (rest = brightness_after(line, "cancel"))) {
        uint64_t seq;
        if (brightness_parse_u64(&rest, UINT64_MAX, &seq) && seq > 0 && *rest == '\0') {
            command.kind = line[0] == 's' ? VELA_COMMAND_SAMPLE : VELA_COMMAND_CANCEL;
            command.seq = seq;
        }
    } else if ((rest = brightness_after(line, "set"))) {
        uint64_t seq, value;
        if (brightness_parse_u64(&rest, UINT64_MAX, &seq) && seq > 0 && *rest++ == ' '
            && brightness_parse_u64(&rest, UINT32_MAX, &value) && *rest == '\0') {
            command.kind = VELA_COMMAND_SET;
            command.seq = seq;
            command.value = (uint32_t)value;
        }
    } else if ((rest = brightness_after(line, "live"))) {
        if (parse_switch(rest, "on", "off", &command.on)) {
            command.kind = VELA_COMMAND_LIVE;
        }
    } else if ((rest = brightness_after(line, "power"))) {
        if (parse_switch(rest, "on", "off", &command.on)) {
            command.kind = VELA_COMMAND_POWER;
        }
    } else if ((rest = brightness_after(line, "session"))) {
        if (parse_switch(rest, "active", "inactive", &command.on)) {
            command.kind = VELA_COMMAND_SESSION;
        }
    }
    return command;
}

size_t vela_format_event(char *out, size_t size, const struct vela_event *event)
{
    int length = 0;
    switch (event->kind) {
    case VELA_EVENT_STATE:
        if (event->state == VELA_STATE_READY) {
            length = snprintf(out, size, "state ready %u %u\n", event->value, event->max);
        } else {
            length = snprintf(out, size, "state %s\n", vela_state_name(event->state));
        }
        break;
    case VELA_EVENT_VALUE:
        length = snprintf(out, size, "value %" PRIu64 " %u\n", event->seq, event->value);
        break;
    case VELA_EVENT_REFUSED:
        length = snprintf(out, size, "refused %" PRIu64 " %u\n", event->seq, event->value);
        break;
    }
    return length < 0 ? 0 : (size_t)length < size ? (size_t)length : size - 1;
}

void vela_line_reader_feed(struct vela_line_reader *reader, const char *bytes, size_t length,
    void (*line)(void *data, const char *line), void *data)
{
    for (size_t i = 0; i < length; ++i) {
        char c = bytes[i];
        if (c == '\n') {
            if (!reader->overlong) {
                reader->buffer[reader->length] = '\0';
                line(data, reader->buffer);
            }
            reader->length = 0;
            reader->overlong = false;
        } else if (reader->length == VELA_LINE_MAX) {
            reader->overlong = true;
        } else if (!reader->overlong) {
            reader->buffer[reader->length++] = c;
        }
    }
}

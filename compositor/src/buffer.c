// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "buffer.h"
#include "alloc/alloc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void reserve(struct vela_buffer *buffer, size_t more)
{
    // Overflow aborts here instead of wrapping to a small size.
    size_t needed = vela_size_add(vela_size_add(buffer->length, more), 1);
    buffer->data = vela_grow(buffer->data, &buffer->capacity, needed, 1);
}

void vela_buffer_finish(struct vela_buffer *buffer)
{
    free(buffer->data);
    *buffer = (struct vela_buffer) { 0 };
}

static void append_bytes(struct vela_buffer *buffer, const void *bytes, size_t length)
{
    reserve(buffer, length);
    memcpy(buffer->data + buffer->length, bytes, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
}

void vela_buffer_append(struct vela_buffer *buffer, const char *text)
{
    append_bytes(buffer, text, strlen(text));
}

void vela_buffer_appendf(struct vela_buffer *buffer, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int length = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if (length < 0) {
        return;
    }
    reserve(buffer, (size_t)length);
    va_start(args, format);
    vsnprintf(buffer->data + buffer->length, (size_t)length + 1, format, args);
    va_end(args);
    buffer->length += (size_t)length;
}

size_t vela_utf8_char_length(const unsigned char *s, size_t remaining)
{
    if (!remaining) return 0;
    unsigned char b0 = s[0];
    if (b0 < 0x80) {
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        return remaining >= 2 && (s[1] & 0xC0) == 0x80 ? 2 : 0;
    }
    // Reject overlong sequences, surrogates and code points above U+10FFFF.
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (remaining < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) {
            return 0;
        }
        if ((b0 == 0xE0 && s[1] < 0xA0) || (b0 == 0xED && s[1] >= 0xA0)) {
            return 0;
        }
        return 3;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (remaining < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) {
            return 0;
        }
        if ((b0 == 0xF0 && s[1] < 0x90) || (b0 == 0xF4 && s[1] > 0x8F)) {
            return 0;
        }
        return 4;
    }
    return 0;
}

void vela_buffer_append_json(struct vela_buffer *buffer, const char *text)
{
    static const char escapes[][3] = {
        ['"'] = "\\\"",
        ['\\'] = "\\\\",
        ['\b'] = "\\b",
        ['\f'] = "\\f",
        ['\n'] = "\\n",
        ['\r'] = "\\r",
        ['\t'] = "\\t",
    };
    vela_buffer_append(buffer, "\"");
    const unsigned char *s = (const unsigned char *)text;
    size_t remaining = text ? strlen(text) : 0;
    while (remaining > 0) {
        size_t used = 1;
        if (*s < sizeof(escapes) / sizeof(escapes[0]) && escapes[*s][0]) {
            vela_buffer_append(buffer, escapes[*s]);
        } else if (*s < 0x20) {
            vela_buffer_appendf(buffer, "\\u%04x", (unsigned)*s);
        } else {
            size_t len = vela_utf8_char_length(s, remaining);
            if (len) {
                append_bytes(buffer, s, len);
                used = len;
            } else {
                // One replacement character per invalid byte.
                vela_buffer_append(buffer, "\xEF\xBF\xBD");
            }
        }
        s += used;
        remaining -= used;
    }
    vela_buffer_append(buffer, "\"");
}

const char *vela_buffer_text(const struct vela_buffer *buffer)
{
    return buffer->data ? buffer->data : "";
}

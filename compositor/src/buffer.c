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

void vela_buffer_append(struct vela_buffer *buffer, const char *text)
{
    size_t length = strlen(text);
    reserve(buffer, length);
    memcpy(buffer->data + buffer->length, text, length + 1);
    buffer->length += length;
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

static size_t utf8_valid_length(const unsigned char *s, size_t remaining)
{
    unsigned char b0 = s[0];
    if (b0 < 0x80) {
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (remaining >= 2 && (s[1] & 0xC0) == 0x80) {
            return 2;
        }
        return 0;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (remaining < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) {
            return 0;
        }
        if (b0 == 0xE0 && s[1] < 0xA0) {
            return 0; // overlong
        }
        if (b0 == 0xED && s[1] >= 0xA0) {
            return 0; // UTF-16 surrogate
        }
        return 3;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (remaining < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) {
            return 0;
        }
        if (b0 == 0xF0 && s[1] < 0x90) {
            return 0; // overlong
        }
        if (b0 == 0xF4 && s[1] > 0x8F) {
            return 0; // above U+10FFFF
        }
        return 4;
    }
    return 0;
}

void vela_buffer_append_json(struct vela_buffer *buffer, const char *text)
{
    if (!text) {
        vela_buffer_append(buffer, "\"\"");
        return;
    }
    vela_buffer_append(buffer, "\"");
    const unsigned char *s = (const unsigned char *)text;
    size_t remaining = strlen(text);
    while (remaining > 0) {
        switch (*s) {
        case '"':
            vela_buffer_append(buffer, "\\\"");
            ++s;
            --remaining;
            break;
        case '\\':
            vela_buffer_append(buffer, "\\\\");
            ++s;
            --remaining;
            break;
        case '\b':
            vela_buffer_append(buffer, "\\b");
            ++s;
            --remaining;
            break;
        case '\f':
            vela_buffer_append(buffer, "\\f");
            ++s;
            --remaining;
            break;
        case '\n':
            vela_buffer_append(buffer, "\\n");
            ++s;
            --remaining;
            break;
        case '\r':
            vela_buffer_append(buffer, "\\r");
            ++s;
            --remaining;
            break;
        case '\t':
            vela_buffer_append(buffer, "\\t");
            ++s;
            --remaining;
            break;
        default:
            if (*s < 0x20) {
                vela_buffer_appendf(buffer, "\\u%04x", (unsigned)*s);
                ++s;
                --remaining;
            } else if (*s < 0x80) {
                char one[2] = { (char)*s, '\0' };
                vela_buffer_append(buffer, one);
                ++s;
                --remaining;
            } else {
                size_t len = utf8_valid_length(s, remaining);
                if (len > 0) {
                    char seq[5];
                    memcpy(seq, s, len);
                    seq[len] = '\0';
                    vela_buffer_append(buffer, seq);
                    s += len;
                    remaining -= len;
                } else {
                    // Replace invalid UTF-8 byte with U+FFFD so JSON parsers
                    // never reject the whole message.
                    vela_buffer_append(buffer, "\xEF\xBF\xBD");
                    ++s;
                    --remaining;
                }
            }
        }
    }
    vela_buffer_append(buffer, "\"");
}

const char *vela_buffer_text(const struct vela_buffer *buffer)
{
    return buffer->data ? buffer->data : "";
}

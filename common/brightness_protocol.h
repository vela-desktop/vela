// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Digits only, no sign, no overflow; `*text` moves past them.
static inline bool brightness_parse_u64(const char** text, uint64_t max, uint64_t* out)
{
    const char* c = *text;
    if (*c < '0' || *c > '9') {
        return false;
    }
    uint64_t n = 0;
    for (; *c >= '0' && *c <= '9'; ++c) {
        uint64_t digit = (uint64_t)(*c - '0');
        if (digit > max || n > (max - digit) / 10) {
            return false;
        }
        n = n * 10 + digit;
    }
    *text = c;
    *out = n;
    return true;
}

// "<a> <b>" with nothing after. The second value is always a display level.
static inline bool brightness_parse_pair(const char* text, uint64_t max_a, uint64_t* a, uint64_t* b)
{
    if (!brightness_parse_u64(&text, max_a, a) || *text != ' ') {
        return false;
    }
    ++text;
    return brightness_parse_u64(&text, UINT32_MAX, b) && *text == '\0';
}

static inline const char* brightness_after(const char* line, const char* word)
{
    size_t length = strlen(word);
    return strncmp(line, word, length) == 0 && line[length] == ' ' ? line + length + 1 : NULL;
}

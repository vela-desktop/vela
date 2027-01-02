// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "util.h"
#include "alloc/alloc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned long vela_region_failures;

int64_t vela_timespec_ns(const struct timespec *t)
{
    return (int64_t)t->tv_sec * VELA_NS_PER_SEC + t->tv_nsec;
}

int64_t vela_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return vela_timespec_ns(&t);
}

struct timespec vela_ns_timespec(int64_t ns)
{
    struct timespec t = { .tv_sec = (time_t)(ns / VELA_NS_PER_SEC), .tv_nsec = (long)(ns % VELA_NS_PER_SEC) };
    return t;
}

bool vela_env_flag(const char *name)
{
    const char *value = getenv(name);
    return value && *value && strcmp(value, "0") != 0;
}

bool vela_env_off(const char *name)
{
    const char *value = getenv(name);
    return value && strcmp(value, "0") == 0;
}

bool vela_env_one(const char *name)
{
    const char *value = getenv(name);
    return value && strcmp(value, "1") == 0;
}

int vela_env_int(const char *name, int fallback)
{
    const char *value = getenv(name);
    return value && *value ? atoi(value) : fallback;
}

bool vela_format(char *out, size_t size, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out, size, format, args);
    va_end(args);
    return n >= 0 && (size_t)n < size;
}

bool vela_desktop_names(const char *current, char *out, size_t size)
{
    size_t length = 0;
    out[0] = '\0';
    for (const char *name = current; name && *name;) {
        size_t n = strcspn(name, ";:");
        if (n > 0) {
            int written = snprintf(out + length, size - length, "%s%.*s", length ? ":" : "", (int)n, name);
            if (written < 0 || (size_t)written >= size - length) {
                return false;
            }
            length += (size_t)written;
        }
        name += n;
        name += *name ? 1 : 0;
    }
    return true;
}

bool vela_strings_contains(const struct vela_strings *list, const char *text)
{
    for (int i = 0; i < list->count; ++i) {
        if (strcmp(list->items[i], text) == 0) return true;
    }
    return false;
}

void vela_strings_take(struct vela_strings *list, char *text)
{
    list->items = vela_grow(list->items, &list->capacity, list->count + 1, sizeof(*list->items));
    list->items[list->count++] = text;
}

void vela_strings_push(struct vela_strings *list, const char *text)
{
    vela_strings_take(list, vela_strdup(text));
}

void vela_strings_split(struct vela_strings *list, const char *text, char separator, bool deduplicate)
{
    while (*text) {
        const char *end = strchr(text, separator);
        size_t length = end ? (size_t)(end - text) : strlen(text);
        if (length) {
            char *item = vela_strndup(text, length);
            if (deduplicate && vela_strings_contains(list, item)) {
                free(item);
            } else {
                vela_strings_take(list, item);
            }
        }
        if (!end) break;
        text = end + 1;
    }
}

void vela_strings_free(struct vela_strings *list)
{
    for (int i = 0; i < list->count; ++i) free(list->items[i]);
    free(list->items);
    *list = (struct vela_strings) { 0 };
}

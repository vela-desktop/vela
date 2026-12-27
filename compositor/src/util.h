// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_UTIL_H
#define VELA_UTIL_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define VELA_NS_PER_MS INT64_C(1000000)
#define VELA_NS_PER_SEC INT64_C(1000000000)

int64_t vela_timespec_ns(const struct timespec *t);
// CLOCK_MONOTONIC, in nanoseconds.
int64_t vela_now_ns(void);
struct timespec vela_ns_timespec(int64_t ns);

// Region operations that failed, out of memory, since the process
// started. A failure leaves a broken destination,
// and every later operation that reads it fails too: damage that went
// through a failed operation is unknown, so the frame path compares this
// counter before and after its work and redraws whole output buffers
// instead (docs/memory-allocation-policy.md, "Design for (4)").
extern unsigned long vela_region_failures;
// Records a failed operation, including imports and exports to wlroots.
static inline bool vela_region_ok(int ok)
{
    if (!ok) {
        ++vela_region_failures;
    }
    return ok != 0;
}

// The variable is set, not empty and not "0" (VELA_STATS=1).
bool vela_env_flag(const char *name);
// The variable is exactly "0": turns off something that is usually on
// (VELA_SCANOUT=0).
bool vela_env_off(const char *name);
// The variable starts with "1" (the VELA_DEBUG_*=1 diagnostics).
bool vela_env_one(const char *name);
// An integer, or `fallback` if the variable is missing or empty.
int vela_env_int(const char *name, int fallback);

// snprintf that tells whether the text fits: false if it was cut (a cut path
// must not be used).
bool vela_format(char *out, size_t size, const char *format, ...) __attribute__((format(printf, 3, 4)));

// The desktop names of XDG_CURRENT_DESKTOP separated by ':' as apps expect
// ("Vela;KDE;" becomes "Vela:KDE": Plasma Login copies DesktopNames from the
// .desktop file as it is). false if it doesn't fit in `size`.
bool vela_desktop_names(const char *current, char *out, size_t size);

// An ordered list owning its strings. Start from { 0 }. Push copies the
// string, take transfers ownership. Split skips empty entries.
struct vela_strings {
    char **items;
    int count;
    int capacity;
};

bool vela_strings_contains(const struct vela_strings *list, const char *text);
void vela_strings_take(struct vela_strings *list, char *text);
void vela_strings_push(struct vela_strings *list, const char *text);
void vela_strings_split(struct vela_strings *list, const char *text, char separator, bool deduplicate);
void vela_strings_free(struct vela_strings *list);

static inline int vela_min(int a, int b) { return a < b ? a : b; }
static inline int vela_max(int a, int b) { return a > b ? a : b; }
static inline int vela_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline double vela_clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float vela_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline int vela_saturate_int(int64_t value)
{
    return value < INT_MIN ? INT_MIN : value > INT_MAX ? INT_MAX : (int)value;
}

static inline uint32_t vela_now_msec(void)
{
    return (uint32_t)(vela_now_ns() / VELA_NS_PER_MS);
}

static inline bool vela_starts_with(const char *text, const char *prefix)
{
    for (; *prefix; ++prefix, ++text) {
        if (*text != *prefix) return false;
    }
    return true;
}

static inline int vela_hex_digit(char c)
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

#endif

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fake.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// As the Mi returned it on 2026-10-17, always the same (§3).
const uint8_t vela_fake_mi_block[VELA_DDC_REPLY_LENGTH] = {
    0x2f, 0x9a, 0x2d, 0x3a, 0xb5, 0xff, 0x9d, 0x37, 0xb3, 0x63, 0x23,
};

void vela_fake_defaults(struct vela_fake_monitor *monitor)
{
    memset(monitor, 0, sizeof(*monitor));
    monitor->max = 100;
    monitor->value = 100;
    monitor->ignore_gap_lo = -1;
    monitor->ignore_gap_hi = -1;
    monitor->ddc = true;
    monitor->seed = 1;
}

// ------------------------------------------------------------ the file --

static char *trim(char *text)
{
    while (isspace((unsigned char)*text)) {
        ++text;
    }
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        *--end = '\0';
    }
    return text;
}

static bool parse_number(const char *text, long max, long *out)
{
    if (!isdigit((unsigned char)*text)) {
        return false;
    }
    errno = 0;
    char *end;
    long n = strtol(text, &end, 10);
    if (errno || *end != '\0' || n > max) {
        return false;
    }
    *out = n;
    return true;
}

static bool parse_bool(const char *text, bool *out)
{
    if (strcmp(text, "yes") == 0) {
        *out = true;
    } else if (strcmp(text, "no") == 0) {
        *out = false;
    } else {
        return false;
    }
    return true;
}

// "lo-hi"
static bool parse_range(char *text, int *lo, int *hi)
{
    char *dash = strchr(text, '-');
    long a, b;
    if (!dash) {
        return false;
    }
    *dash = '\0';
    if (!parse_number(trim(text), 100000, &a) || !parse_number(trim(dash + 1), 100000, &b) || a > b) {
        return false;
    }
    *lo = (int)a;
    *hi = (int)b;
    return true;
}

// "<ms>:<value>, ..."
static bool parse_buttons(struct vela_fake_monitor *monitor, char *text)
{
    monitor->button_count = 0;
    for (char *item = strtok(text, ","); item; item = strtok(NULL, ",")) {
        char *colon = strchr(item, ':');
        long at, value;
        if (!colon || monitor->button_count == VELA_FAKE_BUTTONS) {
            return false;
        }
        *colon = '\0';
        if (!parse_number(trim(item), 86400000, &at) || !parse_number(trim(colon + 1), 65535, &value)) {
            return false;
        }
        if (monitor->button_count > 0 && at < monitor->buttons[monitor->button_count - 1].at) {
            return false;
        }
        monitor->buttons[monitor->button_count].at = at;
        monitor->buttons[monitor->button_count].value = (uint16_t)value;
        ++monitor->button_count;
    }
    return true;
}

static bool set_key(struct vela_fake_monitor *monitor, const char *key, char *value)
{
    if (strcmp(key, "ignore-write-gap") == 0) {
        return parse_range(value, &monitor->ignore_gap_lo, &monitor->ignore_gap_hi);
    }
    if (strcmp(key, "buttons") == 0) {
        return parse_buttons(monitor, value);
    }
    const struct {
        const char *key;
        bool *field;
    } flags[] = {
        { "locked", &monitor->locked },
        { "ddc", &monitor->ddc },
        { "unsupported", &monitor->unsupported },
        { "no-bus", &monitor->no_bus },
        { "no-access", &monitor->no_access },
    };
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        if (strcmp(key, flags[i].key) == 0) {
            return parse_bool(value, flags[i].field);
        }
    }

    long n;
    if (!parse_number(value, 2147483647, &n)) {
        return false;
    }
    if (strcmp(key, "max") == 0 && n <= UINT16_MAX) {
        monitor->max = (uint16_t)n;
    } else if (strcmp(key, "value") == 0 && n <= UINT16_MAX) {
        monitor->value = (uint16_t)n;
    } else if (strcmp(key, "drop-writes") == 0 && n <= 100) {
        monitor->drop_writes = (int)n;
    } else if (strcmp(key, "bad-replies") == 0 && n <= 100) {
        monitor->bad_replies = (int)n;
    } else if (strcmp(key, "null-replies") == 0 && n <= 100) {
        monitor->null_replies = (int)n;
    } else if (strcmp(key, "io-errors") == 0 && n <= 100) {
        monitor->io_errors = (int)n;
    } else if (strcmp(key, "settle") == 0 && n <= 86400000) {
        monitor->settle = n;
    } else if (strcmp(key, "asleep") == 0 && n <= 86400000) {
        monitor->asleep = n;
    } else if (strcmp(key, "bus-busy") == 0 && n <= 86400000) {
        monitor->bus_busy = n;
    } else if (strcmp(key, "hang-after") == 0 && n <= 1000000) {
        monitor->hang_after = (int)n;
    } else if (strcmp(key, "seed") == 0) {
        monitor->seed = (uint64_t)n;
    } else {
        return false;
    }
    return true;
}

// "card1-DP-3" matches [card1-DP-3] and [DP-3].
static bool section_matches(const char *section, const char *connector)
{
    if (strcmp(section, connector) == 0) {
        return true;
    }
    if (strncmp(connector, "card", 4) != 0) {
        return false;
    }
    const char *c = connector + 4;
    while (isdigit((unsigned char)*c)) {
        ++c;
    }
    return c > connector + 4 && *c == '-' && strcmp(section, c + 1) == 0;
}

struct reader {
    const char *text;
    int number;
    char line[512];
};

// Skip blanks and comments while counting every line for error messages.
static char *next_line(struct reader *reader)
{
    while (*reader->text) {
        size_t length = strcspn(reader->text, "\n");
        size_t used = length < sizeof(reader->line) ? length : sizeof(reader->line) - 1;
        memcpy(reader->line, reader->text, used);
        reader->line[used] = '\0';
        reader->text += length;
        if (*reader->text) {
            ++reader->text;
        }
        ++reader->number;
        reader->line[strcspn(reader->line, "#")] = '\0';
        char *content = trim(reader->line);
        if (*content) {
            return content;
        }
    }
    return NULL;
}

// "[name]": the name, trimmed, or NULL.
static char *section_name(char *line)
{
    size_t length = strlen(line);
    if (line[0] != '[' || line[length - 1] != ']') {
        return NULL;
    }
    line[length - 1] = '\0';
    return trim(line + 1);
}

int vela_fake_parse(struct vela_fake_monitor *monitor, const char *text, const char *connector,
    char *error, size_t size)
{
    vela_fake_defaults(monitor);
    if (size > 0) {
        error[0] = '\0';
    }
    struct reader reader = { .text = text };
    bool found = false;
    bool in_section = false;
    for (char *line; (line = next_line(&reader));) {
        char *name = section_name(line);
        if (name) {
            // The first matching section counts.
            in_section = !found && section_matches(name, connector);
            found = found || in_section;
            continue;
        }
        char *equals = strchr(line, '=');
        if (!equals) {
            snprintf(error, size, "line %d: expected key = value", reader.number);
            return -EINVAL;
        }
        *equals = '\0';
        char *key = trim(line);
        // A typo in any section is an error, even one we aren't loading.
        struct vela_fake_monitor probe;
        if (!in_section) {
            vela_fake_defaults(&probe);
        }
        if (!set_key(in_section ? monitor : &probe, key, trim(equals + 1))) {
            snprintf(error, size, "line %d: bad %s", reader.number, key);
            return -EINVAL;
        }
    }
    if (monitor->value > monitor->max) {
        snprintf(error, size, "[%s]: value above max", connector);
        return -EINVAL;
    }
    return found ? 0 : -ENOENT;
}

int vela_fake_load(struct vela_fake_monitor *monitor, const char *path, const char *connector,
    char *error, size_t size)
{
    FILE *file = fopen(path, "re");
    if (!file) {
        int e = errno;
        snprintf(error, size, "%s: %s", path, strerror(e));
        return -e;
    }
    char text[16384];
    size_t length = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[length] = '\0';
    return vela_fake_parse(monitor, text, connector, error, size);
}

void vela_fake_sections(const char *text, void (*section)(void *data, const char *name), void *data)
{
    struct reader reader = { .text = text };
    for (char *line; (line = next_line(&reader));) {
        char *name = section_name(line);
        if (name) {
            section(data, name);
        }
    }
}

// ---------------------------------------------------------- the monitor --

static int64_t elapsed(struct vela_fake_monitor *monitor)
{
    return monitor->clock->monotonic(monitor->clock->data) - monitor->start;
}

// splitmix64: small, and the same everywhere.
static uint64_t next_random(struct vela_fake_monitor *monitor)
{
    uint64_t z = (monitor->random += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static bool happens(struct vela_fake_monitor *monitor, int percent)
{
    return percent > 0 && (int)(next_random(monitor) % 100) < percent;
}

static void record(struct vela_fake_monitor *monitor, enum vela_fake_op op, uint16_t value, bool applied)
{
    if (monitor->log_count < VELA_FAKE_LOG) {
        monitor->log[monitor->log_count] = (struct vela_fake_entry) {
            .op = op, .at = elapsed(monitor), .value = value, .applied = applied,
        };
    }
    ++monitor->log_count;
}

static void press_buttons(struct vela_fake_monitor *monitor)
{
    int64_t now = elapsed(monitor);
    while (monitor->next_button < monitor->button_count && monitor->buttons[monitor->next_button].at <= now) {
        uint16_t value = monitor->buttons[monitor->next_button++].value;
        monitor->value = value < monitor->max ? value : monitor->max;
    }
}

static bool awake(struct vela_fake_monitor *monitor)
{
    return monitor->ddc && elapsed(monitor) >= monitor->awake_at;
}

void vela_fake_start(struct vela_fake_monitor *monitor, struct vela_clock *clock)
{
    monitor->clock = clock;
    monitor->start = clock->monotonic(clock->data);
    monitor->awake_at = monitor->asleep;
    monitor->last_write = INT64_MIN;
    monitor->random = monitor->seed;
}

void vela_fake_power_on(struct vela_fake_monitor *monitor)
{
    monitor->awake_at = elapsed(monitor) + monitor->asleep;
}

static int fake_open(void *data)
{
    struct vela_fake_monitor *monitor = data;
    if (monitor->no_bus) {
        return -ENOENT;
    }
    if (monitor->no_access) {
        return -EACCES;
    }
    if (monitor->hang_after > 0 && monitor->transactions >= monitor->hang_after) {
        for (;;) {
            pause(); // a transfer stuck in the driver
        }
    }
    ++monitor->transactions;
    ++monitor->opens;
    monitor->is_open = true;
    monitor->is_locked = false;
    monitor->get_pending = false;
    record(monitor, VELA_FAKE_OPEN, 0, false);
    return 0;
}

static int fake_lock(void *data)
{
    struct vela_fake_monitor *monitor = data;
    if (elapsed(monitor) < monitor->bus_busy) {
        return -EWOULDBLOCK;
    }
    monitor->is_locked = true;
    return 0;
}

// What the host writes: a request.
static int fake_write(void *data, const uint8_t *bytes, size_t length)
{
    struct vela_fake_monitor *monitor = data;
    if (!monitor->is_open || !monitor->is_locked) {
        ++monitor->unlocked;
    }
    press_buttons(monitor);
    struct vela_ddc_request request = vela_ddc_parse_request(bytes, length);
    if (request.kind == VELA_DDC_REQUEST_GET) {
        ++monitor->gets;
        record(monitor, VELA_FAKE_GET, 0, false);
    }
    if (!awake(monitor)) {
        return -EREMOTEIO; // nobody acknowledges the address
    }
    int64_t now = elapsed(monitor);
    if (request.kind == VELA_DDC_REQUEST_GET) {
        monitor->get_pending = request.feature == VELA_DDC_BRIGHTNESS;
    } else if (request.kind == VELA_DDC_REQUEST_SET && request.feature == VELA_DDC_BRIGHTNESS) {
        ++monitor->sets;
        bool applied = true;
        if (monitor->last_write != INT64_MIN && now - monitor->last_write >= monitor->ignore_gap_lo
            && now - monitor->last_write <= monitor->ignore_gap_hi) {
            applied = false;
        } else if (happens(monitor, monitor->drop_writes) || monitor->locked || monitor->unsupported) {
            applied = false;
        }
        if (applied) {
            monitor->value = request.value < monitor->max ? request.value : monitor->max;
            ++monitor->applied;
        }
        monitor->last_write = now;
        record(monitor, VELA_FAKE_SET, request.value, applied);
    }
    return 0;
}

// What the host reads: the reply to the last Get VCP.
static int fake_read(void *data, uint8_t *bytes, size_t length)
{
    struct vela_fake_monitor *monitor = data;
    if (!monitor->is_open || !monitor->is_locked) {
        ++monitor->unlocked;
    }
    press_buttons(monitor);
    bool pending = monitor->get_pending;
    monitor->get_pending = false;
    if (!awake(monitor)) {
        return -EREMOTEIO;
    }
    int64_t now = elapsed(monitor);
    bool settling = monitor->last_write != INT64_MIN && now - monitor->last_write < monitor->settle;
    if (!pending || settling || happens(monitor, monitor->io_errors)) {
        return -EIO;
    }
    uint8_t reply[VELA_DDC_REPLY_LENGTH];
    memset(reply, 0xff, sizeof(reply));
    if (happens(monitor, monitor->bad_replies)) {
        memcpy(reply, vela_fake_mi_block, sizeof(reply));
    } else if (happens(monitor, monitor->null_replies)) {
        reply[0] = 0x6e;
        reply[1] = 0x80;
        reply[2] = 0xbe;
    } else {
        vela_ddc_encode_reply(reply, VELA_DDC_BRIGHTNESS, !monitor->unsupported, monitor->value, monitor->max);
    }
    memcpy(bytes, reply, length < sizeof(reply) ? length : sizeof(reply));
    record(monitor, VELA_FAKE_REPLY, monitor->value, false);
    return 0;
}

static void fake_close(void *data)
{
    struct vela_fake_monitor *monitor = data;
    monitor->is_open = false;
    monitor->is_locked = false;
    record(monitor, VELA_FAKE_CLOSE, 0, false);
}

static const char *fake_mode(void *data)
{
    return "fake";
}

static const struct vela_transport_ops fake_ops = {
    .open = fake_open,
    .lock = fake_lock,
    .write = fake_write,
    .read = fake_read,
    .close = fake_close,
    .mode = fake_mode,
};

struct vela_transport vela_fake_transport(struct vela_fake_monitor *monitor)
{
    return (struct vela_transport) { .ops = &fake_ops, .data = monitor };
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "incident.h"

#include "path_security.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#define ID_LENGTH 32
#define REASON_MAX 80

bool vela_incident_name(const char *display, char *out, size_t size)
{
    if (!out || !size || !display || !vela_path_component_safe(display)) {
        return false;
    }
    int n = snprintf(out, size, "vela-incident-%s", display);
    return n > 0 && (size_t)n < size;
}

static bool hex32(const char *text, size_t length)
{
    if (length != ID_LENGTH) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const char c = text[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

// ISO 8601 with the offset as "+01:00", which every reader accepts.
static bool iso_time(time_t when, char *out, size_t size)
{
    struct tm local;
    char zone[8];
    if (!localtime_r(&when, &local) || strftime(out, size, "%Y-%m-%dT%H:%M:%S", &local) == 0
        || strftime(zone, sizeof(zone), "%z", &local) != 5) {
        return false;
    }
    const size_t used = strlen(out);
    int n = snprintf(out + used, size - used, "%.3s:%.2s", zone, zone + 3);
    return n == 6 && used + (size_t)n < size;
}

// The boot ID without dashes, lower case; false if it isn't 32 hex digits.
static bool boot_id(const char *given, char out[ID_LENGTH + 1])
{
    char read_id[64] = "";
    if (!given) {
        int fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        ssize_t n = read(fd, read_id, sizeof(read_id) - 1);
        close(fd);
        if (n <= 0) {
            return false;
        }
        read_id[n] = '\0';
        given = read_id;
    }
    size_t length = 0;
    for (const char *c = given; *c && *c != '\n'; ++c) {
        if (*c == '-') {
            continue;
        }
        if (length == ID_LENGTH) {
            return false;
        }
        out[length++] = (char)((*c >= 'A' && *c <= 'F') ? *c - 'A' + 'a' : *c);
    }
    out[length] = '\0';
    return hex32(out, length);
}

static void new_id(char out[ID_LENGTH + 1], time_t now)
{
    unsigned char bytes[ID_LENGTH / 2];
    if (getrandom(bytes, sizeof(bytes), GRND_NONBLOCK) != (ssize_t)sizeof(bytes)) {
        // Unique enough to tell two failures of one session apart.
        unsigned long long seed = (unsigned long long)now ^ ((unsigned long long)getpid() << 32);
        for (size_t i = 0; i < sizeof(bytes); ++i) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            bytes[i] = (unsigned char)(seed >> 56);
        }
    }
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    out[ID_LENGTH] = '\0';
}

// The pending record's id, count and first time, if there is a valid one.
struct pending {
    char id[ID_LENGTH + 1];
    char first[40];
    int count;
};

static bool read_pending(int runtime_fd, const char *name, struct pending *pending)
{
    int fd = openat(runtime_fd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char text[VELA_INCIDENT_MAX + 1];
    struct stat info;
    ssize_t n = -1;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == geteuid() && (info.st_mode & 077) == 0
        && info.st_size <= VELA_INCIDENT_MAX) {
        n = read(fd, text, VELA_INCIDENT_MAX);
    }
    close(fd);
    if (n <= 0) {
        return false;
    }
    text[n] = '\0';
    if (strncmp(text, "vela-incident 1\n", 16) != 0) {
        return false;
    }
    memset(pending, 0, sizeof(*pending));
    char *save = NULL;
    for (char *line = strtok_r(text + 16, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "id=", 3) == 0 && hex32(line + 3, strlen(line + 3))) {
            memcpy(pending->id, line + 3, ID_LENGTH + 1);
        } else if (strncmp(line, "first=", 6) == 0 && strlen(line + 6) < sizeof(pending->first)) {
            snprintf(pending->first, sizeof(pending->first), "%s", line + 6);
        } else if (strncmp(line, "count=", 6) == 0) {
            char *end = NULL;
            long count = strtol(line + 6, &end, 10);
            if (end && *end == '\0' && count >= 1 && count <= VELA_INCIDENT_MAX_COUNT) {
                pending->count = (int)count;
            }
        }
    }
    return pending->id[0] && pending->first[0] && pending->count > 0;
}

static bool write_all(int fd, const char *text, size_t length)
{
    while (length > 0) {
        ssize_t n = write(fd, text, length);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        text += n;
        length -= (size_t)n;
    }
    return true;
}

bool vela_incident_record_at(int runtime_fd, const char *display, const char *component, const char *reason, time_t now,
    const char *boot, long session)
{
    char name[96];
    if (runtime_fd < 0 || !component || (strcmp(component, "compositor") != 0 && strcmp(component, "shell") != 0)
        || !vela_incident_name(display, name, sizeof(name))) {
        return false;
    }
    // Printable ASCII only: the reason is the exit status, never free text,
    // but a record is one field per line.
    char clean[REASON_MAX + 1];
    size_t length = 0;
    for (const char *c = reason ? reason : ""; *c && length < REASON_MAX; ++c) {
        clean[length++] = (*c >= 0x20 && *c < 0x7f) ? *c : '?';
    }
    clean[length] = '\0';

    char when[40];
    char boot_text[ID_LENGTH + 1];
    if (!iso_time(now, when, sizeof(when))) {
        return false;
    }
    if (!boot_id(boot, boot_text)) {
        snprintf(boot_text, sizeof(boot_text), "unknown");
    }
    struct pending pending;
    if (!read_pending(runtime_fd, name, &pending)) {
        new_id(pending.id, now);
        snprintf(pending.first, sizeof(pending.first), "%s", when);
        pending.count = 0;
    }
    const int count = pending.count < VELA_INCIDENT_MAX_COUNT ? pending.count + 1 : VELA_INCIDENT_MAX_COUNT;

    char record[VELA_INCIDENT_MAX];
    int n = snprintf(record, sizeof(record),
        "vela-incident 1\nid=%s\ncomponent=%s\nreason=%s\ntime=%s\nfirst=%s\ncount=%d\nboot=%s\nsession=%ld\n",
        pending.id, component, clean, when, pending.first, count, boot_text, session > 0 ? session : 0L);
    if (n <= 0 || (size_t)n >= sizeof(record)) {
        return false;
    }

    // A temporary in the same opened directory, so renameat() is atomic and
    // a reader never sees half a record.
    char temporary[128];
    int fd = -1;
    for (unsigned attempt = 0; attempt < 128 && fd < 0; ++attempt) {
        int written = snprintf(temporary, sizeof(temporary), "%s.tmp.%ld.%u", name, (long)getpid(), attempt);
        if (written < 0 || (size_t)written >= sizeof(temporary)) {
            return false;
        }
        fd = openat(runtime_fd, temporary, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
        if (fd < 0 && errno != EEXIST) {
            return false;
        }
    }
    if (fd < 0) {
        return false;
    }
    bool ok = fchmod(fd, S_IRUSR | S_IWUSR) == 0 && write_all(fd, record, (size_t)n);
    if (close(fd) != 0) {
        ok = false;
    }
    if (!ok || renameat(runtime_fd, temporary, runtime_fd, name) != 0) {
        unlinkat(runtime_fd, temporary, 0);
        return false;
    }
    return true;
}

bool vela_incident_record(const char *display, const char *component, const char *reason, long session)
{
    int runtime_fd = vela_runtime_dir_open(getenv("XDG_RUNTIME_DIR"));
    if (runtime_fd < 0) {
        return false;
    }
    bool ok = vela_incident_record_at(runtime_fd, display, component, reason, time(NULL), NULL, session);
    close(runtime_fd);
    return ok;
}

void vela_incident_remove_at(int runtime_fd, const char *display)
{
    char name[96];
    char taken[112];
    if (runtime_fd < 0 || !vela_incident_name(display, name, sizeof(name))) {
        return;
    }
    unlinkat(runtime_fd, name, 0);
    // The shell's claimed copy (crashnotices.cpp).
    if (snprintf(taken, sizeof(taken), "%s.taken", name) < (int)sizeof(taken)) {
        unlinkat(runtime_fd, taken, 0);
    }
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sandbox.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool vela_snap_apparmor_label(const char *label)
{
    // snap-confine runs a strict or devmode app as snap.<snap>.<app>, and its
    // hooks as snap.<snap>.hook.<hook>. A classic snap is "unconfined", and
    // snapd's own helpers are snap-confine or snap-update-ns.<snap>.
    return label && strncmp(label, "snap.", 5) == 0;
}

// The AppArmor label of the process whose /proc directory is `proc`, into
// `label`: false when there is none (AppArmor not active, another LSM).
static bool apparmor_label(int proc, char *label, size_t size)
{
    // attr/apparmor/current (Linux 5.8) is AppArmor's own even when other
    // LSMs are stacked; attr/current is the only one before that.
    static const char *const paths[] = { "attr/apparmor/current", "attr/current" };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
        int fd = openat(proc, paths[i], O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
        if (fd < 0) {
            continue;
        }
        ssize_t length;
        do {
            length = read(fd, label, size - 1);
        } while (length < 0 && errno == EINTR);
        close(fd);
        if (length > 0) {
            label[length] = '\0';
            return true;
        }
    }
    return false;
}

enum vela_sandbox vela_root_sandbox(int root, int host, const char *label)
{
    // Opened, not stat()ed: never follow a symlink planted in the sandbox.
    int marker = openat(root, ".flatpak-info", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
    if (marker >= 0) {
        close(marker);
        return VELA_SANDBOX_FLATPAK;
    }
    if (errno != ENOENT) {
        return VELA_SANDBOX_UNKNOWN;
    }
    if (vela_snap_apparmor_label(label)) {
        return VELA_SANDBOX_SNAP;
    }
    // Without AppArmor (Fedora, Arch) a strict snap has no label, but
    // snap-confine still makes its base snap (core22, bare...) its root: a
    // read-only squashfs with the base's own meta/snap.yaml, which the app
    // can neither remove nor unmount. A classic snap keeps the host's root.
    // Ubuntu Core boots from a base snap too, so only a root other than the
    // inspecting process's own (`host`) counts. The systemd scope
    // snap.<snap>.<app>-<id> is no sign: classic snaps and every program they
    // start live in one as well.
    struct stat ours;
    struct stat theirs;
    if (fstat(host, &ours) != 0 || fstat(root, &theirs) != 0) {
        return VELA_SANDBOX_UNKNOWN;
    }
    if (ours.st_dev == theirs.st_dev && ours.st_ino == theirs.st_ino) {
        return VELA_SANDBOX_NONE;
    }
    int base = openat(root, "meta/snap.yaml", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
    if (base >= 0) {
        close(base);
        return VELA_SANDBOX_SNAP;
    }
    return errno == ENOENT || errno == ENOTDIR ? VELA_SANDBOX_NONE : VELA_SANDBOX_UNKNOWN;
}

enum vela_sandbox vela_proc_sandbox(const char *proc_root, pid_t pid, const char *host_root)
{
    if (!proc_root || !host_root || pid <= 0) {
        return VELA_SANDBOX_UNKNOWN;
    }
    char path[PATH_MAX];
    int written = snprintf(path, sizeof(path), "%s/%ld", proc_root, (long)pid);
    if (written <= 0 || (size_t)written >= sizeof(path)) {
        return VELA_SANDBOX_UNKNOWN;
    }
    enum vela_sandbox result = VELA_SANDBOX_UNKNOWN;
    int proc = open(path, O_PATH | O_DIRECTORY | O_CLOEXEC);
    int root = proc >= 0 ? openat(proc, "root", O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
    int host = root >= 0 ? open(host_root, O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
    if (host >= 0) {
        char label[256];
        result = vela_root_sandbox(root, host, apparmor_label(proc, label, sizeof(label)) ? label : NULL);
        close(host);
    }
    if (root >= 0) {
        close(root);
    }
    if (proc >= 0) {
        close(proc);
    }
    return result;
}

pid_t vela_pidfd_pid(const char *proc, int pidfd)
{
    if (!proc || pidfd < 0) {
        return -1;
    }
    char path[PATH_MAX];
    int written = snprintf(path, sizeof(path), "%s/self/fdinfo/%d", proc, pidfd);
    if (written <= 0 || (size_t)written >= sizeof(path)) {
        return -1;
    }
    FILE *info = fopen(path, "re");
    if (!info) {
        return -1;
    }
    pid_t pid = -1;
    char line[256];
    while (fgets(line, sizeof(line), info)) {
        long value;
        if (sscanf(line, "Pid:\t%ld", &value) == 1) {
            pid = value > 0 && value <= INT_MAX ? (pid_t)value : -1;
            break;
        }
    }
    fclose(info);
    return pid;
}

bool vela_pidfd_alive(int pidfd)
{
    if (pidfd < 0) {
        return false;
    }
    struct pollfd entry = { .fd = pidfd, .events = POLLIN };
    int ready;
    do {
        ready = poll(&entry, 1, 0);
    } while (ready < 0 && errno == EINTR);
    return ready == 0;
}

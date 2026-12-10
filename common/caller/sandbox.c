// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sandbox.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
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

// The whole of the file `name` in `dir`, into `buffer`: false when it can't
// be read or doesn't fit.
static bool read_file(int dir, const char *name, char *buffer, size_t size)
{
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    size_t used = 0;
    ssize_t length;
    do {
        length = read(fd, buffer + used, size - 1 - used);
        if (length > 0) {
            used += (size_t)length;
        }
    } while ((length > 0 && used < size - 1) || (length < 0 && errno == EINTR));
    // Full: only fits if nothing is left.
    if (length > 0) {
        char more;
        do {
            length = read(fd, &more, 1);
        } while (length < 0 && errno == EINTR);
    }
    close(fd);
    buffer[used] = '\0';
    return length == 0;
}

bool vela_snap_cgroup(const char *cgroup)
{
    // snap run puts every app, strict or classic, and its hooks in a systemd
    // scope of its own: "0::/user.slice/.../app.slice/snap.firefox.firefox-
    // 1234.scope". Whatever they start stays there.
    for (const char *part = cgroup ? strchr(cgroup, '/') : NULL; part; part = strchr(part + 1, '/')) {
        if (strncmp(part + 1, "snap.", 5) == 0) {
            return true;
        }
    }
    return false;
}

enum vela_sandbox vela_root_sandbox(int root, int host, const char *label, const char *cgroup)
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
    // snap-confine still makes its base snap (core22, bare...) its root. A
    // classic snap keeps the host's root, so everything below is only asked
    // of a root other than the inspecting process's own (`host`): Ubuntu Core
    // boots from a base snap too, and classic snaps and every program they
    // start live in a snap.* scope as well.
    struct stat ours;
    struct stat theirs;
    if (fstat(host, &ours) != 0 || fstat(root, &theirs) != 0) {
        return VELA_SANDBOX_UNKNOWN;
    }
    if (ours.st_dev == theirs.st_dev && ours.st_ino == theirs.st_ino) {
        return VELA_SANDBOX_NONE;
    }
    // Three signs, as the app can hide one but not all of them. A base snap
    // is a squashfs, which a layout can't change for / itself. Its
    // meta/snap.yaml is there where the base is mounted with squashfuse
    // instead (snapd in a container), but a layout can cover /meta (a bind or
    // a tmpfs). The snap.* scope holds even then, unless the app moves itself
    // out of it, which it can where no AppArmor profile forbids writing to
    // the cgroup tree.
    struct statfs filesystem;
    if (fstatfs(root, &filesystem) != 0) {
        return VELA_SANDBOX_UNKNOWN;
    }
    if (filesystem.f_type == SQUASHFS_MAGIC) {
        return VELA_SANDBOX_SNAP;
    }
    int base = openat(root, "meta/snap.yaml", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY | O_NONBLOCK);
    if (base >= 0) {
        close(base);
        return VELA_SANDBOX_SNAP;
    }
    if (errno != ENOENT && errno != ENOTDIR) {
        return VELA_SANDBOX_UNKNOWN;
    }
    if (!cgroup) {
        return VELA_SANDBOX_UNKNOWN;
    }
    // Other roots without any sign, such as toolbox and distrobox containers
    // (which share the host's pid namespace), aren't sandboxes.
    return vela_snap_cgroup(cgroup) ? VELA_SANDBOX_SNAP : VELA_SANDBOX_NONE;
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
        char cgroup[4096];
        result = vela_root_sandbox(root, host, apparmor_label(proc, label, sizeof(label)) ? label : NULL,
            read_file(proc, "cgroup", cgroup, sizeof(cgroup)) ? cgroup : NULL);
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

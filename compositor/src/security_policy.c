// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "security_policy.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77 // Linux 6.5
#endif

// Keep in sync with docs/security-model.md, "Privileged protocols".
static const char *const privileged[] = {
    // Reading the screen or other windows.
    "zwlr_screencopy_manager_v1",
    "ext_image_copy_capture_manager_v1",
    "ext_output_image_capture_source_manager_v1",
    "ext_foreign_toplevel_image_capture_source_manager_v1",
    // Listing and driving other clients' windows.
    "ext_foreign_toplevel_list_v1",
    "zwlr_foreign_toplevel_manager_v1",
    "vela_toplevel_identifier_v1",
    // The clipboard without focus.
    "zwlr_data_control_manager_v1",
    "ext_data_control_manager_v1",
    // Synthetic input.
    "zwlr_virtual_pointer_manager_v1",
    "zwp_virtual_keyboard_manager_v1",
    // Outputs and the desktop itself.
    "zwlr_output_manager_v1",
    "vela_output_preview_manager_v1",
    "zwlr_layer_shell_v1",
    "ext_session_lock_manager_v1",
    // When the user is away.
    "ext_idle_notifier_v1",
    // A sandboxed client must not mint new security contexts.
    "wp_security_context_manager_v1",
};

bool vela_global_privileged(const char *interface)
{
    if (!interface) {
        return true; // unknown: withhold
    }
    for (size_t i = 0; i < sizeof(privileged) / sizeof(privileged[0]); ++i) {
        if (strcmp(interface, privileged[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool word(const char *line, const char *command)
{
    size_t length = strlen(command);
    return strncmp(line, command, length) == 0 && (line[length] == '\0' || line[length] == ' ');
}

bool vela_command_test_only(const char *line)
{
    return line
        && (word(line, "test-output") || word(line, "test-power") || word(line, "test-shell")
            || word(line, "test-title-line-box") || word(line, "test-touch") || word(line, "test-pen"));
}

// The peer's process as a pidfd, bound by the kernel to the connection: -1
// when there is none (Linux before 6.5, a peer already reaped, not a socket).
static int peer_pidfd(int socket_fd)
{
    int pidfd = -1;
    socklen_t length = sizeof(pidfd);
    if (getsockopt(socket_fd, SOL_SOCKET, SO_PEERPIDFD, &pidfd, &length) != 0 || length != sizeof(pidfd)) {
        return -1;
    }
    return pidfd;
}

// The pid a pidfd refers to in our pid namespace, from its fdinfo: 0 when
// the process is gone or outside the namespace, -1 when it can't be read.
static long pidfd_pid(int pidfd)
{
    char path[64];
    int written = snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", pidfd);
    if (written < 0 || (size_t)written >= sizeof(path)) {
        return -1;
    }
    FILE *file = fopen(path, "re");
    if (!file) {
        return -1;
    }
    long pid = -1;
    char line[128];
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "Pid:\t%ld", &pid) == 1) {
            break;
        }
    }
    fclose(file);
    return pid;
}

// Whether a pidfd's process has not exited: the pidfd turns readable when it
// does (Linux 5.3). A zombie counts as gone, and so does any error.
static bool pidfd_alive(int pidfd)
{
    struct pollfd entry = { .fd = pidfd, .events = POLLIN };
    int ready;
    do {
        ready = poll(&entry, 1, 0);
    } while (ready < 0 && errno == EINTR);
    return ready == 0;
}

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
        int fd = openat(proc, paths[i], O_RDONLY | O_CLOEXEC | O_NOCTTY);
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
    // compositor's own counts. The systemd scope snap.<snap>.<app>-<id> is no
    // sign: classic snaps and every program they start live in one as well.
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

enum vela_sandbox vela_peer_sandbox(int socket_fd, pid_t pid)
{
    if (pid <= 0) {
        return VELA_SANDBOX_UNKNOWN; // not in our pid namespace
    }
    // Without a pidfd the numeric pid can't be tied to the connection: the
    // peer may have exited and its number gone to an unrelated process.
    int pidfd = peer_pidfd(socket_fd);
    if (pidfd < 0) {
        return VELA_SANDBOX_UNKNOWN;
    }
    // The pid to inspect must be the pidfd's own process.
    if (pidfd_pid(pidfd) != (long)pid) {
        close(pidfd);
        return VELA_SANDBOX_UNKNOWN;
    }
    enum vela_sandbox result = VELA_SANDBOX_UNKNOWN;
    char path[64];
    int written = snprintf(path, sizeof(path), "/proc/%ld", (long)pid);
    int proc = written > 0 && (size_t)written < sizeof(path) ? open(path, O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
    int root = proc >= 0 ? openat(proc, "root", O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
    int host = root >= 0 ? open("/", O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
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
    // Still alive after the inspection: the pid was the peer's all along. A
    // live process keeps its number, so /proc/<pid> was the peer's own.
    if (!pidfd_alive(pidfd)) {
        result = VELA_SANDBOX_UNKNOWN;
    }
    close(pidfd);
    return result;
}

// Keep in sync with docs/security-model.md, "System prompts". Names are
// matched as substrings: the same program shows up as "kwalletd6",
// "org.kde.kwalletd6" or an X11 class. The program check below is what a
// client cannot choose.
static const char *const prompt_names[] = {
    "kwalletd", "ksecretd", "polkit-kde-authentication-agent", "pinentry", "gcr-prompter", "systemprompter",
};
// The programs behind those names, by the start of their file name.
static const char *const prompt_programs[] = {
    "kwalletd", "ksecretd", "polkit-kde-authentication-agent", "pinentry", "gcr-prompter",
};

bool vela_system_prompt_name(const char *app_id)
{
    if (!app_id) {
        return false;
    }
    char id[256];
    size_t n = 0;
    for (; app_id[n] && n + 1 < sizeof(id); ++n) {
        id[n] = (char)tolower((unsigned char)app_id[n]);
    }
    id[n] = '\0';
    for (size_t i = 0; i < sizeof(prompt_names) / sizeof(prompt_names[0]); ++i) {
        if (strstr(id, prompt_names[i])) {
            return true;
        }
    }
    return false;
}

bool vela_system_prompt_program(const char *exe, const char *trusted_dir)
{
    if (!exe || !trusted_dir || exe[0] != '/' || trusted_dir[0] != '/') {
        return false;
    }
    // Inside the trusted directory, as a path component ("/usr" never
    // matches "/usrlocal"). readlink gives a canonical path: no "..".
    size_t dir = strlen(trusted_dir);
    while (dir > 1 && trusted_dir[dir - 1] == '/') {
        --dir;
    }
    if (strncmp(exe, trusted_dir, dir) != 0 || exe[dir] != '/' || strstr(exe, "/../")) {
        return false;
    }
    const char *base = strrchr(exe, '/') + 1;
    size_t length = strcspn(base, " ");
    if (length == 0 || (base[length] != '\0' && strcmp(base + length, " (deleted)") != 0)) {
        return false;
    }
    for (size_t i = 0; i < sizeof(prompt_programs) / sizeof(prompt_programs[0]); ++i) {
        size_t prefix = strlen(prompt_programs[i]);
        if (prefix <= length && strncmp(base, prompt_programs[i], prefix) == 0) {
            return true;
        }
    }
    return false;
}

bool vela_peer_program(int socket_fd, pid_t pid, char *exe, size_t size)
{
    if (!exe || size < 2 || pid <= 0) {
        return false;
    }
    int pidfd = peer_pidfd(socket_fd);
    if (pidfd < 0) {
        return false;
    }
    bool ok = false;
    char path[64];
    int written = snprintf(path, sizeof(path), "/proc/%ld/exe", (long)pid);
    if (pidfd_pid(pidfd) == (long)pid && written > 0 && (size_t)written < sizeof(path)) {
        ssize_t length = readlink(path, exe, size - 1);
        if (length > 0 && (size_t)length < size - 1) {
            exe[length] = '\0';
            ok = true;
        }
    }
    // Still alive afterwards: /proc/<pid> was the peer's all along.
    if (ok && !pidfd_alive(pidfd)) {
        ok = false;
    }
    close(pidfd);
    return ok;
}

bool vela_shm_layout_valid(int width, int height, size_t stride, uint32_t bpp)
{
    if (width <= 0 || height <= 0 || bpp == 0 || bpp > 16) {
        return false;
    }
    size_t row = (size_t)width * bpp;
    if (row / bpp != (size_t)width || stride < row) {
        return false;
    }
    // The last byte read: (height - 1) * stride + row - 1.
    size_t rows = (size_t)height - 1;
    return rows == 0 || stride <= (SIZE_MAX - row) / rows;
}

bool vela_dmabuf_layout_valid(int width, int height, int n_planes, const uint32_t *offset, const uint32_t *stride,
    uint32_t bpp, uint64_t size)
{
    if (width <= 0 || height <= 0 || n_planes < 1 || n_planes > 4 || !offset || !stride || bpp == 0) {
        return false;
    }
    // Linear rows of plane 0 can't be shorter than their pixels. Tiled
    // modifiers have strides in tiles, never below this either.
    if ((uint64_t)stride[0] < (uint64_t)width * bpp) {
        return false;
    }
    for (int i = 0; i < n_planes; ++i) {
        if (stride[i] == 0) {
            return false;
        }
    }
    if (size == 0) {
        return true; // the exporter can't say: the driver checks the rest
    }
    // 32-bit operands in 64-bit arithmetic: no overflow.
    if ((uint64_t)offset[0] + (uint64_t)stride[0] * (uint64_t)height > size) {
        return false;
    }
    for (int i = 1; i < n_planes; ++i) {
        if ((uint64_t)offset[i] >= size || (uint64_t)offset[i] + stride[i] > size) {
            return false;
        }
    }
    return true;
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "security_policy.h"

#include "program_name.h"

#include <ctype.h>
#include <limits.h>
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
    // Vela clients discovering their own surfaces.
    "vela_surface_discovery_v1",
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
    if (vela_pidfd_pid("/proc", pidfd) != pid) {
        close(pidfd);
        return VELA_SANDBOX_UNKNOWN;
    }
    enum vela_sandbox result = vela_proc_sandbox("/proc", pid, "/");
    // Still alive after the inspection: the pid was the peer's all along. A
    // live process keeps its number, so /proc/<pid> was the peer's own.
    if (!vela_pidfd_alive(pidfd)) {
        result = VELA_SANDBOX_UNKNOWN;
    }
    close(pidfd);
    return result;
}

bool vela_kgsl_shell_peer(bool enabled, enum vela_sandbox sandbox, int socket_fd, pid_t shell_pid, int shell_pidfd)
{
    if (!enabled || sandbox != VELA_SANDBOX_UNKNOWN || shell_pid <= 0 || !vela_pidfd_alive(shell_pidfd)) {
        return false;
    }
    struct ucred peer = { 0 };
    socklen_t length = sizeof(peer);
    if (getsockopt(socket_fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || length != sizeof(peer)
        || peer.uid != geteuid() || peer.pid != shell_pid) {
        return false;
    }
    // When the kernel does provide a connection-bound pidfd, do not vouch
    // for a departed peer. Older Android kernels only have numeric SO_PEERCRED.
    int pidfd = peer_pidfd(socket_fd);
    if (pidfd >= 0) {
        bool alive = vela_pidfd_alive(pidfd);
        close(pidfd);
        if (!alive) {
            return false;
        }
    }
    return vela_pidfd_alive(shell_pidfd);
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

// Whether the executable `exe` has the file name of one of those programs.
static bool prompt_program_name(const char *exe)
{
    const char *slash = strrchr(exe, '/');
    if (!slash) {
        return false;
    }
    const char *base = slash + 1;
    size_t length = strcspn(base, " ");
    if (length == 0 || (base[length] != '\0' && strcmp(base + length, " (deleted)") != 0)) {
        return false;
    }
    base = vela_program_name(base, &length);
    for (size_t i = 0; i < sizeof(prompt_programs) / sizeof(prompt_programs[0]); ++i) {
        size_t prefix = strlen(prompt_programs[i]);
        if (prefix <= length && strncmp(base, prompt_programs[i], prefix) == 0) {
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
    return prompt_program_name(exe);
}

bool vela_system_prompt_listed(const char *exe, const char *list, uid_t owner)
{
    // The file is read only for a program with the right name: not for every
    // window that opens.
    if (!exe || !list || !prompt_program_name(exe)) {
        return false;
    }
    FILE *file = fopen(list, "re");
    if (!file) {
        return false;
    }
    bool listed = false;
    struct stat info;
    if (fstat(fileno(file), &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == owner
        && (info.st_mode & (S_IWGRP | S_IWOTH)) == 0) {
        char line[PATH_MAX];
        while (!listed && fgets(line, sizeof(line), file)) {
            char *end = strchr(line, '\n');
            if (end) {
                *end = '\0';
            }
            listed = vela_system_prompt_program(exe, line);
        }
    }
    fclose(file);
    return listed;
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
    if (vela_pidfd_pid("/proc", pidfd) == pid && written > 0 && (size_t)written < sizeof(path)) {
        ssize_t length = readlink(path, exe, size - 1);
        if (length > 0 && (size_t)length < size - 1) {
            exe[length] = '\0';
            ok = true;
        }
    }
    // Still alive afterwards: /proc/<pid> was the peer's all along.
    if (ok && !vela_pidfd_alive(pidfd)) {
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

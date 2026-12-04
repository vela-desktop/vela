// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SECURITY_POLICY_H
#define VELA_SECURITY_POLICY_H

// The compositor's trust decisions that need neither wlroots nor a GPU, so
// that the tests can cover them (docs/security-model.md).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

// Wayland globals that read the screen, the clipboard or other windows,
// inject input, reconfigure outputs or take over the screen: withheld from
// sandboxed clients and from Xwayland. `interface` is the global's interface
// name, as wl_global_get_interface() reports it.
bool vela_global_privileged(const char *interface);

// Command-socket lines that exist only for the functional tests
// (test-output, test-power, test-shell, test-title-line-box, test-touch,
// test-pen): refused unless the compositor was started for tests
// (VELA_TEST_COMMANDS=1 and the headless backend).
bool vela_command_test_only(const char *line);

// Whether the process at the other end of a Unix socket runs in a Flatpak or
// Snap sandbox, for sandboxes that don't use wp_security_context_v1. `pid` is
// the peer's SO_PEERCRED pid. The peer's identity is tied to the connection
// with SO_PEERPIDFD (Linux 6.5): without it, unknown.
enum vela_sandbox {
    VELA_SANDBOX_NONE, // verified: no Flatpak marker, not a strict Snap
    VELA_SANDBOX_FLATPAK,
    VELA_SANDBOX_SNAP,
    // Not established: the peer is gone, outside our pid namespace, has no
    // pidfd, or its root can't be inspected (non-dumpable). Callers deny.
    VELA_SANDBOX_UNKNOWN,
};
enum vela_sandbox vela_peer_sandbox(int socket_fd, pid_t pid);

// What a process's root (an O_PATH descriptor of /proc/PID/root) and its
// AppArmor label (NULL: none) say about its sandbox: /.flatpak-info, a Snap
// label, or a base snap as a root other than `host`, the compositor's own.
// Classic snaps aren't sandboxed and count as NONE. Kept apart from
// vela_peer_sandbox() so the tests can hand it directories of their own.
enum vela_sandbox vela_root_sandbox(int root, int host, const char *label);

// An AppArmor label that snap-confine gives a strict or devmode Snap.
bool vela_snap_apparmor_label(const char *label);

// System credential prompts (KWallet and ksecretd, KDE's polkit agent,
// pinentry, GNOME's keyring prompt) stay above full-screen windows and take
// the keyboard back. A window gets that place only if both hold:
//
// - its name (Wayland app id or X11 class) is one of theirs, compared
//   without case: what the window claims to be;
bool vela_system_prompt_name(const char *app_id);
// - its process runs one of those programs, installed under `trusted_dir`
//   (/usr outside the tests): what it is. `exe` is the target of
//   /proc/<pid>/exe, " (deleted)" included after a package upgrade.
bool vela_system_prompt_program(const char *exe, const char *trusted_dir);

// The executable of the process at the other end of a Unix socket, with the
// peer's identity tied to the connection as in vela_peer_sandbox(). False
// when it can't be established (no pidfd, gone, outside our namespace).
bool vela_peer_program(int socket_fd, pid_t pid, char *exe, size_t size);

// A shared-memory buffer: `stride` bytes per row, `bpp` bytes per pixel. The
// rows must hold their pixels and the last byte read must be addressable.
bool vela_shm_layout_valid(int width, int height, size_t stride, uint32_t bpp);

// A single-buffer dmabuf (every plane in the same dma-buf). `size` is the
// dma-buf's size as lseek(SEEK_END) reports it, 0 when the exporter does not
// say: then only what can be checked without it is. Plane 0 holds the pixels
// (`bpp` bytes each); further planes are auxiliary (compression metadata) and
// must start inside the buffer.
bool vela_dmabuf_layout_valid(int width, int height, int n_planes, const uint32_t *offset, const uint32_t *stride,
    uint32_t bpp, uint64_t size);

#endif

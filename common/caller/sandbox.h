// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SANDBOX_H
#define VELA_SANDBOX_H

// Whether a Linux process runs in a Flatpak or Snap sandbox, from its /proc
// directory (docs/security-model.md). Pure C17, no external dependencies:
// shared by the compositor and the session daemons.

#include <stdbool.h>
#include <sys/types.h>

enum vela_sandbox {
    VELA_SANDBOX_NONE, // verified: no Flatpak marker, not a strict Snap
    VELA_SANDBOX_FLATPAK,
    VELA_SANDBOX_SNAP,
    // Not established: the process is gone, outside our pid namespace, or
    // its root can't be inspected (non-dumpable, planted symlink). Callers
    // deny.
    VELA_SANDBOX_UNKNOWN,
};

// An AppArmor label that snap-confine gives a strict or devmode Snap.
bool vela_snap_apparmor_label(const char *label);

// A /proc/PID/cgroup that puts the process in a snap's systemd scope:
// strict, devmode and classic snaps alike.
bool vela_snap_cgroup(const char *cgroup);

// What a process's root (an O_PATH descriptor of /proc/PID/root), its
// AppArmor label (NULL: none) and its /proc/PID/cgroup (NULL: unreadable)
// say about its sandbox: /.flatpak-info, a Snap label, or a root other than
// `host`, the inspecting process's own (the compositor's or the daemon's,
// not the inspected one's), that is a base snap (a squashfs, or
// /meta/snap.yaml) or in a snap's scope. Classic snaps keep the host's root,
// aren't sandboxed and count as NONE.
enum vela_sandbox vela_root_sandbox(int root, int host, const char *label, const char *cgroup);

// Inspects `<proc>/<pid>` (its root, AppArmor label and cgroup) against
// `host_root` ("/" in production, or a test directory). Fails closed (UNKNOWN) when
// `<proc>/<pid>` or its root can't be opened, or `pid <= 0`.
enum vela_sandbox vela_proc_sandbox(const char *proc, pid_t pid, const char *host_root);

// The pid `pidfd` refers to in our pid namespace, from `<proc>/self/fdinfo`;
// -1 when the process has exited and been reaped, is outside our namespace,
// or can't be read.
pid_t vela_pidfd_pid(const char *proc, int pidfd);

// Whether `pidfd`'s process has not exited: the pidfd turns readable when it
// does (Linux 5.3). A zombie counts as gone, and so does any error.
bool vela_pidfd_alive(int pidfd);

#endif

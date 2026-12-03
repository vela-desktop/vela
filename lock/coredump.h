// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Keeps the password vela-lock holds in memory out of core dumps.
//
// vela-lock ends up non-dumpable (PR_SET_DUMPABLE=0): with the default
// fs.suid_dumpable=0 the kernel writes no dump at all, not even the thread
// registers of the ELF notes, which no dump filter leaves out and which can
// hold password bytes. Non-dumpable also keeps other processes of the user
// from reading its memory through /proc or ptrace.
//
// It can't start that way: a non-dumpable /proc/<pid> belongs to root, and the
// compositor checks vela-lock's root through it before it offers
// ext-session-lock-v1. Vela's compositor decides once per connection, at the
// first registry roundtrip, so makeUndumpable() runs right after that, before
// vela-lock asks for the lock or reads a password. If it fails, vela-lock
// must not lock.
//
// limitCoreDumps() runs first and covers fs.suid_dumpable=2, where a
// non-dumpable process is still dumped (for root only): RLIMIT_CORE=0 stops
// dumps written to a file, and an empty dump filter leaves every anonymous
// and file-backed mapping out of dumps piped to a handler, which ignore
// RLIMIT_CORE (fs/coredump.c).

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace vela::lock {

struct CoreDumpOps {
    int (*disableCoreLimit)() = nullptr;
    int (*openFilter)() = nullptr;
    ssize_t (*writeFilter)(int fd, const char* data, size_t size) = nullptr;
    int (*closeFilter)(int fd) = nullptr;
    int (*makeUndumpable)() = nullptr;
};

inline CoreDumpOps systemCoreDumpOps()
{
    CoreDumpOps ops;
    ops.disableCoreLimit = [] {
        const rlimit noCore { 0, 0 };
        return ::setrlimit(RLIMIT_CORE, &noCore);
    };
    // open() without O_CREAT: the proc file always exists, nothing is created.
    ops.openFilter = [] { return ::open("/proc/self/coredump_filter", O_WRONLY | O_CLOEXEC); };
    ops.writeFilter = [](int fd, const char* data, size_t size) { return ::write(fd, data, size); };
    ops.closeFilter = [](int fd) { return ::close(fd); };
    ops.makeUndumpable = [] { return ::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0); };
    return ops;
}

// Before connecting: the protections that keep /proc/<pid> readable by the
// compositor. Returns whether both took effect; a failure is logged, and
// makeUndumpable() still keeps dumps away with the default suid_dumpable.
inline bool limitCoreDumps(const CoreDumpOps& ops = systemCoreDumpOps())
{
    const bool limited = ops.disableCoreLimit() == 0;
    if (!limited) {
        fprintf(stderr, "vela-lock: cannot disable core dumps: %s\n", strerror(errno));
    }
    const int filter = ops.openFilter();
    bool filtered = filter >= 0 && ops.writeFilter(filter, "0", 1) == 1;
    if (filter >= 0 && ops.closeFilter(filter) != 0) {
        filtered = false;
    }
    if (!filtered) {
        fprintf(stderr, "vela-lock: cannot set the core dump filter: %s\n", strerror(errno));
    }
    return limited && filtered;
}

// After the compositor's check, before the lock. Returns false when the
// password could still reach a dump: vela-lock must then leave.
inline bool makeUndumpable(const CoreDumpOps& ops = systemCoreDumpOps())
{
    if (ops.makeUndumpable() != 0) {
        fprintf(stderr, "vela-lock: cannot keep the password out of core dumps: %s\n", strerror(errno));
        return false;
    }
    return true;
}

} // namespace vela::lock

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Keeps the password vela-lock holds in memory out of core dumps.
//
// RLIMIT_CORE=0 stops dumps written to a file, but the kernel ignores it when
// core_pattern pipes to a handler (fs/coredump.c), so an empty dump filter
// also leaves out every anonymous and file-backed mapping: heap and stacks
// hold the input buffer, the worker's copy and PAM's own copies, and a dump
// keeps only registers and notes.
//
// Neither uses PR_SET_DUMPABLE=0, which would make /proc/<pid> root-owned
// and stop the compositor from checking vela-lock's root before it offers
// ext-session-lock-v1. If either fails, enforceNoDumps() falls back to it
// once the compositor has decided (it decides once per connection, at the
// first registry roundtrip); vela-lock reads no password before that. If even
// the fallback fails, vela-lock must not lock.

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

// Both protections that keep /proc/<pid> readable by the compositor. Returns
// whether both took effect.
inline bool excludeSecretsFromCoreDumps(const CoreDumpOps& ops = systemCoreDumpOps())
{
    bool limited = ops.disableCoreLimit() == 0;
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

// After the compositor's check: when the protections above didn't both take
// effect, no dump at all. Returns false when the password could still reach
// a dump, and vela-lock must then leave before it locks.
inline bool enforceNoDumps(bool excluded, const CoreDumpOps& ops = systemCoreDumpOps())
{
    if (excluded) {
        return true;
    }
    if (ops.makeUndumpable() != 0) {
        fprintf(stderr, "vela-lock: cannot keep the password out of core dumps: %s\n", strerror(errno));
        return false;
    }
    fprintf(stderr, "vela-lock: core dumps disabled entirely instead\n");
    return true;
}

} // namespace vela::lock

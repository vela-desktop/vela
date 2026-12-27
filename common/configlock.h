// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_CONFIGLOCK_H
#define VELA_CONFIGLOCK_H

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

// All read-modify-replace writers of vela.conf cooperate on the directory
// inode. The file itself changes inode on every atomic rename. Never wait on
// the compositor or GUI thread. Close the returned descriptor to release.
static inline int vela_config_lock_directory(const char* dir)
{
    int fd = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

#endif

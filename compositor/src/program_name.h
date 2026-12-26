// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The name of a program from its file name. nixpkgs renames the programs it
// starts through a wrapper to ".NAME-wrapped", and that is what
// /proc/<pid>/exe then says: here they are NAME again.

#pragma once

#include <stddef.h>
#include <string.h>

// `file` is a file name of `*length` characters, not necessarily terminated
// there. Returns where the name starts in it and sets `*length` to its length.
static inline const char *vela_program_name(const char *file, size_t *length)
{
    static const char suffix[] = "-wrapped";
    const size_t extra = sizeof(suffix) - 1;
    if (*length > extra + 1 && file[0] == '.' && memcmp(file + *length - extra, suffix, extra) == 0) {
        *length -= extra + 1;
        return file + 1;
    }
    return file;
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "desktop_conf.h"

#include "config.h"

#include <string.h>

bool vela_desktop_conf_read(const char *path, const struct vela_desktop_conf_reader *reader)
{
    struct vela_reader in = vela_reader_open(path);
    if (!in.file) {
        return in.missing;
    }
    while (vela_reader_next(&in)) {
        const char *line = in.line;
        if (strncmp(line, "desktop=", 8) == 0) {
            reader->desktop(reader->data, line + 8);
        } else if (strncmp(line, "sticky-app=", 11) == 0 && in.length > 11) {
            reader->sticky_app(reader->data, line + 11);
        } else if (strncmp(line, "app-ovunque=", 12) == 0 && in.length > 12) {
            reader->sticky_app(reader->data, line + 12);
        }
    }
    return vela_reader_finish(&in);
}

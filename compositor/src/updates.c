// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "updates.h"

#include "daemon.h"

#include <stdlib.h>

void vela_updates_start(struct vela_server *server)
{
    vela_daemon_start(server, &server->updates, "updates", getenv("VELA_UPDATE_DAEMON"),
        VELA_HAVE_UPDATER ? "vela-update-daemon" : NULL, "updates");
}

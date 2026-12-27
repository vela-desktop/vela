// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "polkit.h"

#include "config.h"
#include "daemon.h"

#include <stdlib.h>

void vela_polkit_agent_start(struct vela_server *server)
{
    const char *custom = getenv("VELA_POLKIT_AGENT");
    if (server->session && (!custom || !*custom)) {
        struct vela_config settings;
        vela_config_read(&settings);
        bool enabled = vela_config_flag(&settings, "polkit-agent", true);
        vela_config_finish(&settings);
        if (!enabled) {
            wlr_log(WLR_INFO, "Polkit agent disabled in vela.conf");
            return;
        }
    }
    vela_daemon_start(server, &server->polkit_agent, "the polkit agent", custom, "vela-polkit-agent", "polkit");
}

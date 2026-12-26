// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_POWER_H
#define VELA_POWER_H

#include <stdbool.h>

struct vela_server;
struct vela_buffer;
struct vela_power;

// Kept in the command client, so hangup releases exactly this producer.
struct vela_power_peer {
    bool control;
    bool job;
    bool portal;
    bool portal_idle;
    bool portal_suspend;
};

struct vela_power *vela_power_create(struct vela_server *server);
void vela_power_destroy(struct vela_power *power);
void vela_power_sleep_changed(struct vela_server *server);
void vela_power_activity(struct vela_server *server, bool physical);
bool vela_power_managed(struct vela_server *server);
void vela_power_json(struct vela_server *server, struct vela_buffer *line);
const char *vela_power_command(struct vela_server *server, struct vela_power_peer *peer, bool shell, const char *line);
void vela_power_disconnect(struct vela_server *server, struct vela_power_peer *peer);

#endif

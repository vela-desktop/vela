// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SLEEP_H
#define VELA_SLEEP_H

#include <stdbool.h>
#include <stdint.h>

struct vela_server;
struct vela_sleep;
struct vela_output;

struct vela_sleep_status {
    bool guard; // subscribed, delay acquired and preparation state known
    bool eligible; // active local session, no other active seat
    bool blocked; // logind blocks idle/sleep or its blockers are unknown
    bool dirty; // a newer manager snapshot is needed before committing
    bool covered; // a safe frame presented on every enabled DRM output
    bool pending; // authentication barrier, including recovery
    bool preparing; // observed PrepareForSleep(true)
    bool shutdown;
    bool succeeded;
    bool failed;
    char reason[160]; // why the last request failed, logind's words or empty
    uint64_t transition;
    uint64_t layout;
    uint64_t generation; // lock generation
};

struct vela_sleep *vela_sleep_create(struct vela_server *server);
// Called before the backend starts on a supervised physical restart.
void vela_sleep_restart(struct vela_server *server);
void vela_sleep_destroy(struct vela_sleep *sleep);
struct vela_sleep_status vela_sleep_status(struct vela_server *server);
void vela_sleep_input(struct vela_server *server);
// Request new presentation evidence, including for a previously locked desktop.
void vela_sleep_cover(struct vela_server *server);
// Only after checking the shell, idle and policy generations. Queue the
// noninteractive call and revoke all unlock authority in this turn.
bool vela_sleep_suspend(struct vela_server *server);

void vela_sleep_lock_changed(struct vela_server *server);
void vela_sleep_layout_changed(struct vela_server *server);
void vela_sleep_rendered(struct vela_output *output);
void vela_sleep_presented(struct vela_output *output, uint32_t seq, bool presented);

#endif

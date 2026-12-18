// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TEST_INPUT_H
#define VELA_TEST_INPUT_H

// test-touch and test-pen on the command socket (docs/touch.md §10): real
// wlr_touch and wlr_tablet devices for the functional tests, which go through
// add_device, the mapping and wlr_cursor exactly like hardware. command.c
// refuses them outside headless test sessions (invariant 7).

struct vela_server;
struct vela_buffer;
struct vela_test_input;

// Runs one parsed command and writes its JSON answer ({"ok":true} or
// {"ok":false,"error":"..."}) into `reply`.
void vela_test_input_command(
    struct vela_server *server, const struct vela_test_input *command, struct vela_buffer *reply);
// Removes every test device (at shutdown, after the touch module).
void vela_test_input_destroy(struct vela_server *server);

#endif

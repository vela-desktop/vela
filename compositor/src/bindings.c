// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "bindings.h"

#include "a11y.h"
#include "brightness.h"
#include "keyboard.h"
#include "command_parse.h"
#include "focus.h"
#include "input.h"
#include "interact.h"
#include "lock.h"
#include "output.h"
#include "process.h"
#include "server.h"
#include "shell.h"
#include "snap.h"
#include "switcher.h"
#include "table.h"
#include "util.h"
#include "view.h"
#include "workspace.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <xkbcommon/xkbcommon.h>

// The shell's command, if there is a shell.
static bool shell(struct vela_server *server, const char *line)
{
    vela_shell_send(server, line);
    return true;
}

// The modes the table's rows depend on, as they are now.
static struct vela_modes current_modes(struct vela_server *server)
{
    return (struct vela_modes) {
        .nested = server->nested,
        .color_filter_shortcut = server->a11y->color_filter_shortcut,
        .magnifier = server->a11y->magnifier,
        .switcher = vela_switcher_active(server),
        .numbers = server->input->super_numbers,
    };
}

static bool snap(struct vela_server *server, xkb_keysym_t direction)
{
    struct vela_view *active = vela_views_focused(server);
    if (active) {
        vela_snap_keyboard(server, active, direction);
    }
    return true;
}

// A row of the table (common/shortcuts/table.c): true if the key was used.
static bool run(struct vela_keyboard *keyboard, const struct vela_binding *row, const struct vela_press *press)
{
    struct vela_server *server = keyboard->input->server;
    struct vela_a11y *a11y = server->a11y;
    struct vela_view *active = vela_views_focused(server);
    switch (row->action) {
    case VELA_ACTION_SWITCH_VT:
        if (server->session) {
            wlr_session_change_vt(server->session, (unsigned)(press->typed - XKB_KEY_XF86Switch_VT_1 + 1));
        }
        return true;
    case VELA_ACTION_SHELL: return shell(server, row->arg);
    case VELA_ACTION_BRIGHTNESS_UP:
    case VELA_ACTION_BRIGHTNESS_DOWN:
        vela_brightness_press(keyboard, row->action == VELA_ACTION_BRIGHTNESS_UP ? 1 : -1);
        return true;
    case VELA_ACTION_LOCK: vela_lock_screen(server->lock); return true;
    case VELA_ACTION_QUIT: wl_display_terminate(server->display); return true;
    case VELA_ACTION_TERMINAL: {
        // vela-terminal looks the terminal up (docs/keyboard.md §11): the
        // directories it reads stay out of this loop.
        char command[4200];
        if (vela_find_program("vela-terminal", "common/terminal", command, sizeof(command))) {
            vela_spawn(command);
        }
        return true;
    }
    case VELA_ACTION_CLOSE_WINDOW:
        if (active) {
            vela_view_close(active);
        }
        return true;
    case VELA_ACTION_SWITCHER_NEXT: vela_switcher_step(server, 1); return true;
    case VELA_ACTION_SWITCHER_PREVIOUS: vela_switcher_step(server, -1); return true;
    case VELA_ACTION_SWITCHER_CANCEL: vela_switcher_finish(server, false); return true;
    case VELA_ACTION_DESKTOP_PREVIOUS:
    case VELA_ACTION_DESKTOP_NEXT:
        vela_workspaces_switch(
            server, server->workspaces->current + (row->action == VELA_ACTION_DESKTOP_PREVIOUS ? -1 : 1), true);
        return true;
    case VELA_ACTION_DESKTOP_NEW: vela_workspaces_switch(server, vela_workspaces_add(server), true); return true;
    case VELA_ACTION_DESKTOP_CLOSE: vela_workspaces_remove(server, server->workspaces->current); return true;
    case VELA_ACTION_COLOR_FILTERS: vela_a11y_set_color_filter(a11y, !a11y->color_filter, true); return true;
    case VELA_ACTION_ZOOM_IN: vela_a11y_zoom(a11y, 1); return true;
    case VELA_ACTION_ZOOM_OUT: vela_a11y_zoom(a11y, -1); return true;
    case VELA_ACTION_MAGNIFIER_OFF: vela_a11y_set_magnifier(a11y, false); return true;
    case VELA_ACTION_SNAP_LEFT: return snap(server, XKB_KEY_Left);
    case VELA_ACTION_SNAP_RIGHT: return snap(server, XKB_KEY_Right);
    case VELA_ACTION_SNAP_UP: return snap(server, XKB_KEY_Up);
    case VELA_ACTION_SNAP_DOWN: return snap(server, XKB_KEY_Down);
    case VELA_ACTION_MAXIMIZE:
        if (active) {
            vela_view_set_maximized(active, !active->maximized, true);
        }
        return true;
    case VELA_ACTION_OUTPUT_PREVIOUS:
    case VELA_ACTION_OUTPUT_NEXT:
        if (active) {
            vela_view_move_to_next_output(active, row->action == VELA_ACTION_OUTPUT_NEXT);
        }
        return true;
    case VELA_ACTION_SNAP_LAYOUTS:
        if (active) {
            vela_snap_show_layouts(server, active, true);
        }
        return true;
    case VELA_ACTION_WINDOW_MENU: {
        // Without a window the app keeps Alt+Space.
        if (!active) {
            return false;
        }
        struct wlr_box frame = vela_view_frame_box(active);
        int bar = vela_view_title_bar_height(active) > 0 ? vela_view_title_bar_height(active) : 36;
        vela_window_menu_show(server, active, frame.x + 4, frame.y + bar, true);
        return true;
    }
    // Run elsewhere: the key goes on as it would.
    case VELA_ACTION_TASKBAR_NUMBER:
    case VELA_ACTION_NEXT_LAYOUT: return false;
    }
    return false;
}

bool vela_bindings_handle(struct vela_keyboard *keyboard, const struct vela_press *press, bool *repeats)
{
    struct vela_server *server = keyboard->input->server;
    *repeats = false;
    const struct vela_modes modes = current_modes(server);
    const struct vela_binding *row = vela_binding_find(press, &modes, VELA_STAGE_ALWAYS);
    // The focused app keeps the shortcuts for itself (virtual machine, remote
    // desktop), or the screen is locked: only the keys above are left.
    if (!row && !vela_input_shortcuts_inhibited(server->input) && !server->locked) {
        row = vela_binding_find(press, &modes, VELA_STAGE_BEFORE_DIALOG);
        // The polkit dialog waits for an answer: the other shortcuts (Start,
        // Alt+Tab, Win+D, snap, desktops...) stay off, like Windows' secure
        // desktop. Locking the screen is still possible (above).
        if (!row && !vela_focus_is_modal(server)) {
            row = vela_binding_find(press, &modes, VELA_STAGE_NORMAL);
            // Then the user's own. Settings refuses Vela's combinations; one
            // chosen before Vela took it is Vela's now. The shell reads the
            // file and runs the line: only the combination goes on its
            // socket, never the target.
            const struct vela_input *input = server->input;
            for (size_t i = 0; !row && i < input->custom_count; ++i) {
                if (vela_combo_matches(&input->custom[i].combo, press)) {
                    char line[160];
                    if (vela_format(line, sizeof(line), "shortcut %s", input->custom[i].text)) {
                        vela_shell_send(server, line);
                    }
                    return true;
                }
            }
        }
    }
    if (!row) {
        return false;
    }
    *repeats = row->repeats;
    return run(keyboard, row, press);
}

bool vela_bindings_handle_priority(struct vela_keyboard *keyboard, const struct vela_press *press, bool *repeats)
{
    struct vela_server *server = keyboard->input->server;
    *repeats = false;
    const struct vela_modes modes = current_modes(server);
    const struct vela_binding *row = vela_binding_find(press, &modes, VELA_STAGE_ALWAYS);
    if (!row && !vela_input_shortcuts_inhibited(server->input) && !server->locked) {
        row = vela_binding_find(press, &modes, VELA_STAGE_BEFORE_DIALOG);
    }
    if (!row) {
        return false;
    }
    *repeats = row->repeats;
    return run(keyboard, row, press);
}

void vela_window_menu_show(struct vela_server *server, struct vela_view *view, double lx, double ly, bool keyboard)
{
    if (!view || !view->ext_handle || server->locked || vela_focus_is_modal(server)
        || (vela_views_system_prompt(server) && !vela_view_is_system_prompt(view))) {
        return;
    }
    struct vela_output *output = vela_output_at(server, lx, ly);
    if (!output) {
        output = vela_view_output(view);
    }
    if (!output) {
        return;
    }
    // To the shell: the window, the output and the point in output
    // coordinates.
    struct wlr_box box = vela_output_box(output);
    char line[512];
    snprintf(line, sizeof(line), "window-menu %s %s %d %d %d %d %d", view->ext_handle->identifier,
        output->wlr->name, (int)lround(lx - box.x), (int)lround(ly - box.y), view->maximized ? 1 : 0,
        vela_view_resizable(view) ? 1 : 0, keyboard ? 1 : 0);
    vela_shell_send(server, line);
}

void vela_window_action(
    struct vela_server *server, struct vela_view *view, const struct vela_window_action_args *action)
{
    switch (action->kind) {
    case VELA_WINDOW_ACTION_ACTIVATE:
        // From Task View: bring to front (on its desktop).
        if (view->minimized) {
            vela_view_set_minimized(view, false);
        } else {
            vela_focus_view(server, view);
        }
        break;
    case VELA_WINDOW_ACTION_RESTORE:
        if (view->minimized) {
            vela_view_set_minimized(view, false);
            vela_focus_view(server, view);
        } else if (view->maximized) {
            vela_view_set_maximized(view, false, true);
        } else if (!vela_snap_is_none(view->snap)) {
            vela_view_set_snap(view, vela_snap_none, NULL, true);
        }
        break;
    case VELA_WINDOW_ACTION_MINIMIZE: vela_view_set_minimized(view, true); break;
    case VELA_WINDOW_ACTION_MAXIMIZE: vela_view_set_maximized(view, true, true); break;
    case VELA_WINDOW_ACTION_CLOSE: vela_view_close(view); break;
    case VELA_WINDOW_ACTION_MOVE: vela_interact_begin_keyboard(server, view, VELA_CURSOR_MOVE); break;
    case VELA_WINDOW_ACTION_RESIZE: vela_interact_begin_keyboard(server, view, VELA_CURSOR_RESIZE); break;
    case VELA_WINDOW_ACTION_SNAP_LEFT:
    case VELA_WINDOW_ACTION_SNAP_RIGHT:
        // From Task View: "Snap left/right".
        vela_focus_view(server, view);
        vela_view_set_snap(
            view, action->kind == VELA_WINDOW_ACTION_SNAP_LEFT ? vela_snap_left : vela_snap_right, NULL, true);
        break;
    case VELA_WINDOW_ACTION_SNAP: {
        // From snap layouts and Snap Assist: "snap x0 y0 x1 y1 [quiet
        // [window]]", in twelfths. From Snap Assist also the window it goes
        // next to: together they form a snap group.
        const struct vela_snap tile = { action->snap_x0, action->snap_y0, action->snap_x1, action->snap_y1 };
        if (vela_snap_valid(tile)) {
            if (view->minimized) {
                vela_view_set_minimized(view, false);
            }
            vela_focus_view(server, view);
            vela_view_set_snap(view, tile, NULL, true);
            if (!action->quiet) {
                vela_snap_offer_assist(server, view);
            } else if (action->has_origin) {
                struct vela_view *other;
                wl_list_for_each (other, &server->views, link) {
                    if (other->ext_handle && strcmp(action->origin, other->ext_handle->identifier) == 0) {
                        vela_snap_join_group(server, view, other);
                    }
                }
            }
        }
        break;
    }
    case VELA_WINDOW_ACTION_ACTIVATE_GROUP:
        // The snap group from the taskbar: all its windows to the front.
        vela_snap_activate_group(server, view);
        break;
    case VELA_WINDOW_ACTION_MOVE_TO: vela_workspaces_move_view(server, view, action->workspace); break;
    case VELA_WINDOW_ACTION_MOVE_TO_NEW: vela_workspaces_move_view(server, view, vela_workspaces_add(server)); break;
    case VELA_WINDOW_ACTION_STICKY:
    case VELA_WINDOW_ACTION_UNSTICKY:
        vela_workspaces_set_sticky(server, view, action->kind == VELA_WINDOW_ACTION_STICKY);
        break;
    case VELA_WINDOW_ACTION_APP_STICKY:
    case VELA_WINDOW_ACTION_APP_UNSTICKY:
        vela_workspaces_set_app_sticky(server, vela_view_app_id(view), action->kind == VELA_WINDOW_ACTION_APP_STICKY);
        break;
    case VELA_WINDOW_ACTION_END_TASK: vela_view_end_task(server, view); break;
    case VELA_WINDOW_ACTION_UNKNOWN: break;
    }
}

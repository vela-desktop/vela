// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// X11 apps (Steam, many games, old apps) through Xwayland.
//
// Xwayland starts only when the first X11 app connects. Each of its "managed"
// windows becomes a vela_view like Wayland ones: same animations, snap,
// taskbar and Alt+Tab. "Override-redirect" windows (menus, tooltips,
// drop-downs) go where the app says, above everything, in a layer of their
// own.
//
// The X11 root is in pixels of the outputs (x11_root.h, docs/renderer.md
// §3.9): a game finds the native resolution and is drawn 1:1, and X11 apps
// scale themselves with Xft.dpi. Each window is in pixels of the output it is
// on: 1/scale logical units each (its density).

#include "view.h"

#include "activation.h"
#include "alloc/alloc.h"
#include "interact.h"
#include "focus.h"
#include "bindings.h"
#include "input.h"
#include "listen.h"
#include "output.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "snap.h"
#include "switcher.h"
#include "util.h"
#include "window_icon.h"
#include "wine_recovery.h"
#include "workspace.h"
#include "x11_icon.h"
#include "x11_root.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/config.h>
#include <wlr/util/log.h>

#if WLR_HAS_XWAYLAND

#include <sys/uio.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/xcursor.h>
#include <xcb/xcbext.h>
#include <wlr/xwayland.h>
#include <wlr/xwayland/shell.h>

// Wine publishes the native HWND style as an X11 CARDINAL. Some games switch
// WS_POPUP -> WS_OVERLAPPEDWINDOW without sending EWMH fullscreen requests.
// Only an observed *transition* between those unmistakable styles is a hint,
// not an arbitrary change in location, dimensions, or opaque framebuffer data.
#define WINE_WS_POPUP 0x80000000u
#define WINE_WS_CHILD 0x40000000u
#define WINE_WS_MINIMIZE 0x20000000u
#define WINE_WS_VISIBLE 0x10000000u
#define WINE_WS_CAPTION 0x00c00000u

static bool wine_popup(uint32_t style)
{
    return (style & WINE_WS_POPUP) != 0 && (style & WINE_WS_CAPTION) != WINE_WS_CAPTION;
}

static bool wine_decorated(uint32_t style)
{
    return (style & WINE_WS_POPUP) == 0 && (style & WINE_WS_CAPTION) == WINE_WS_CAPTION;
}

static bool wine_visible(uint32_t style)
{
    return (style & (WINE_WS_VISIBLE | WINE_WS_CHILD | WINE_WS_MINIMIZE)) == WINE_WS_VISIBLE;
}

// XCB property replies can wait for Xwayland. Never wait synchronously in
// wlroots' XWM handler or on the compositor's main loop.
static void request_wine_style(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (!server->xwayland_wine_style_atom || !server->xwayland_property_timer) {
        return;
    }
    if (view->x11_wine_style_pending) {
        // A second PropertyNotify arrived while a read was in flight. Ask
        // again after the response, so the final value is not overlooked.
        view->x11_wine_style_dirty = true;
        return;
    }
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!connection || xcb_connection_has_error(connection)) {
        return;
    }
    xcb_get_property_cookie_t cookie = xcb_get_property(connection, 0, view->x11->window_id,
        server->xwayland_wine_style_atom, XCB_ATOM_CARDINAL, 0, 1);
    view->x11_wine_style_cookie = cookie.sequence;
    view->x11_wine_style_pending = true;
    xcb_flush(connection);
    wl_event_source_timer_update(server->xwayland_property_timer, 1);
}

static void cancel_wine_style(struct vela_view *view)
{
    if (view->x11_wine_style_pending && view->server->xwayland) {
        xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(view->server->xwayland);
        if (connection) {
            xcb_discard_reply(connection, view->x11_wine_style_cookie);
        }
    }
    view->x11_wine_style_pending = false;
    view->x11_wine_style_dirty = false;
    view->x11_wine_style_known = false;
    view->x11_wine_restore_fullscreen = false;
    view->x11_wine_exit_ns = 0;
    view->x11_wine_title_ns = 0;
}

// The state an app asks for before appearing (a game starting fullscreen)
// sits in _NET_WM_STATE before the window maps. wlroots reads that property
// only when it is told it changed, which it isn't when the app set it before
// wlroots watched the window, and when the window maps wlroots writes its own
// state over it. So it is read here at the MapRequest, which wlroots reports
// just before it maps the window: this read is answered before that write.
enum { NET_WM_STATE, NET_WM_STATE_FULLSCREEN, NET_WM_STATE_MAXIMIZED_VERT, NET_WM_STATE_MAXIMIZED_HORZ };

static void request_initial_state(struct vela_view *view)
{
    struct vela_server *server = view->server;
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!server->xwayland_state_atoms[NET_WM_STATE] || !server->xwayland_property_timer || !connection
        || xcb_connection_has_error(connection)) {
        return;
    }
    if (view->x11_initial_state_pending) {
        xcb_discard_reply(connection, view->x11_initial_state_cookie);
    }
    xcb_get_property_cookie_t cookie = xcb_get_property(connection, 0, view->x11->window_id,
        server->xwayland_state_atoms[NET_WM_STATE], XCB_ATOM_ATOM, 0, 32);
    view->x11_initial_state_cookie = cookie.sequence;
    view->x11_initial_state_pending = true;
    view->x11_start_fullscreen = false;
    view->x11_start_maximized = false;
    xcb_flush(connection);
    // handle_map polls the reply and arms the timer once this view is in the list.
}

static void cancel_initial_state(struct vela_view *view)
{
    if (view->x11_initial_state_pending && view->server->xwayland) {
        xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(view->server->xwayland);
        if (connection) {
            xcb_discard_reply(connection, view->x11_initial_state_cookie);
        }
    }
    view->x11_initial_state_pending = false;
    view->x11_start_fullscreen = false;
    view->x11_start_maximized = false;
}

// Ask Xwayland's X-Resource extension (XResQueryClientIds, opcode 4) for the
// peer PID recorded on the client's Unix socket (LOCAL_CLIENT_PID = 2), so
// security checks do not trust client-writable _NET_WM_PID.
static void request_client_pid(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (!server->xwayland_xres_opcode || !server->xwayland_property_timer || view->x11_client_pid > 0
        || view->x11_client_pid_pending) {
        return;
    }
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!connection || xcb_connection_has_error(connection)) {
        return;
    }
    struct {
        uint8_t major_opcode;
        uint8_t minor_opcode;
        uint16_t length;
        uint32_t num_specs;
        uint32_t client;
        uint32_t mask;
    } req_data = {
        .major_opcode = server->xwayland_xres_opcode,
        .minor_opcode = 4,
        .length = 4,
        .num_specs = 1,
        .client = view->x11->window_id,
        .mask = 2,
    };
    // xcb_send_request uses vector[-1] and vector[-2] internally.
    struct iovec iov[3] = {
        [2] = { .iov_base = &req_data, .iov_len = sizeof(req_data) },
    };
    static const xcb_protocol_request_t req = {
        .count = 1,
        .ext = NULL,
        .opcode = 0,
        .isvoid = 0,
    };
    unsigned int seq = xcb_send_request(connection, XCB_REQUEST_RAW | XCB_REQUEST_CHECKED, &iov[2], &req);
    if (seq == 0) {
        return;
    }
    view->x11_client_pid_cookie = seq;
    view->x11_client_pid_pending = true;
    xcb_flush(connection);
    wl_event_source_timer_update(server->xwayland_property_timer, 1);
}

static void cancel_client_pid(struct vela_view *view)
{
    if (view->x11_client_pid_pending && view->server->xwayland) {
        xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(view->server->xwayland);
        if (connection) {
            xcb_discard_reply(connection, view->x11_client_pid_cookie);
        }
    }
    view->x11_client_pid_pending = false;
    view->x11_pending_activate = false;
}

static bool poll_client_pid(struct vela_view *view, xcb_connection_t *connection)
{
    xcb_generic_reply_t *reply = NULL;
    xcb_generic_error_t *error = NULL;
    if (!xcb_poll_for_reply(connection, view->x11_client_pid_cookie, (void **)&reply, &error)) {
        return true;
    }
    view->x11_client_pid_pending = false;
    if (!error && reply) {
        const uint8_t *bytes = (const uint8_t *)reply;
        const size_t total = 32 + (size_t)reply->length * 4;
        uint32_t num_ids = 0;
        memcpy(&num_ids, bytes + 8, sizeof(num_ids));
        size_t off = 32;
        for (uint32_t i = 0; i < num_ids && off + 12 <= total; ++i) {
            uint32_t mask = 0;
            uint32_t value_len = 0;
            memcpy(&mask, bytes + off + 4, sizeof(mask));
            memcpy(&value_len, bytes + off + 8, sizeof(value_len));
            off += 12;
            if ((size_t)value_len > total - off) {
                break;
            }
            size_t padded = ((size_t)value_len + 3u) & ~(size_t)3u;
            if (padded > total - off) {
                break;
            }
            if ((mask & 2u) && value_len >= sizeof(uint32_t)) {
                uint32_t pid = 0;
                memcpy(&pid, bytes + off, sizeof(pid));
                if (pid > 1 && pid <= (uint32_t)INT32_MAX) {
                    view->x11_client_pid = (pid_t)pid;
                    break;
                }
            }
            off += padded;
        }
    }
    free(reply);
    free(error);
    if (view->x11_pending_activate) {
        view->x11_pending_activate = false;
        if (view->mapped) {
            vela_activation_request_x11(view);
        }
    }
    return false;
}

static void apply_initial_state(struct vela_view *view, const xcb_get_property_reply_t *reply)
{
    const uint32_t *atoms = view->server->xwayland_state_atoms;
    const xcb_atom_t *state = xcb_get_property_value(reply);
    int count = xcb_get_property_value_length(reply) / (int)sizeof(*state);
    bool vert = false;
    bool horz = false;
    for (int i = 0; i < count; i++) {
        view->x11_start_fullscreen |= state[i] == atoms[NET_WM_STATE_FULLSCREEN];
        vert |= state[i] == atoms[NET_WM_STATE_MAXIMIZED_VERT];
        horz |= state[i] == atoms[NET_WM_STATE_MAXIMIZED_HORZ];
    }
    view->x11_start_maximized = vert || horz;
    if (!view->mapped) {
        return; // handle_map applies it
    }
    if (view->x11_start_fullscreen && !view->fullscreen) {
        vela_view_set_fullscreen(view, true);
    } else if (view->x11_start_maximized && !view->maximized && !view->fullscreen) {
        vela_view_set_maximized(view, true, true);
    }
}

static void apply_wine_style(struct vela_view *view, uint32_t style)
{
    uint32_t previous = view->x11_wine_style;
    bool known = view->x11_wine_style_known;
    view->x11_wine_style = style;
    view->x11_wine_style_known = true;
    if (!known || previous == style) {
        return;
    }
    if (wine_popup(previous) && wine_decorated(style) && view->fullscreen) {
        wlr_log(WLR_INFO, "Xwayland: Wine popup -> decorated, exiting stale fullscreen for window 0x%x",
            (unsigned)view->x11->window_id);
        vela_view_set_fullscreen(view, false);
        if (wine_visible(previous) && wine_visible(style)) {
            view->x11_wine_exit_ns = vela_now_ns();
        }
        view->x11_wine_restore_fullscreen = true;
    } else if (!wine_popup(previous) && wine_popup(style) && !view->fullscreen
        && view->x11_wine_restore_fullscreen) {
        // Wine may pass through a non-popup intermediate style before its
        // final WS_POPUP. Only undo a Wine fullscreen exit we initiated;
        // an arbitrary WS_POPUP does not request fullscreen.
        wlr_log(WLR_INFO, "Xwayland: Wine windowed -> popup, restoring fullscreen for window 0x%x",
            (unsigned)view->x11->window_id);
        vela_view_set_fullscreen(view, true);
    }
}

static void wake_window_manager(struct vela_server *server);

// Returns whether it is still waiting for the reply. Polling reads from the
// window manager's socket outside its event handler, so it can leave events in
// xcb's queue: whoever polls wakes the window manager afterwards.
static bool poll_initial_state(struct vela_view *view, xcb_connection_t *connection)
{
    xcb_get_property_reply_t *reply = NULL;
    xcb_generic_error_t *error = NULL;
    if (!xcb_poll_for_reply(connection, view->x11_initial_state_cookie, (void **)&reply, &error)) {
        return true;
    }
    view->x11_initial_state_pending = false;
    if (!error && reply && reply->type == XCB_ATOM_ATOM && reply->format == 32) {
        apply_initial_state(view, reply);
    }
    free(reply);
    free(error);
    return false;
}

static void publish_resources(struct vela_server *server);

// The root's resources changed (xrdb): read them, without waiting.
static void request_resources(struct vela_server *server)
{
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!server->xwayland_property_timer || !connection || xcb_connection_has_error(connection)) {
        return;
    }
    if (server->xwayland_resources_pending) {
        xcb_discard_reply(connection, server->xwayland_resources_cookie);
    }
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    // Up to 256 KiB, in 32-bit units: more than any resource database.
    xcb_get_property_cookie_t cookie = xcb_get_property(connection, 0, screen->root, XCB_ATOM_RESOURCE_MANAGER,
        XCB_ATOM_STRING, 0, 65536);
    server->xwayland_resources_cookie = cookie.sequence;
    server->xwayland_resources_pending = true;
    xcb_flush(connection);
    wl_event_source_timer_update(server->xwayland_property_timer, 1);
}

// Returns whether it is still waiting. Whoever replaced the resources without
// Xft.dpi gets ours back; one they set themselves stays.
static bool poll_resources(struct vela_server *server, xcb_connection_t *connection)
{
    xcb_get_property_reply_t *reply = NULL;
    xcb_generic_error_t *error = NULL;
    if (!xcb_poll_for_reply(connection, server->xwayland_resources_cookie, (void **)&reply, &error)) {
        return true;
    }
    server->xwayland_resources_pending = false;
    // What doesn't fit in one read is left alone: appending again would not
    // be seen either.
    bool set = !error && reply && reply->format == 8
        && (reply->bytes_after > 0
            || vela_x11_resources_set_dpi(xcb_get_property_value(reply),
                (size_t)xcb_get_property_value_length(reply)));
    if (!error && !set) {
        server->xwayland_dpi = 0;
        server->xwayland_cursor_pixels = 0;
        publish_resources(server);
    }
    free(reply);
    free(error);
    return false;
}

// Unlike the small state properties above, every _NET_WM_ICON reply can
// occupy two MiB. Keep one read in flight across all windows, with one
// queue entry per mapped view, even during a burst of PropertyNotify.
static void request_icon(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (!view->mapped || !server->xwayland_icon_atom || !server->xwayland_property_timer
        || !wl_list_empty(&view->x11_icon_link)) {
        return;
    }
    if (!server->xwayland_icon_pending && wl_list_empty(&server->xwayland_icons)) {
        wl_event_source_timer_update(server->xwayland_property_timer, 1);
    }
    wl_list_insert(server->xwayland_icons.prev, &view->x11_icon_link);
}

static void handle_set_icon(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_X11_SET_ICON]);
    request_icon(view);
}

static void cancel_icon(struct vela_view *view)
{
    wl_list_remove(&view->x11_icon_link);
    wl_list_init(&view->x11_icon_link);
    if (view->server->xwayland_icon_view == view) {
        // Drain the cancelled reply before issuing another, even on remap.
        view->server->xwayland_icon_view = NULL;
    }
}

static bool poll_icons(struct vela_server *server, xcb_connection_t *connection)
{
    if (server->xwayland_icon_pending) {
        xcb_get_property_reply_t *reply = NULL;
        xcb_generic_error_t *error = NULL;
        if (!xcb_poll_for_reply(connection, server->xwayland_icon_cookie, (void **)&reply, &error)) {
            return true;
        }
        // A missing, malformed or truncated property clears the previous icon.
        struct vela_x11_icon icon = { 0 };
        if (server->xwayland_icon_view && !error && reply && reply->type == XCB_ATOM_CARDINAL && reply->format == 32
            && !reply->bytes_after && reply->value_len == reply->length) {
            icon = vela_x11_icon_choose(xcb_get_property_value(reply), reply->value_len);
        }
        vela_window_icon_complete_x11(server, icon);
        free(reply);
        free(error);
    }
    if (wl_list_empty(&server->xwayland_icons)) {
        return false;
    }
    struct vela_view *view = wl_container_of(server->xwayland_icons.next, view, x11_icon_link);
    wl_list_remove(&view->x11_icon_link);
    wl_list_init(&view->x11_icon_link);
    xcb_get_property_cookie_t cookie = xcb_get_property(
        connection, 0, view->x11->window_id, server->xwayland_icon_atom, XCB_ATOM_CARDINAL, 0, VELA_X11_ICON_MAX_WORDS);
    server->xwayland_icon_cookie = cookie.sequence;
    server->xwayland_icon_view = view;
    server->xwayland_icon_pending = true;
    xcb_flush(connection);
    return true;
}

#define PROPERTY_RETRY_MS 5

static int poll_property_replies(void *data)
{
    struct vela_server *server = data;
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!connection || xcb_connection_has_error(connection)) {
        return 0;
    }
    bool waiting = false;
    bool polled = false;
    if (server->xwayland_resources_pending) {
        waiting |= poll_resources(server, connection);
        polled = true;
    }
    if (server->xwayland_icon_pending || !wl_list_empty(&server->xwayland_icons)) {
        waiting |= poll_icons(server, connection);
        polled = true;
    }
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (view->x11 && view->x11_initial_state_pending) {
            waiting |= poll_initial_state(view, connection);
            polled = true;
        }
        if (view->x11 && view->x11_client_pid_pending) {
            waiting |= poll_client_pid(view, connection);
            polled = true;
        }
        if (!view->x11 || !view->x11_wine_style_pending) {
            continue;
        }
        // Proton waits for its Motif title update before requesting the
        // fullscreen exit. Give that request one poll interval to arrive.
        // An early ConfigureNotify can replace the size it intends to send.
        if (view->fullscreen && view->x11_wine_title_ns
            && vela_now_ns() - view->x11_wine_title_ns < PROPERTY_RETRY_MS * 1000000LL) {
            waiting = true;
            continue;
        }
        polled = true;
        xcb_get_property_reply_t *reply = NULL;
        xcb_generic_error_t *error = NULL;
        if (!xcb_poll_for_reply(connection, view->x11_wine_style_cookie, (void **)&reply, &error)) {
            waiting = true;
            continue;
        }
        view->x11_wine_style_pending = false;
        bool valid = !error && reply && reply->type == XCB_ATOM_CARDINAL
            && reply->format == 32 && xcb_get_property_value_length(reply) == sizeof(uint32_t);
        if (valid) {
            uint32_t style;
            memcpy(&style, xcb_get_property_value(reply), sizeof(style));
            // Keep the first sample as a baseline, but never switch modes
            // on a reply superseded while waiting for the client's request.
            if (!view->x11_wine_style_dirty || !view->x11_wine_style_known) {
                apply_wine_style(view, style);
            }
        } else {
            view->x11_wine_style_known = false;
            view->x11_wine_restore_fullscreen = false;
            view->x11_wine_exit_ns = 0;
            view->x11_wine_title_ns = 0;
        }
        free(reply);
        free(error);
        if (view->x11_wine_style_dirty) {
            view->x11_wine_style_dirty = false;
            request_wine_style(view);
            waiting = true;
        }
    }
    if (waiting) {
        wl_event_source_timer_update(server->xwayland_property_timer, PROPERTY_RETRY_MS);
    }
    if (polled) {
        wake_window_manager(server);
    }
    return 0;
}

// Wine withdraws a visible HWND before configuring it outside the virtual
// desktop. Moving the withdrawn X window alone won't make Wine map it again.
// Only the foreground fullscreen popup can be in this transition. Its view
// leaves server->views on unmap but lives until the X window goes away.
static bool recent_exit(int64_t when)
{
    return when && vela_now_ns() - when < VELA_WINE_EXIT_MS * 1000000LL;
}

struct vela_wine_recovery {
    struct vela_view *view;
    struct wl_event_source *timer;
    struct wl_listener focus;
    int64_t deadline;
    uint64_t workspace;
    uint64_t switch_serial;
    char output[64];
    bool gained_title;
    bool moved;
    bool pending;
    bool remapping;
    xcb_get_window_attributes_cookie_t attributes;
    xcb_get_property_cookie_t style;
};

static void discard_recovery_reads(struct vela_wine_recovery *recovery)
{
    if (!recovery->pending) {
        return;
    }
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(recovery->view->server->xwayland);
    if (connection) {
        xcb_discard_reply(connection, recovery->attributes.sequence);
        xcb_discard_reply(connection, recovery->style.sequence);
    }
    recovery->pending = false;
}

static void cancel_recovery(struct vela_view *view)
{
    struct vela_wine_recovery *recovery = view->server->wine_recovery;
    if (!recovery || recovery->view != view) {
        return;
    }
    view->server->wine_recovery = NULL;
    discard_recovery_reads(recovery);
    vela_unlisten(&recovery->focus);
    wl_event_source_remove(recovery->timer);
    free(recovery);
}

static void recovery_focus_changed(struct wl_listener *listener, void *data)
{
    struct vela_wine_recovery *recovery = wl_container_of(listener, recovery, focus);
    cancel_recovery(recovery->view);
}

static bool outside_x11_outputs(struct vela_server *server, const struct wlr_box *box)
{
    struct vela_output *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        const struct vela_x11_output *o = vela_x11_root_output(server->x11_root, output->wlr);
        if (o && box->x < o->root_x + o->pixel_width && box->x + box->width > o->root_x
            && box->y < o->root_y + o->pixel_height && box->y + box->height > o->root_y) {
            return false;
        }
    }
    return true;
}

static bool recovery_allowed(struct vela_view *view)
{
    struct vela_server *server = view->server;
    struct wlr_xwayland_surface *x11 = view->x11;
    return !server->locked && !server->focused_layer && !vela_focus_is_modal(server)
        && !vela_views_system_prompt(server) && !x11->override_redirect && !x11->parent && !x11->below
        && !x11->skip_taskbar && !x11->minimized;
}

static bool same_desktop(const struct vela_wine_recovery *recovery)
{
    const struct vela_workspaces *ws = recovery->view->server->workspaces;
    return ws->switch_serial == recovery->switch_serial && ws->desktops[ws->current].id == recovery->workspace;
}

// Intermediate geometry or a popup style can precede the final change.
// Wait for another event without polling or renewing the exit deadline.
static void wait_for_recovery_change(struct vela_wine_recovery *recovery)
{
    int64_t remaining = recovery->deadline - vela_now_ns();
    wl_event_source_timer_update(recovery->timer, remaining > 0 ? (int)(remaining / 1000000) + 1 : 1);
}

static int check_recovery(void *data)
{
    struct vela_wine_recovery *recovery = data;
    struct vela_view *view = recovery->view;
    struct vela_server *server = view->server;
    struct wlr_xwayland_surface *x11 = view->x11;
    struct vela_output *output = vela_output_named(server, recovery->output);
    const struct vela_x11_output *o = output ? vela_x11_root_output(server->x11_root, output->wlr) : NULL;
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    struct wlr_box box = view->x11_initial;
    if (!vela_wine_can_poll(recovery->pending, recovery->deadline - vela_now_ns()) || !connection
        || xcb_connection_has_error(connection) || !o || view->mapped || !x11->withdrawn || !same_desktop(recovery)
        || !recovery_allowed(view) || !outside_x11_outputs(server, &box)) {
        cancel_recovery(view);
        return 0;
    }
    // Poll the last request first. Its reply also puts the earlier one in
    // XCB's queue. Neither read may block the compositor.
    xcb_get_property_reply_t *style = NULL;
    if (!xcb_poll_for_reply(connection, recovery->style.sequence, (void **)&style, NULL)) {
        wake_window_manager(server);
        wl_event_source_timer_update(recovery->timer, PROPERTY_RETRY_MS);
        return 0;
    }
    xcb_get_window_attributes_reply_t *attributes = NULL;
    if (!xcb_poll_for_reply(connection, recovery->attributes.sequence, (void **)&attributes, NULL)) {
        xcb_discard_reply(connection, recovery->attributes.sequence);
    }
    recovery->pending = false;
    wake_window_manager(server);
    uint32_t value = 0;
    if (style && style->type == XCB_ATOM_CARDINAL && style->format == 32 && !style->bytes_after
        && xcb_get_property_value_length(style) == sizeof(value)) {
        memcpy(&value, xcb_get_property_value(style), sizeof(value));
    }
    bool candidate = attributes && attributes->map_state == XCB_MAP_STATE_UNMAPPED && !attributes->override_redirect
        && wine_visible(value);
    free(attributes);
    free(style);
    if (!candidate) {
        cancel_recovery(view);
        return 0;
    }
    // Some Proton versions keep publishing WS_POPUP until the window
    // remaps. Require an actual change from no title to a requested title
    // during this exit. A popup that always had decorations doesn't count.
    bool title =
        recovery->gained_title && wine_popup(value) && x11->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
    if (!wine_decorated(value) && !title) {
        wait_for_recovery_change(recovery);
        return 0;
    }

    // One map, on the old output, through the normal placement and focus
    // path. Move first so Xwayland already sees a drawable window.
    box.x = o->root_x + (o->pixel_width - box.width) / 2;
    box.y = o->root_y + (o->pixel_height - box.height) / 2;
    wlr_xwayland_surface_configure(x11, box.x, box.y, box.width, box.height);
    view->x11_sent = view->x11_initial = box;
    // A MapWindow already sent cannot be recalled. Retain the destination
    // even if focus changes or the client is slow to post its first buffer.
    view->x11_remap_workspace = recovery->workspace;
    snprintf(view->initial_output_name, sizeof(view->initial_output_name), "%s", recovery->output);
    recovery->remapping = true;
    xcb_map_window(connection, x11->window_id);
    xcb_flush(connection);
    wl_event_source_timer_update(recovery->timer, VELA_WINE_EXIT_MS);
    return 0;
}

static void watch_withdrawal(struct vela_view *view, struct vela_output *output, bool gained_title)
{
    struct vela_server *server = view->server;
    if (server->wine_recovery) {
        cancel_recovery(server->wine_recovery->view);
    }
    struct vela_wine_recovery *recovery = VELA_NEW(struct vela_wine_recovery);
    recovery->timer = wl_event_loop_add_timer(server->loop, check_recovery, recovery);
    if (!recovery->timer) {
        free(recovery);
        return;
    }
    server->wine_recovery = recovery;
    recovery->view = view;
    recovery->gained_title = gained_title;
    recovery->deadline = vela_now_ns() + VELA_WINE_EXIT_MS * 1000000LL;
    struct vela_workspaces *ws = server->workspaces;
    recovery->workspace = ws->desktops[ws->current].id;
    recovery->switch_serial = ws->switch_serial;
    snprintf(recovery->output, sizeof(recovery->output), "%s", output->wlr->name);
    // The automatic refocus on unmap has finished. Don't undo a later switch.
    vela_listen(&server->seat->keyboard_state.events.focus_change, &recovery->focus, recovery_focus_changed);
    wl_event_source_timer_update(recovery->timer, VELA_WINE_EXIT_MS);
}

static void recovery_changed(struct vela_wine_recovery *recovery)
{
    if (!recovery->moved || recovery->remapping) {
        return;
    }
    struct vela_view *view = recovery->view;
    struct vela_server *server = view->server;
    int delay = vela_wine_first_poll_ms(recovery->deadline - vela_now_ns());
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!delay || !same_desktop(recovery) || !connection || xcb_connection_has_error(connection)) {
        cancel_recovery(view);
        return;
    }
    // Supersede both replies together. Waiting to issue these reads could
    // lose a change reported just before the withdrawal deadline.
    discard_recovery_reads(recovery);
    if (!outside_x11_outputs(server, &view->x11_initial)) {
        wait_for_recovery_change(recovery);
        return;
    }
    xcb_window_t window = view->x11->window_id;
    recovery->attributes = xcb_get_window_attributes(connection, window);
    recovery->style =
        xcb_get_property(connection, 0, window, server->xwayland_wine_style_atom, XCB_ATOM_CARDINAL, 0, 1);
    recovery->pending = true;
    xcb_flush(connection);
    wl_event_source_timer_update(recovery->timer, delay);
}

// Wine waits for a new _NET_WM_STATE notification before sending its
// windowed geometry. If we acted on the style first, wlroots sees no
// change and emits no request_fullscreen. Acknowledge the matching state
// without replaying the transition or clearing the Wine restore hint.
static void acknowledge_wine_fullscreen(struct vela_server *server, const xcb_client_message_event_t *event)
{
    const uint32_t *atoms = server->xwayland_state_atoms;
    const uint32_t *data = event->data.data32;
    if (event->format != 32 || !atoms[NET_WM_STATE] || event->type != atoms[NET_WM_STATE]
        || !atoms[NET_WM_STATE_FULLSCREEN] || data[1] != atoms[NET_WM_STATE_FULLSCREEN] || data[2] != XCB_ATOM_NONE
        || data[0] > 1) {
        return; // leave toggles and changes involving two states to wlroots
    }
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->x11 && view->x11->window_id == event->window) {
            if (view->x11_wine_style_known && view->fullscreen == (data[0] == 1)
                && view->x11->fullscreen == view->fullscreen) {
                wlr_xwayland_surface_set_fullscreen(view->x11, view->fullscreen);
            }
            return;
        }
    }
}

// Called before wlroots processes the event. Always let its XWM see it too.
static bool handle_x11_event(struct wlr_xwayland *xwayland, xcb_generic_event_t *event)
{
    struct vela_server *server = xwayland->data;
    if ((event->response_type & 0x7f) == XCB_CLIENT_MESSAGE) {
        acknowledge_wine_fullscreen(server, (const xcb_client_message_event_t *)event);
        return false;
    }
    if ((event->response_type & 0x7f) != XCB_PROPERTY_NOTIFY) {
        return false;
    }
    const xcb_property_notify_event_t *property = (const xcb_property_notify_event_t *)event;
    if (property->atom == XCB_ATOM_RESOURCE_MANAGER) {
        request_resources(server);
        return false;
    }
    // Deletion need not emit set_icon. Read again in case the client has
    // already replaced the property.
    bool icon_removed = server->xwayland_icon_atom && property->atom == server->xwayland_icon_atom
        && property->state == XCB_PROPERTY_DELETE;
    bool wine_style = server->xwayland_wine_style_atom && property->atom == server->xwayland_wine_style_atom;
    if (!icon_removed && !wine_style) {
        return false;
    }
    if (wine_style && server->wine_recovery && server->wine_recovery->view->x11->window_id == property->window) {
        recovery_changed(server->wine_recovery);
    }
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (view->x11 && view->x11->window_id == property->window) {
            if (icon_removed) {
                request_icon(view);
            } else {
                request_wine_style(view);
            }
            break;
        }
    }
    return false;
}

// ------------------------------------------------------ root coordinates --

// From the layout to the root and back, through the output `o` (NULL: no root
// yet, the two coincide).
static void to_root(const struct vela_x11_output *o, double lx, double ly, double *x, double *y)
{
    if (o) {
        vela_x11_from_logical(o, lx, ly, x, y);
    } else {
        *x = lx;
        *y = ly;
    }
}

static void from_root(const struct vela_x11_output *o, double x, double y, double *lx, double *ly)
{
    if (o) {
        vela_x11_to_logical(o, x, y, lx, ly);
    } else {
        *lx = x;
        *ly = y;
    }
}

static double density_of(const struct vela_x11_output *o)
{
    return o ? o->scale : 1.0;
}

// The output in the root that holds a logical point, or else the nearest one.
static const struct vela_x11_output *root_output_at(struct vela_server *server, double lx, double ly)
{
    double x = lx;
    double y = ly;
    wlr_output_layout_closest_point(server->output_layout, NULL, lx, ly, &x, &y);
    struct vela_output *output = vela_output_at(server, x, y);
    return output ? vela_x11_root_output(server->x11_root, output->wlr) : NULL;
}

static double view_density(const struct vela_view *view)
{
    return view->x11_density > 0.0 ? view->x11_density : 1.0;
}

// The window passes onto an output with another scale: it keeps its logical
// size, so it gets as many pixels as it takes there.
static void set_view_density(struct vela_view *view, double density)
{
    if (view->x11_width <= 0.0 && view->x11->width > 0) {
        view->x11_width = view->x11->width / view_density(view);
        view->x11_height = view->x11->height / view_density(view);
    }
    view->x11_density = density;
    if (view->x11->surface) {
        vela_surface_set_density(view->x11->surface, density);
    }
}

// Fixed windows follow the output they were placed on. Until Xwayland
// acknowledges the resize, its old frame can span the next output.
static const struct vela_x11_output *view_root_output(struct vela_view *view)
{
    if (view->fullscreen || view->maximized || !vela_snap_is_none(view->snap)) {
        struct vela_output *output = vela_view_output(view);
        return output ? vela_x11_root_output(view->server->x11_root, output->wlr) : NULL;
    }
    struct wlr_box frame = vela_view_frame_box(view);
    return root_output_at(view->server, frame.x + frame.width / 2.0, frame.y + frame.height / 2.0);
}

// -------------------------------------------- menus, tooltips, drop-downs --

// An X11 menu, tooltip or drop-down: no window manager, the app chooses the
// position (in global coordinates).
struct unmanaged {
    struct vela_server *server;
    struct wlr_xwayland_surface *x11;
    struct vela_tree *tree;
    struct vela_surface_node *surface_node;
    struct wl_listener associate;
    struct wl_listener dissociate;
    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener set_geometry;
    struct wl_listener request_configure;
    struct wl_listener set_override_redirect;
    struct wl_listener request_below;
    struct wl_listener destroy;
};

static struct vela_view *view_create(struct vela_server *server, struct wlr_xwayland_surface *x11);
static void handle_associate(struct wl_listener *listener, void *data);
static void handle_map(struct wl_listener *listener, void *data);
static void update_urgency(struct vela_view *view);

// A BELOW backdrop must render behind fullscreen windows even when Wine
// changes it to override-redirect while mapped. Ordinary menus stay on top.
static void unmanaged_restack(struct unmanaged *menu)
{
    struct vela_tree *layer = menu->x11->below
        ? menu->server->layers.windows : menu->server->layers.x11_popups;
    vela_node_reparent(&menu->tree->node, layer);
    if (menu->x11->below) {
        // The tree is already a child, so the list cannot be empty.
        struct vela_node *bottom = wl_container_of(layer->children.next, bottom, link);
        if (bottom != &menu->tree->node) {
            vela_node_place_below(&menu->tree->node, bottom);
        }
    } else {
        vela_node_raise_to_top(&menu->tree->node);
    }
}

// Where the app puts it, on the output holding its center; in pixels of that
// output.
static void unmanaged_place(struct unmanaged *menu)
{
    struct wlr_xwayland_surface *x11 = menu->x11;
    const struct vela_x11_output *o
        = vela_x11_root_output_at(menu->server->x11_root, x11->x + x11->width / 2.0, x11->y + x11->height / 2.0);
    double lx = 0.0;
    double ly = 0.0;
    from_root(o, x11->x, x11->y, &lx, &ly);
    vela_node_set_position(&menu->tree->node, lx, ly);
    if (x11->surface) {
        vela_surface_set_density(x11->surface, density_of(o));
    }
}

static void handle_unmanaged_map(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, map);
    struct vela_server *server = menu->server;
    unmanaged_place(menu);
    unmanaged_restack(menu);
    vela_node_set_enabled(&menu->tree->node, true);
    // BELOW backdrops must not steal keyboard focus from the game, and an X11
    // override-redirect window must never take focus while locked, over a
    // modal layer or system prompt, or from a non-XWayland client.
    struct wlr_surface *focused = server->seat->keyboard_state.focused_surface;
    if (!menu->x11->below && !server->locked && !vela_focus_is_modal(server) && !vela_views_system_prompt(server)
        && focused && wlr_xwayland_surface_try_from_wlr_surface(focused)
        && wlr_xwayland_surface_override_redirect_wants_focus(menu->x11)) {
        vela_input_keyboard_enter(server->input, menu->x11->surface);
    }
}

static void handle_unmanaged_request_below(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, request_below);
    unmanaged_restack(menu);
    if (menu->x11->below && menu->x11->surface
        && menu->server->seat->keyboard_state.focused_surface == menu->x11->surface) {
        vela_focus_refocus(menu->server);
    }
}

static void handle_unmanaged_unmap(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, unmap);
    vela_node_set_enabled(&menu->tree->node, false);
    if (menu->server->seat->keyboard_state.focused_surface == menu->x11->surface) {
        vela_focus_refocus(menu->server);
    }
}

// wlroots maps an X11 surface at the first commit with a buffer after the
// X window and the Wayland surface are paired. The pairing message can
// arrive after Xwayland has already committed the window's content; then
// no further commit comes (Xwayland waits for a frame callback that an
// unmapped surface never gets) and the window would never show.
static void map_if_drawn(struct wlr_surface *surface)
{
    if (!surface->mapped && wlr_surface_has_buffer(surface)) {
        wlr_surface_map(surface);
    }
}

static void handle_unmanaged_associate(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, associate);
    menu->surface_node = vela_surface_node_create(menu->tree, menu->x11->surface);
    unmanaged_place(menu);
    vela_listen(&menu->x11->surface->events.map, &menu->map, handle_unmanaged_map);
    vela_listen(&menu->x11->surface->events.unmap, &menu->unmap, handle_unmanaged_unmap);
    map_if_drawn(menu->x11->surface);
}

static void handle_unmanaged_dissociate(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, dissociate);
    vela_unlisten(&menu->map);
    vela_unlisten(&menu->unmap);
    if (menu->surface_node) {
        vela_node_destroy(&menu->surface_node->node);
        menu->surface_node = NULL;
    }
}

static void handle_unmanaged_set_geometry(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, set_geometry);
    unmanaged_place(menu);
}

static void handle_unmanaged_request_configure(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, request_configure);
    struct wlr_xwayland_surface_configure_event *event = data;
    wlr_xwayland_surface_configure(menu->x11, event->x, event->y, event->width, event->height);
}

static void handle_unmanaged_destroy(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, destroy);
    vela_unlisten(&menu->associate);
    vela_unlisten(&menu->dissociate);
    vela_unlisten(&menu->map);
    vela_unlisten(&menu->unmap);
    vela_unlisten(&menu->set_geometry);
    vela_unlisten(&menu->request_configure);
    vela_unlisten(&menu->set_override_redirect);
    vela_unlisten(&menu->request_below);
    vela_unlisten(&menu->destroy);
    if (menu->surface_node) {
        vela_node_destroy(&menu->surface_node->node);
    }
    vela_node_destroy(&menu->tree->node);
    free(menu);
}

// Wine creates some windows override-redirect and makes them managed later
// (its fullscreen backdrop), or back: the window changes kind, keeping its
// surface and its map state.
static void handle_unmanaged_set_override_redirect(struct wl_listener *listener, void *data)
{
    struct unmanaged *menu = wl_container_of(listener, menu, set_override_redirect);
    struct vela_server *server = menu->server;
    struct wlr_xwayland_surface *x11 = menu->x11;
    // Only promote a surface which really became managed. The notification
    // can also arrive when X11 reapplies the current window attributes.
    if (x11->override_redirect) {
        return;
    }
    bool mapped = x11->surface && x11->surface->mapped;
    if (mapped) {
        handle_unmanaged_unmap(&menu->unmap, NULL);
    }
    handle_unmanaged_destroy(&menu->destroy, NULL);
    struct vela_view *view = view_create(server, x11);
    if (x11->surface) {
        handle_associate(&view->listeners[VELA_VIEW_ASSOCIATE], NULL);
        if (mapped) {
            handle_map(&view->listeners[VELA_VIEW_MAP], NULL);
        }
    }
}

static struct unmanaged *unmanaged_create(struct vela_server *server, struct wlr_xwayland_surface *x11)
{
    struct unmanaged *menu = VELA_NEW(struct unmanaged);
    menu->server = server;
    menu->x11 = x11;
    menu->tree = vela_tree_create(server->layers.x11_popups);
    vela_node_set_enabled(&menu->tree->node, false);
    wl_list_init(&menu->map.link);
    wl_list_init(&menu->unmap.link);
    vela_listen(&x11->events.associate, &menu->associate, handle_unmanaged_associate);
    vela_listen(&x11->events.dissociate, &menu->dissociate, handle_unmanaged_dissociate);
    vela_listen(&x11->events.set_geometry, &menu->set_geometry, handle_unmanaged_set_geometry);
    vela_listen(&x11->events.request_configure, &menu->request_configure, handle_unmanaged_request_configure);
    vela_listen(&x11->events.set_override_redirect, &menu->set_override_redirect,
        handle_unmanaged_set_override_redirect);
    vela_listen(&x11->events.request_below, &menu->request_below, handle_unmanaged_request_below);
    vela_listen(&x11->events.destroy, &menu->destroy, handle_unmanaged_destroy);
    return menu;
}

// ----------------------------------------------------------- X11 windows --

void vela_view_sync_x11(struct vela_view *view)
{
    struct wlr_xwayland_surface *x11 = view->x11;
    if (!x11 || !x11->surface) {
        return;
    }
    const struct vela_x11_output *o = view_root_output(view);
    if (density_of(o) != view_density(view)) {
        set_view_density(view, density_of(o));
    }
    double d = view_density(view);
    double x = 0.0;
    double y = 0.0;
    to_root(o, view->tree->node.x, view->tree->node.y, &x, &y);
    struct wlr_box wanted = { .x = (int)lround(x), .y = (int)lround(y) };
    if (view->fullscreen && o) {
        // At 150%, 2560 native pixels extend 2/3 of a logical unit past
        // the layout edge at 1706. Keep the native RandR size but confine
        // drawing and hits to the same output as the logical frame.
        vela_tree_set_output_box(view->tree, (struct wlr_box) { o->x, o->y, o->width, o->height });
        wanted.width = o->pixel_width;
        wanted.height = o->pixel_height;
    } else {
        if (view->tree->output_box.width > 0) {
            vela_tree_set_output_box(view->tree, (struct wlr_box) { 0 });
        }
        wanted.width = view->x11_width > 0.0 ? (int)lround(view->x11_width * d) : x11->width;
        wanted.height = view->x11_height > 0.0 ? (int)lround(view->x11_height * d) : x11->height;
    }
    const struct wlr_box *sent = &view->x11_sent;
    if (wanted.width <= 0 || wanted.height <= 0
        || (wanted.x == sent->x && wanted.y == sent->y && wanted.width == sent->width
            && wanted.height == sent->height)) {
        return;
    }
    wlr_xwayland_surface_configure(x11, (int16_t)wanted.x, (int16_t)wanted.y, (uint16_t)wanted.width,
        (uint16_t)wanted.height);
    view->x11_sent = wanted;
}

static void handle_map_request(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_MAP_REQUEST]);
    cancel_recovery(view); // the client is showing it on its own
    if (view->x11_remap_workspace) {
        view->initial_output_name[0] = '\0';
        view->x11_remap_workspace = 0;
    }
    // First: clearing the flag below deletes _NET_WM_STATE (the window is
    // withdrawn), and the read must get the states the client set before
    // mapping. Both requests go out on the same connection, in order.
    request_initial_state(view);
    request_client_pid(view);
    // Vela shows every window that maps, but wlroots keeps the X11
    // minimized flag across an unmap: MapNotify would then advertise
    // Iconic for a window shown again. Clear it while the window is still
    // withdrawn, so no Iconic state is ever written for it.
    if (view->x11->minimized) {
        wlr_xwayland_surface_set_minimized(view->x11, false);
    }
}

static void handle_map(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_MAP]);
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(view->server->xwayland);
    if (view->x11_initial_state_pending && connection) {
        if (poll_initial_state(view, connection)) {
            // Not answered yet: the timer applies it when it is.
            wl_event_source_timer_update(view->server->xwayland_property_timer, 1);
        }
        wake_window_manager(view->server);
    }
    if (view->x11_client_pid_pending && connection) {
        if (poll_client_pid(view, connection)) {
            wl_event_source_timer_update(view->server->xwayland_property_timer, 1);
        }
        wake_window_manager(view->server);
    } else if (view->x11_client_pid == 0) {
        request_client_pid(view);
    }
    // A recovered game keeps its output even if the pointer has moved.
    struct vela_output *output = vela_output_under_cursor(view->server);
    uint64_t background = view->x11_remap_workspace;
    if (background) {
        struct vela_wine_recovery *recovery = view->server->wine_recovery;
        if (recovery && recovery->view == view && same_desktop(recovery) && recovery_allowed(view)) {
            background = 0;
        }
        view->x11_remap_workspace = 0;
        struct vela_output *previous = vela_output_named(view->server, view->initial_output_name);
        if (previous && vela_x11_root_output(view->server->x11_root, previous->wlr)) {
            output = previous;
        }
        view->x11_wine_restore_fullscreen = true;
    }
    cancel_recovery(view);
    const struct vela_x11_output *o = output ? vela_x11_root_output(view->server->x11_root, output->wlr) : NULL;
    view->x11_density = density_of(o);
    // The size it asked for before appearing is in those pixels, wherever
    // the window goes later.
    view->x11_initial_density = view->x11_density;
    vela_surface_set_density(view->x11->surface, view->x11_density);
    // Establish the baseline even when Wine set the style before mapping:
    // only later transitions may affect fullscreen policy.
    request_wine_style(view);
    vela_view_update_decoration(view);
    // X11 apps can ask to start maximized or fullscreen (games).
    if (view->x11->fullscreen || view->x11_start_fullscreen) {
        vela_view_set_fullscreen(view, true);
    } else if (view->x11->maximized_horz || view->x11->maximized_vert || view->x11_start_maximized) {
        vela_view_set_maximized(view, true, true);
    }
    vela_view_mapped(view, background);
    request_icon(view);
    update_urgency(view);
}

static void handle_unmap(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_UNMAP]);
    bool popup = view->fullscreen && wine_popup(view->x11_wine_style);
    bool just_left = recent_exit(view->x11_wine_exit_ns);
    bool gained_title = recent_exit(view->x11_wine_title_ns);
    struct vela_output *output = NULL;
    if (view->server->xwayland_property_timer && view->x11_wine_style_known && wine_visible(view->x11_wine_style)
        && (popup || just_left) && !view->minimized && vela_views_focused(view->server) == view
        && vela_view_on_current_workspace(view) && recovery_allowed(view)) {
        output = vela_view_output(view);
    }
    cancel_icon(view);
    cancel_wine_style(view);
    cancel_initial_state(view);
    cancel_client_pid(view);
    vela_view_unmapped(view);
    if (output) {
        watch_withdrawal(view, output, gained_title);
    }
}

static void handle_commit(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_COMMIT]);
    vela_view_committed(view);
}

// The Wayland surface comes later (associate) and can leave before the X11
// window (dissociate).
static void handle_associate(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_ASSOCIATE]);
    struct wlr_surface *surface = view->x11->surface;
    view->surface_node = vela_surface_node_create(view->tree, surface);
    vela_surface_set_density(surface, view_density(view));
    vela_listen(&surface->events.map, &view->listeners[VELA_VIEW_MAP], handle_map);
    vela_listen(&surface->events.unmap, &view->listeners[VELA_VIEW_UNMAP], handle_unmap);
    vela_listen(&surface->events.commit, &view->listeners[VELA_VIEW_COMMIT], handle_commit);
    map_if_drawn(surface);
}

static void handle_dissociate(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_DISSOCIATE]);
    cancel_icon(view);
    cancel_wine_style(view);
    vela_unlisten(&view->listeners[VELA_VIEW_MAP]);
    vela_unlisten(&view->listeners[VELA_VIEW_UNMAP]);
    vela_unlisten(&view->listeners[VELA_VIEW_COMMIT]);
    if (view->surface_node) {
        vela_node_destroy(&view->surface_node->node);
        view->surface_node = NULL;
    }
}

static void handle_destroy(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_DESTROY]);
    cancel_recovery(view);
    // Clear x11->data before freeing the view: wlroots emits destroy before
    // detaching children one by one, and each child's set_parent walks views.
    view->x11->data = NULL;
    cancel_icon(view);
    cancel_wine_style(view);
    cancel_initial_state(view);
    cancel_client_pid(view);
    vela_view_destroy(view);
}

static void handle_request_configure(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_CONFIGURE]);
    struct wlr_xwayland_surface_configure_event *event = data;
    if (!view->mapped) {
        // Before appearing the app chooses where and how large (remembered:
        // it's its "normal" size).
        view->x11_initial = (struct wlr_box) { event->x, event->y, event->width, event->height };
        wlr_xwayland_surface_configure(view->x11, event->x, event->y, event->width, event->height);
        // A withdrawn window can move between two maps of the same XID.
        // Compare the next configure with this one, not the last mapped one.
        view->x11_sent = view->x11_initial;
        struct vela_wine_recovery *recovery = view->server->wine_recovery;
        if (recovery && recovery->view == view) {
            recovery->moved |= (event->mask & (XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y)) != 0;
            recovery_changed(recovery);
        }
        return;
    }
    if (view->maximized || view->fullscreen || !vela_snap_is_none(view->snap)) {
        view->x11_sent = (struct wlr_box) { 0 }; // we decide: our geometry is repeated
        vela_view_sync_x11(view);
        return;
    }
    // A free window: the app can move and resize itself (games changing
    // resolution, dialogs centering themselves), but stays inside the output
    // it wants to go to: Steam, for example, goes back to the position and
    // size it remembers, even when they no longer fit. The request is in
    // pixels of the output holding its center.
    const struct vela_x11_output *o = vela_x11_root_output_at(view->server->x11_root,
        event->x + event->width / 2.0, event->y + event->height / 2.0);
    double d = density_of(o);
    double lx = 0.0;
    double ly = 0.0;
    from_root(o, event->x, event->y, &lx, &ly);
    double width = event->width / d;
    double height = event->height / d;
    int bar = vela_view_title_bar_height(view);
    struct wlr_box frame
        = { (int)lround(lx), (int)lround(ly) - bar, (int)lround(width), (int)lround(height) + bar };
    struct vela_output *output
        = vela_output_at(view->server, frame.x + frame.width / 2.0, frame.y + frame.height / 2.0);
    if (!output) {
        output = vela_view_output(view);
    }
    struct wlr_box fitted = output ? vela_output_fit(output, frame) : frame;
    // Where and how large it asked, exactly, unless it didn't fit.
    if (fitted.x != frame.x || fitted.y != frame.y) {
        lx = fitted.x;
        ly = fitted.y + bar;
    }
    if (fitted.width != frame.width || fitted.height != frame.height) {
        width = fitted.width;
        height = fitted.height - bar;
    }
    vela_view_finish_open_animation(view);
    vela_node_set_position(&view->tree->node, lx, ly);
    view->x11_width = width;
    view->x11_height = height;
    if (d != view_density(view)) {
        view->x11_density = d;
        vela_surface_set_density(view->x11->surface, d);
    }
    // Always reply to ConfigureRequest (ICCCM 4.1.5), even if geometry did not
    // change after clamping.
    view->x11_sent = (struct wlr_box) { 0 };
    vela_view_sync_x11(view);
    // Moved to another output at the same size: no commit tells the taskbar.
    vela_view_update_taskbar_output(view);
}

static void handle_request_move(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_MOVE]);
    vela_interact_begin(view->server, view, VELA_CURSOR_MOVE, 0, false);
}

static void handle_request_resize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_RESIZE]);
    struct wlr_xwayland_resize_event *event = data;
    vela_interact_begin(view->server, view, VELA_CURSOR_RESIZE, event->edges, false);
}

static void handle_request_maximize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_MAXIMIZE]);
    vela_view_set_maximized(view, view->x11->maximized_horz || view->x11->maximized_vert, true);
}

static void handle_request_fullscreen(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_FULLSCREEN]);
    bool exiting = !view->x11->fullscreen && view->fullscreen && view->x11_wine_style_known
        && wine_popup(view->x11_wine_style) && wine_visible(view->x11_wine_style);
    vela_view_set_fullscreen(view, view->x11->fullscreen);
    if (exiting && !view->fullscreen) {
        view->x11_wine_exit_ns = vela_now_ns();
    }
}

// How long after a restore in fullscreen a minimize request from the focused
// window is taken for the client's stale state rather than a request of its
// own.
#define STALE_MINIMIZE_NS (1000LL * 1000 * 1000)

static void handle_request_minimize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_MINIMIZE]);
    struct wlr_xwayland_minimize_event *event = data;
    if (event->minimize) {
        cancel_recovery(view);
    }
    const bool focused = vela_views_focused(view->server) == view;
    if (event->minimize && !view->minimized && focused && view->fullscreen && view->restored_fullscreen_ns != 0
        && vela_now_ns() - view->restored_fullscreen_ns < STALE_MINIMIZE_NS) {
        // Wine applies a restore asynchronously: if the game moves its window
        // (a D3D mode switch on activation) before Wine has, Wine sends back
        // the Iconic state it still has. Honoring it minimizes the game just
        // restored, and every restore turns into a fight (issue #383). A game
        // minimizes itself when it loses focus, not while focused: answer
        // with the real state, and Wine completes the restore. Once the
        // window leaves fullscreen, its own minimize button must work again.
        wlr_log(WLR_DEBUG, "Xwayland: window 0x%x asked to minimize right after its restore, answered Normal",
            view->x11->window_id);
        wlr_xwayland_surface_set_minimized(view->x11, false);
        return;
    }
    // A fullscreen game minimizing itself because it lost focus keeps its
    // place in Alt+Tab, right behind the window that took over. Other windows
    // go to the end, as with the user's own minimize: a launcher that hides
    // when its game starts mustn't come back first.
    struct wl_list *before = view->link.prev;
    const bool keep_place = event->minimize && !view->minimized && !focused && view->fullscreen;
    const bool was_minimized = view->minimized;
    vela_view_set_minimized(view, event->minimize);
    if (keep_place && view->minimized) {
        wl_list_remove(&view->link);
        wl_list_insert(before, &view->link);
    }
    if (view->minimized == was_minimized) {
        // Nothing changed (not mapped, or already in that state), so
        // vela_view_set_minimized wrote nothing. Answer with the real state
        // anyway: a client like Wine waits for WM_STATE after asking, and
        // a _NET_WM_STATE_HIDDEN request has already flipped wlroots' flag.
        wlr_xwayland_surface_set_minimized(view->x11, view->minimized);
    }
}

static void update_urgency(struct vela_view *view)
{
    const bool urgent = view->x11->hints && (view->x11->hints->flags & XCB_ICCCM_WM_HINT_X_URGENCY);
    if (view->mapped && view->x11_urgent != urgent) {
        view->x11_urgent = urgent;
        vela_view_set_attention(view, urgent);
    }
}

static void handle_set_hints(struct wl_listener *listener, void *data)
{
    (void)data;
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_SET_HINTS]);
    update_urgency(view);
}

static void handle_request_activate(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_ACTIVATE]);
    if (view->x11_client_pid_pending && view->server->xwayland) {
        xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(view->server->xwayland);
        if (connection && !xcb_connection_has_error(connection)) {
            bool still_pending = poll_client_pid(view, connection);
            wake_window_manager(view->server);
            if (still_pending && view->x11_client_pid == 0) {
                view->x11_pending_activate = true;
                wl_event_source_timer_update(view->server->xwayland_property_timer, 1);
                return;
            }
        }
    }
    vela_activation_request_x11(view);
}

static void handle_set_title(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_SET_TITLE]);
    vela_view_title_changed(view);
    vela_view_refresh_decoration(view);
}

static void handle_set_decorations(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_SET_DECORATIONS]);
    bool no_title = (view->x11->decorations & WLR_XWAYLAND_SURFACE_DECORATIONS_NO_TITLE) != 0;
    if (view->x11_no_title && !no_title) {
        // The Motif hint can straddle the EWMH exit or the unmap.
        struct vela_wine_recovery *recovery = view->server->wine_recovery;
        if (recovery && recovery->view == view) {
            recovery->gained_title = true;
            recovery_changed(recovery);
        } else if (view->mapped && (view->fullscreen || recent_exit(view->x11_wine_exit_ns))
            && view->x11_wine_style_known && wine_popup(view->x11_wine_style) && wine_visible(view->x11_wine_style)) {
            view->x11_wine_title_ns = vela_now_ns();
        }
    }
    view->x11_no_title = no_title;
    if (view->mapped) {
        vela_view_update_decoration(view);
    }
}

static void handle_set_class(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_SET_APP_ID]);
    vela_view_app_id_changed(view);
}

static void handle_set_parent(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_SET_PARENT]);
    vela_view_parent_changed(view);
}

static void handle_request_below(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_BELOW]);
    // wlroots has already updated the flag. Wine asks after mapping, when the
    // backdrop may already have the keyboard and cover the game: give both back.
    vela_view_keep_below(view);
    if (view->mapped && vela_view_stays_below(view)) {
        // Alt+Tab caches its candidates when opened; discard a window that
        // became a backdrop during an active switcher session.
        vela_switcher_forget(view->server, view);
    }
    if (view->mapped && vela_view_stays_below(view) && vela_views_focused(view->server) == view) {
        vela_focus_refocus(view->server);
    }
}

static void handle_request_skip_taskbar(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_REQUEST_SKIP_TASKBAR]);
    // wlroots has already updated the flag: show or hide the taskbar entry.
    vela_view_show_in_taskbar(view, !view->x11->skip_taskbar);
}

static void handle_set_override_redirect(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, listeners[VELA_VIEW_SET_OVERRIDE_REDIRECT]);
    struct vela_server *server = view->server;
    struct wlr_xwayland_surface *x11 = view->x11;
    // Do not demote an ordinary managed view on a redundant X11 notification.
    if (!x11->override_redirect) {
        return;
    }
    bool mapped = view->mapped;
    cancel_recovery(view);
    cancel_icon(view);
    cancel_wine_style(view);
    cancel_initial_state(view);
    cancel_client_pid(view);
    if (mapped) {
        // The underlying Wayland surface is still live. Closing snapshots
        // would leave a fading ghost over its replacement unmanaged surface.
        view->close_animated = true;
        vela_view_unmapped(view);
    }
    x11->data = NULL;
    vela_view_destroy(view);
    struct unmanaged *menu = unmanaged_create(server, x11);
    if (x11->surface) {
        handle_unmanaged_associate(&menu->associate, NULL);
        if (mapped) {
            handle_unmanaged_map(&menu->map, NULL);
        }
    }
}

static struct vela_view *view_create(struct vela_server *server, struct wlr_xwayland_surface *x11)
{
    struct vela_view *view = VELA_NEW(struct vela_view);
    vela_view_init(view, server);
    view->x11 = x11;
    wl_list_init(&view->x11_icon_link);
    view->x11_density = 1.0;
    x11->data = view; // to get back to the parent window
    vela_listen(&x11->events.associate, &view->listeners[VELA_VIEW_ASSOCIATE], handle_associate);
    vela_listen(&x11->events.dissociate, &view->listeners[VELA_VIEW_DISSOCIATE], handle_dissociate);
    vela_listen(&x11->events.destroy, &view->listeners[VELA_VIEW_DESTROY], handle_destroy);
    vela_listen(&x11->events.map_request, &view->listeners[VELA_VIEW_MAP_REQUEST], handle_map_request);
    vela_listen(
        &x11->events.request_configure, &view->listeners[VELA_VIEW_REQUEST_CONFIGURE], handle_request_configure);
    vela_listen(&x11->events.request_move, &view->listeners[VELA_VIEW_REQUEST_MOVE], handle_request_move);
    vela_listen(&x11->events.request_resize, &view->listeners[VELA_VIEW_REQUEST_RESIZE], handle_request_resize);
    vela_listen(&x11->events.request_maximize, &view->listeners[VELA_VIEW_REQUEST_MAXIMIZE], handle_request_maximize);
    vela_listen(
        &x11->events.request_fullscreen, &view->listeners[VELA_VIEW_REQUEST_FULLSCREEN], handle_request_fullscreen);
    vela_listen(&x11->events.request_minimize, &view->listeners[VELA_VIEW_REQUEST_MINIMIZE], handle_request_minimize);
    vela_listen(&x11->events.set_hints, &view->listeners[VELA_VIEW_SET_HINTS], handle_set_hints);
    vela_listen(&x11->events.request_activate, &view->listeners[VELA_VIEW_REQUEST_ACTIVATE], handle_request_activate);
    vela_listen(&x11->events.set_title, &view->listeners[VELA_VIEW_SET_TITLE], handle_set_title);
    vela_listen(&x11->events.set_icon, &view->listeners[VELA_VIEW_X11_SET_ICON], handle_set_icon);
    vela_listen(&x11->events.set_decorations, &view->listeners[VELA_VIEW_SET_DECORATIONS], handle_set_decorations);
    vela_listen(&x11->events.set_class, &view->listeners[VELA_VIEW_SET_APP_ID], handle_set_class);
    vela_view_sync_metadata(view);
    vela_listen(&x11->events.set_parent, &view->listeners[VELA_VIEW_SET_PARENT], handle_set_parent);
    vela_listen(&x11->events.request_below, &view->listeners[VELA_VIEW_REQUEST_BELOW], handle_request_below);
    vela_listen(&x11->events.request_skip_taskbar, &view->listeners[VELA_VIEW_REQUEST_SKIP_TASKBAR],
        handle_request_skip_taskbar);
    vela_listen(&x11->events.set_override_redirect, &view->listeners[VELA_VIEW_SET_OVERRIDE_REDIRECT],
        handle_set_override_redirect);
    return view;
}

// --------------------------------------------------------------- Xwayland --

// wlroots' X window manager can leave events stuck in xcb's queue: when it
// flushes requests outside its event handler, xcb also reads whatever has
// arrived, and the queue is drained only when the socket becomes readable
// again. A quiet client then waits forever: the one that starts Xwayland
// creates its window while the window manager is being set up, and any
// window can lose the message that pairs it with its Wayland surface.
// Touching a root property makes the server send the window manager an
// event, which drains the queue.
static void wake_window_manager(struct vela_server *server)
{
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!connection || !server->xwayland_wake_atom) {
        return;
    }
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    xcb_change_property(connection, XCB_PROP_MODE_REPLACE, screen->root, server->xwayland_wake_atom,
        XCB_ATOM_CARDINAL, 32, 0, NULL);
    xcb_flush(connection);
}

// X11 apps scale themselves (§3.9): Xft.dpi in the root's resources, read
// when they start, and so is the pointer they draw with libXcursor
// (Xcursor.theme, Xcursor.size in the root's pixels): the theme and size
// chosen for Vela's (docs/system-appearance.md §6). Appended, not replaced:
// what xrdb added stays, and the last value wins. Written at the window
// manager's start, before Xwayland accepts the other clients, when the
// largest scale or the cursor changes and when someone replaces the
// resources without Xft.dpi (request_resources).
static void publish_resources(struct vela_server *server)
{
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    if (!connection || xcb_connection_has_error(connection)) {
        return;
    }
    const int dpi = vela_x11_root_dpi(server->x11_root);
    const struct vela_cursor_config *cursor = vela_input_cursor(server->input);
    const char *theme = cursor->theme[0] ? cursor->theme : "default";
    const int pixels = vela_x11_cursor_pixels(cursor->size, dpi);
    const bool new_dpi = dpi != server->xwayland_dpi;
    const bool new_cursor =
        pixels != server->xwayland_cursor_pixels || strcmp(theme, server->xwayland_cursor_theme) != 0;
    if (!new_dpi && !new_cursor) {
        return;
    }
    char lines[sizeof(server->xwayland_cursor_theme) + 96];
    int length = vela_x11_resources_lines(lines, sizeof(lines), dpi, new_dpi, new_cursor ? theme : NULL, cursor->size);
    if (length < 0) {
        return;
    }
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    xcb_change_property(connection, XCB_PROP_MODE_APPEND, screen->root, XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 8,
        (uint32_t)length, lines);
    xcb_flush(connection);
    server->xwayland_dpi = dpi;
    server->xwayland_cursor_pixels = pixels;
    snprintf(server->xwayland_cursor_theme, sizeof(server->xwayland_cursor_theme), "%s", theme);
    wlr_log(WLR_INFO, "Xwayland: Xft.dpi %d, Xcursor %s at %d", dpi, theme, pixels);
}

// Xwayland has given an X window its Wayland surface: the pairing message
// on the X side must not be left in the queue.
static void handle_shell_surface(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, xwayland_shell_surface);
    wake_window_manager(server);
}

void vela_xwayland_reload_cursor(struct vela_server *server)
{
    if (!server->xwayland) {
        return;
    }
    publish_resources(server); // for the X11 apps started from now on
    if (!wlr_xcursor_manager_load(server->cursor_manager, 1.0f)) {
        return;
    }
    struct wlr_xcursor *xcursor = wlr_xcursor_manager_get_xcursor(server->cursor_manager, "default", 1.0f);
    if (xcursor) {
        struct wlr_xcursor_image *image = xcursor->images[0];
        wlr_xwayland_set_cursor(server->xwayland, wlr_xcursor_image_get_buffer(image), (int32_t)image->hotspot_x,
            (int32_t)image->hotspot_y);
    }
}

static void handle_ready(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, xwayland_ready);
    // A new X server (the first, or one restarted): empty resources.
    server->xwayland_dpi = 0;
    server->xwayland_cursor_pixels = 0;
    server->xwayland_resources_pending = false;
    server->xwayland_icon_pending = false;
    server->xwayland_icon_view = NULL;
    publish_resources(server);
    wlr_xwayland_set_seat(server->xwayland, server->seat);
    // The cursor for X11 windows until the app picks one.
    vela_xwayland_reload_cursor(server);
    // The atom is asked for once, here: later a reply could keep us waiting
    // on an Xwayland that is itself waiting on us.
    xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(server->xwayland);
    static const char name[] = "_VELA_WAKE";
    xcb_intern_atom_reply_t *atom
        = xcb_intern_atom_reply(connection, xcb_intern_atom(connection, 0, sizeof(name) - 1, name), NULL);
    server->xwayland_wake_atom = atom ? atom->atom : XCB_ATOM_NONE;
    free(atom);
    static const char wine_style_name[] = "_WINE_HWND_STYLE";
    atom = xcb_intern_atom_reply(connection,
        xcb_intern_atom(connection, 0, sizeof(wine_style_name) - 1, wine_style_name), NULL);
    server->xwayland_wine_style_atom = atom ? atom->atom : XCB_ATOM_NONE;
    free(atom);
    static const char icon_name[] = "_NET_WM_ICON";
    xcb_intern_atom_cookie_t icon = xcb_intern_atom(connection, 0, sizeof(icon_name) - 1, icon_name);
    static const char *const state_names[] = { "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN",
        "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ" };
    xcb_intern_atom_cookie_t cookies[4];
    for (int i = 0; i < 4; i++) {
        cookies[i] = xcb_intern_atom(connection, 0, (uint16_t)strlen(state_names[i]), state_names[i]);
    }
    atom = xcb_intern_atom_reply(connection, icon, NULL);
    server->xwayland_icon_atom = atom ? atom->atom : XCB_ATOM_NONE;
    free(atom);
    for (int i = 0; i < 4; i++) {
        atom = xcb_intern_atom_reply(connection, cookies[i], NULL);
        server->xwayland_state_atoms[i] = atom ? atom->atom : XCB_ATOM_NONE;
        free(atom);
    }
    server->xwayland_xres_opcode = 0;
    static const char xres_name[] = "X-Resource";
    xcb_query_extension_reply_t *xres =
        xcb_query_extension_reply(connection, xcb_query_extension(connection, sizeof(xres_name) - 1, xres_name), NULL);
    if (xres && xres->present) {
        server->xwayland_xres_opcode = xres->major_opcode;
    }
    free(xres);
    wake_window_manager(server);
    wlr_log(WLR_INFO, "Xwayland ready on DISPLAY=%s", server->xwayland->display_name);
}

static void handle_new_surface(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, xwayland_new_surface);
    struct wlr_xwayland_surface *surface = data;
    if (surface->override_redirect) {
        unmanaged_create(server, surface);
    } else {
        view_create(server, surface);
    }
}

static int pace_hidden(void *data);
static void handle_unpaced(struct wlr_surface *surface, void *data);

void vela_xwayland_init(struct vela_server *server)
{
    wl_list_init(&server->xwayland_ready.link);
    wl_list_init(&server->xwayland_new_surface.link);
    wl_list_init(&server->xwayland_shell_surface.link);
    wl_list_init(&server->xwayland_icons);
    // Lazy: the X server starts with the first client, no cost when unused.
    server->xwayland = wlr_xwayland_create(server->display, server->compositor, true);
    if (!server->xwayland) {
        wlr_log(WLR_ERROR, "Xwayland not available: X11-only apps won't start");
        return;
    }
    // The outputs in pixels, for Xwayland alone.
    server->x11_root = vela_x11_root_create(server);
    // Observe Wine's _WINE_HWND_STYLE notifications while forwarding every
    // event to wlroots for normal XWM management.
    server->xwayland->data = server;
    server->xwayland_property_timer = wl_event_loop_add_timer(server->loop, poll_property_replies, server);
    server->xwayland_hidden_timer = wl_event_loop_add_timer(server->loop, pace_hidden, server);
    if (server->xwayland_hidden_timer) {
        server->scene->unpaced = handle_unpaced;
        server->scene->unpaced_data = server;
    }
    if (server->xwayland_property_timer) {
        server->xwayland->user_event_handler = handle_x11_event;
    } else {
        wlr_log(WLR_ERROR, "Xwayland: cannot read initial states and Wine style changes (timer creation failed)");
    }
    vela_listen(&server->xwayland->events.ready, &server->xwayland_ready, handle_ready);
    vela_listen(&server->xwayland->events.new_surface, &server->xwayland_new_surface, handle_new_surface);
    vela_listen(&server->xwayland->shell_v1->events.new_surface, &server->xwayland_shell_surface, handle_shell_surface);
    wlr_log(WLR_INFO, "Xwayland on DISPLAY=%s (starts with the first X11 client)", server->xwayland->display_name);
}

void vela_xwayland_finish(struct vela_server *server)
{
    if (server->wine_recovery) {
        cancel_recovery(server->wine_recovery->view);
    }
    vela_remove_source(&server->xwayland_property_timer);
    if (server->xwayland_hidden_timer) {
        server->scene->unpaced = NULL;
        wl_event_source_remove(server->xwayland_hidden_timer);
        server->xwayland_hidden_timer = NULL;
    }
    // Closes the X11 windows (and their views) before the Wayland clients.
    if (server->xwayland) {
        vela_unlisten(&server->xwayland_ready);
        vela_unlisten(&server->xwayland_new_surface);
        vela_unlisten(&server->xwayland_shell_surface);
        wlr_xwayland_destroy(server->xwayland);
        server->xwayland = NULL;
    }
    vela_x11_root_destroy(server->x11_root);
    server->x11_root = NULL;
}

// X11 windows that no output paces (minimized, covered, on another desktop,
// flying back from the taskbar): Xwayland waits up to a second for each frame
// a window shows with no frame callback, so a game still running (its splash
// video, say) stalls a second at a time and its music repeats. A Wayland app
// stops drawing when hidden; an X11 one only slows down. Paced at a low rate
// instead, and only while it asks for frames: a hidden X11 window that draws
// nothing costs no wakeup (docs/renderer.md §4.5).
#define HIDDEN_X11_FRAME_MS 33

static bool x11_waiting(const struct vela_view *view)
{
    if (!view->x11 || !view->mapped) {
        return false;
    }
    struct wlr_surface *surface = vela_view_surface(view);
    const struct vela_surface_state *state = surface ? vela_surface_state_get(surface) : NULL;
    return state && !state->pacing && !wl_list_empty(&surface->current.frame_callback_list);
}

static int pace_hidden(void *data)
{
    struct vela_server *server = data;
    server->xwayland_hidden_armed = false;
    const struct timespec when = vela_ns_timespec(vela_now_ns());
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (x11_waiting(view)) {
            // Its next commit asks again (handle_unpaced).
            wlr_surface_send_frame_done(vela_view_surface(view), &when);
        }
    }
    return 0;
}

// scene.h, unpaced: a hidden surface waits for a frame callback.
static void handle_unpaced(struct wlr_surface *surface, void *data)
{
    struct vela_server *server = data;
    if (server->xwayland_hidden_armed) {
        return; // the next tick serves it too
    }
    struct wlr_xwayland_surface *x11 = wlr_xwayland_surface_try_from_wlr_surface(surface);
    struct vela_view *view = x11 ? x11->data : NULL;
    if (view && x11_waiting(view)) {
        server->xwayland_hidden_armed = true;
        wl_event_source_timer_update(server->xwayland_hidden_timer, HIDDEN_X11_FRAME_MS);
    }
}

void vela_xwayland_sync(struct vela_server *server)
{
    if (!server->xwayland) {
        return;
    }
    publish_resources(server);
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (view->x11) {
            vela_view_sync_x11(view);
        }
    }
}

#else

void vela_view_sync_x11(struct vela_view *view)
{
}

void vela_xwayland_init(struct vela_server *server)
{
}

void vela_xwayland_finish(struct vela_server *server)
{
}

void vela_xwayland_sync(struct vela_server *server)
{
}

void vela_xwayland_reload_cursor(struct vela_server *server)
{
}

#endif

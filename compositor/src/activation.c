// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "activation.h"

#include "alloc/alloc.h"
#include "focus.h"
#include "listen.h"
#include "server.h"
#include "util.h"
#include "view.h"
#include "workspace.h"

#include <string.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_activation_v1.h>

// A panel that never takes the keyboard (the notification popups) gets clicks
// all the same: the click is the evidence, by the serial of the last press
// while the pointer is still there. Only layer surfaces, which sandboxed apps
// and X11 can't have: an app's window under the pointer proves nothing, and
// wlroots takes the serial of the pointer merely entering it.
static bool clicked_panel(const struct vela_server *server, const struct wlr_xdg_activation_token_v1 *token)
{
    const struct wlr_seat_pointer_state *pointer = &server->seat->pointer_state;
    return token->surface == pointer->focused_surface && token->serial == pointer->grab_serial
        && wlr_layer_surface_v1_try_from_wlr_surface(token->surface);
}

static void handle_new_token(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, new_activation_token);
    struct wlr_xdg_activation_token_v1 *token = data;
    // wlroots validates a supplied input serial and source focus at commit,
    // but both fields are optional in the protocol. A panel touched without
    // focus proves the interaction separately below. Remember approval at issuance: a
    // launcher may close its surface before the launched app uses the token.
    if (!server->locked && token->seat == server->seat && token->surface
        && (token->surface == server->seat->keyboard_state.focused_surface || clicked_panel(server, token))) {
        token->data = server;
    }
}

static void handle_request_activation(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, request_activation);
    struct wlr_xdg_activation_v1_request_activate_event *event = data;
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (vela_view_surface(view) == event->surface) {
            if (server->locked || !event->token || event->token->data != server) {
                vela_view_set_attention(view, true);
            } else {
                vela_focus_new_view(server, view);
            }
            return;
        }
    }
}

void vela_activation_revoke_touch(struct vela_server *server)
{
    if (server->touch_grant_count) {
        vela_unlisten(&server->touch_grant_destroy);
        server->touch_grant_count = 0;
    }
}

static void touch_client_gone(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, touch_grant_destroy);
    vela_activation_revoke_touch(server);
}

static void discard_touch_grants(struct vela_server *server, int64_t through_ns, uint32_t used)
{
    int keep = 0;
    for (int i = 0; i < server->touch_grant_count; ++i) {
        struct vela_touch_grant grant = server->touch_grants[i];
        if (grant.released_ns > through_ns && grant.serial != used) {
            server->touch_grants[keep++] = grant;
        }
    }
    if (!keep) {
        vela_activation_revoke_touch(server);
    } else {
        server->touch_grant_count = keep;
    }
}

void vela_activation_grant_touch(
    struct vela_server *server, struct wlr_surface *surface, uint32_t serial, int64_t down_ns)
{
    struct wlr_surface *root = wlr_surface_get_root_surface(surface);
    if (server->locked || !serial || !root || !wlr_layer_surface_v1_try_from_wlr_surface(root)) {
        return;
    }
    // A later tap replaces an earlier one, but two fingers can lift in
    // either order before the panel processes even the first release.
    struct wl_client *client = wl_resource_get_client(surface->resource);
    if (server->touch_grant_count
        && wl_client_get_destroy_listener(client, touch_client_gone) != &server->touch_grant_destroy) {
        vela_activation_revoke_touch(server);
    }
    discard_touch_grants(server, down_ns, serial);
    if (!server->touch_grant_count) {
        server->touch_grant_destroy.notify = touch_client_gone;
        wl_client_add_destroy_listener(client, &server->touch_grant_destroy);
    } else if (server->touch_grant_count == VELA_MAX_TOUCH_GRANTS) {
        --server->touch_grant_count;
        memmove(
            server->touch_grants, server->touch_grants + 1, sizeof(*server->touch_grants) * server->touch_grant_count);
    }
    server->touch_grants[server->touch_grant_count++] =
        (struct vela_touch_grant) { .serial = serial, .released_ns = vela_now_ns() };
}

// A token without set_surface has no source client in new_token. Check the
// actual recipient of done, after wlroots has checked the serial and before
// the app can use the result. A serial alone never identifies the panel.
static void panel_token_done(struct vela_server *server, const struct wl_protocol_logger_message *message)
{
    if (server->locked) {
        vela_activation_revoke_touch(server);
        return;
    }
    int64_t expired = vela_now_ns() - VELA_ACTIVATION_GRANT_MS * VELA_NS_PER_MS;
    discard_touch_grants(server, expired, 0);
    struct wl_client *client = wl_resource_get_client(message->resource);
    if (!server->touch_grant_count
        || wl_client_get_destroy_listener(client, touch_client_gone) != &server->touch_grant_destroy) {
        return;
    }
    struct wlr_xdg_activation_token_v1 *token =
        wlr_xdg_activation_v1_find_token(server->activation, message->arguments[0].s);
    if (token && !token->surface && token->seat == server->seat) {
        for (int i = 0; i < server->touch_grant_count; ++i) {
            if (server->touch_grants[i].serial == token->serial) {
                token->data = server;
                discard_touch_grants(server, expired, token->serial);
                break;
            }
        }
    }
}

// wlroots discards unknown or expired token strings before emitting
// request_activate. Observe those requests without taking over validation.
static void observe_activation_request(
    void *data, enum wl_protocol_logger_type direction, const struct wl_protocol_logger_message *message)
{
    struct vela_server *server = data;
    if (server->touch_grant_count && direction == WL_PROTOCOL_LOGGER_EVENT && message->arguments_count == 1
        && strcmp(message->message->name, "done") == 0
        && strcmp(wl_resource_get_class(message->resource), "xdg_activation_token_v1") == 0) {
        panel_token_done(server, message);
        return;
    }
    if (direction != WL_PROTOCOL_LOGGER_REQUEST || message->arguments_count != 2
        || strcmp(message->message->name, "activate") != 0
        || strcmp(wl_resource_get_class(message->resource), "xdg_activation_v1") != 0) {
        return;
    }
    const union wl_argument *args = message->arguments;
    if (!args[0].s || !args[1].o || wlr_xdg_activation_v1_find_token(server->activation, args[0].s)) {
        return;
    }
    struct wlr_surface *surface = wlr_surface_from_resource((struct wl_resource *)args[1].o);
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (vela_view_surface(view) == surface) {
            vela_view_set_attention(view, true);
            return;
        }
    }
}

void vela_activation_grant_x11(struct vela_server *server, pid_t pid)
{
    if (server->locked || pid <= 1) {
        return;
    }
    server->x11_grant_pid = pid;
    server->x11_grant_until = vela_now_ns() + VELA_ACTIVATION_GRANT_MS * VELA_NS_PER_MS;
}

// Whether the request uses up a grant. A window not mapped yet leaves it: it
// gets the focus by mapping, or asks again once mapped.
static bool take_x11_grant(struct vela_server *server, const struct vela_view *view)
{
    if (server->locked || !view->mapped || !server->x11_grant_pid || vela_view_pid(view) != server->x11_grant_pid) {
        return false;
    }
    server->x11_grant_pid = 0;
    return vela_now_ns() < server->x11_grant_until;
}

void vela_activation_request_x11(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (take_x11_grant(server, view)) {
        vela_focus_new_view(server, view); // also minimized, or on another desktop
        return;
    }
    if (server->locked || !view->mapped || view->minimized || !vela_view_on_current_workspace(view)
        || server->focused_layer || vela_focus_is_modal(server)) {
        vela_view_set_attention(view, true);
        return;
    }
    struct vela_view *focused = vela_views_focused(server);
    // wlroots' X11 activation event carries no input serial or trustworthy
    // user-action token. Permit the foreground window and its dialogs, but
    // never unminimize, switch desktops or displace another app on its say-so.
    if (focused == view || (focused && vela_view_is_transient_of(view, focused))
        || (!focused && !server->seat->keyboard_state.focused_surface)) {
        vela_focus_new_view(server, view);
    } else {
        vela_view_set_attention(view, true);
    }
}

void vela_activation_init(struct vela_server *server)
{
    server->activation = VELA_MUST(wlr_xdg_activation_v1_create(server->display));
    server->activation_logger =
        VELA_MUST(wl_display_add_protocol_logger(server->display, observe_activation_request, server));
    vela_listen(&server->activation->events.new_token, &server->new_activation_token, handle_new_token);
    vela_listen(&server->activation->events.request_activate, &server->request_activation, handle_request_activation);
}

void vela_activation_finish(struct vela_server *server)
{
    vela_activation_revoke_touch(server);
    vela_unlisten(&server->new_activation_token);
    vela_unlisten(&server->request_activation);
    wl_protocol_logger_destroy(server->activation_logger);
    server->activation_logger = NULL;
}

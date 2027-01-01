// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "command.h"

#include "appmenu.h"
#include "command_parse.h"
#include "test_input.h"

#include "alloc/alloc.h"
#include "a11y.h"
#include "activation.h"
#include "bindings.h"
#include "capture_watch.h"
#include "brightness.h"
#include "buffer.h"
#include "decoration.h"
#include "input.h"
#include "icons.h"
#include "interact.h"
#include "layer.h"
#include "lock.h"
#include "output.h"
#include "output_manager.h"
#include "path_security.h"
#include "power.h"
#include "process.h"
#include "render/renderer.h"
#include "security_policy.h"
#include "scene/frame.h"
#include "scene/scene.h"
#include "server.h"
#include "snap.h"
#include "switcher.h"
#include "text.h"
#include "util.h"
#include "view.h"
#include "workspace.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/multi.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>

#define MAX_LINE VELA_COMMAND_MAX_LINE // a connection sending more is closed
_Static_assert(
    VELA_COMMAND_CAFFEINE_MAX_MINUTES == VELA_CAFFEINE_MAX_MINUTES, "caffeine duration limit must match lock.h");
// The shell, Settings, the CLI and a few watchers are a handful: a peer that
// opens more only exhausts descriptors and memory.
#define MAX_CLIENTS 32

// What a connection can follow with "watch <topic>" (docs/brightness.md
// §7.2): a name, and the whole state as one line.
struct topic {
    const char *name;
    void (*write)(struct vela_server *server, struct vela_buffer *line);
};

static const struct topic topics[] = {
    { "app-menus", vela_app_menus_json }, // docs/renderer.md §9.7
    { "brightness", vela_brightness_json },
    { "capture", vela_capture_json }, // docs/screen-sharing.md §4.1
    { "lock", vela_lock_json }, // docs/start-menu.md §7.1
    { "power", vela_power_json },
};
#define TOPICS ((int)(sizeof(topics) / sizeof(topics[0])))

// A connection to the command socket.
struct client {
    struct wl_list link; // vela_commands.clients
    struct vela_server *server;
    int fd;
    struct wl_event_source *source;
    char buffer[MAX_LINE];
    size_t length;
    // Watching: per topic, the newest line not yet started (only the newest
    // matters, every line is the whole state), and the line being written.
    bool watching[TOPICS];
    char *queued[TOPICS];
    char *reply; // one ordered reply may wait behind the line being written
    bool input_closed;
    char *out;
    size_t out_length, out_done;
    bool brightness_live; // shows a brightness slider (brightness-live on)
    struct vela_power_peer power;
    pid_t shell; // supervised shell at connection time, zero for all other peers
    pid_t pid;
};

struct vela_commands {
    int fd;
    struct wl_event_source *source;
    char path[108];
    struct wl_list clients;
    int client_count;
    // Output, power, shell, title, touch and pen fixtures: only in a
    // headless session
    // started with VELA_TEST_COMMANDS=1 (the functional tests).
    bool test_commands;
};

static bool starts_with(const char *text, const char *prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

// Apply a caffeine request on the compositor thread. The confirmed command
// socket variant returns the authoritative resulting state to the shell.
static bool set_caffeine_command(
    struct vela_server *server, const char *arg, const struct vela_caffeine_request *request)
{
    if (request->action == VELA_CAFFEINE_INVALID) {
        if (starts_with(arg, "on ")) {
            wlr_log(WLR_ERROR, "Invalid caffeine duration (expected >0 to 1440 minutes)");
        } else {
            wlr_log(WLR_ERROR, "Unknown caffeine command");
        }
        return false; // Never mutate existing state for invalid input.
    }
    if (request->action == VELA_CAFFEINE_ON_FOR) {
        if (!vela_lock_set_caffeine_for(server->lock, request->minutes)) {
            vela_a11y_announce(server->a11y); // Includes fail-closed timer errors.
            return false;
        }
    } else {
        const bool on =
            request->action == VELA_CAFFEINE_TOGGLE ? !server->lock->caffeine : request->action == VELA_CAFFEINE_ON;
        vela_lock_set_caffeine(server->lock, on);
    }
    vela_a11y_announce(server->a11y);
    return true;
}

// -------------------------------------------------------------- answers --

static void state_json(struct vela_server *server, struct vela_buffer *json)
{
    const char *t = "true";
    const char *f = "false";
    struct vela_view *focused = vela_views_focused(server);
    // The cursor hidden by a touch, and the seat advertising touch
    // (docs/touch.md §5.1, §5.7).
    vela_buffer_appendf(json,
        "{\"locked\":%s,\"cursorHidden\":%s,\"touch\":%s,\"workspace\":%d,\"workspaces\":%d,\"focused\":",
        server->locked ? t : f, server->input->cursor_hidden ? t : f,
        (server->seat->capabilities & WL_SEAT_CAPABILITY_TOUCH) ? t : f, server->workspaces->current,
        server->workspaces->count);
    struct vela_readback_stats readbacks = vela_renderer_readback_stats(server->renderer);
    // The private state socket exposes retention and terminal counts so GPU
    // lifecycle tests can prove they cancelled real in-flight work.
    if (focused && focused->ext_handle && focused->ext_handle->identifier) {
        vela_buffer_append_json(json, focused->ext_handle->identifier);
    } else {
        vela_buffer_append(json, "null");
    }
    vela_buffer_appendf(json, ",\"readback\":{\"pending\":%zu,\"bytes\":%zu,\"completed\":%llu,\"cancelled\":%llu,\"failed\":%llu,\"rejected\":%llu,\"submitted\":%llu}",
        readbacks.pending, readbacks.bytes, (unsigned long long)readbacks.completed,
        (unsigned long long)readbacks.cancelled, (unsigned long long)readbacks.failed,
        (unsigned long long)readbacks.rejected, (unsigned long long)readbacks.submitted);
    struct vela_upload_stats uploads = vela_renderer_upload_stats(server->renderer);
    vela_buffer_appendf(json, ",\"upload\":{\"chunks\":%d,\"chunks_peak\":%d,\"chunks_max\":%d,"
        "\"in_place\":%llu,\"deferred\":%llu,\"replaced\":%llu,\"completed\":%llu,\"abandoned\":%llu,"
        "\"pieces\":%llu,\"rejected\":%llu}",
        uploads.chunks, uploads.chunks_peak, uploads.chunks_max, (unsigned long long)uploads.in_place,
        (unsigned long long)uploads.deferred, (unsigned long long)uploads.replaced,
        (unsigned long long)uploads.completed, (unsigned long long)uploads.abandoned,
        (unsigned long long)uploads.pieces, (unsigned long long)uploads.rejected);
    vela_buffer_append(json, ",\"snapPreview\":");
    const struct vela_snapping *snapping = server->snapping;
    if (snapping->rect && snapping->rect->color.a > 0) {
        vela_buffer_appendf(json, "[%.3f,%.3f,%.3f,%.3f]", snapping->preview->node.x, snapping->preview->node.y,
            snapping->rect->width, snapping->rect->height);
    } else {
        vela_buffer_append(json, "null");
    }
    // Keyboard Move/Size from the window menu: the command that starts it
    // and the arrow keys come through different sockets, so tests wait for
    // it here before pressing them.
    const struct vela_interaction *interaction = server->interaction;
    vela_buffer_appendf(json, ",\"keyboardInteraction\":%s",
        !interaction->keyboard.view                          ? "null"
            : interaction->keyboard.mode == VELA_CURSOR_MOVE ? "\"move\""
                                                             : "\"resize\"");
    vela_buffer_appendf(json, ",\"held\":%llu,\"outputs\":[", (unsigned long long)server->ready.held_total);
    bool first = true;
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        struct wlr_box box = vela_output_box(output);
        vela_buffer_append(json, first ? "{\"name\":" : ",{\"name\":");
        vela_buffer_append_json(json, output->wlr->name);
        vela_buffer_appendf(json,
            ",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"scale\":%g,\"transform\":%d,\"enabled\":%s,\"powered\":%s,"
            "\"frames\":%llu,"
            "\"missed\":%llu,\"scanout\":%s,\"tearing\":%s,\"deliveredScanout\":%s,\"deliveredTearing\":%s,"
            "\"scanoutFeedback\":%s,"
            "\"modeWidth\":%d,\"modeHeight\":%d,\"refreshMhz\":%d,\"adaptiveSync\":%s,"
            "\"cursor\":\"%s\",\"cursorBuffers\":\"%s\"}",
            box.x, box.y, box.width, box.height, (double)output->wlr->scale, (int)output->wlr->transform,
            output->wlr->enabled ? t : f, output->powered ? t : f, (unsigned long long)output->clock.frames_total,
            (unsigned long long)output->clock.missed_total, output->frame && output->frame->scanout ? t : f,
            output->frame && output->frame->tearing ? t : f, output->frame && output->frame->delivered.scanout ? t : f,
            output->frame && output->frame->delivered.tearing ? t : f,
            output->frame && output->frame->feedback_surface ? t : f,
            // The mode in pixels and its refresh, for Vela Report (docs/reporting.md §5).
            output->wlr->width, output->wlr->height, output->wlr->refresh,
            output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED ? t : f,
            // Which cursor the output shows and where its buffers come from
            // (docs/renderer.md, "Hardware cursor").
            vela_cursor_shown_name(vela_cursor_shown(output->wlr)),
            vela_cursor_buffers_name(output->wlr, server->cursor_allocator));
        first = false;
    }
    vela_buffer_append(json, "],\"windows\":[");
    first = true;
    struct vela_view *view; // order of recent use: the first is on top
    wl_list_for_each (view, &server->views, link) {
        if (!view->mapped || !view->ext_handle || !view->ext_handle->identifier) {
            continue;
        }
        struct wlr_box frame = vela_view_frame_box(view);
        struct vela_output *out = vela_view_output(view);
        vela_buffer_append(json, first ? "{\"id\":" : ",{\"id\":");
        vela_buffer_append_json(json, view->ext_handle->identifier);
        vela_buffer_append(json, ",\"app\":");
        vela_buffer_append_json(json, vela_view_app_id(view));
        vela_buffer_append(json, ",\"title\":");
        vela_buffer_append_json(json, vela_view_title(view));
        vela_buffer_appendf(json, ",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"output\":", frame.x, frame.y,
            frame.width, frame.height);
        if (out) {
            vela_buffer_append_json(json, out->wlr->name);
        } else {
            vela_buffer_append(json, "null");
        }
        vela_buffer_appendf(json,
            ",\"workspace\":%d,\"sticky\":%s,\"maximized\":%s,\"minimized\":%s,\"fullscreen\":%s,\"below\":%s,\"snap\":",
            view->workspace, view->sticky ? t : f, view->maximized ? t : f, view->minimized ? t : f,
            view->fullscreen ? t : f, vela_view_stays_below(view) ? t : f);
        if (vela_snap_is_none(view->snap)) {
            vela_buffer_append(json, "null");
        } else {
            vela_buffer_appendf(json, "[%d,%d,%d,%d]", view->snap.x0, view->snap.y0, view->snap.x1, view->snap.y1);
        }
        vela_buffer_appendf(json, ",\"snapGroup\":%u,\"menu\":[", view->snap_group);
        // The app's menu bar as the title bar shows it, id 0 the "…".
        struct vela_decoration_menu_entry entry;
        for (int i = 0; view->decoration && vela_decoration_menu_entry(view->decoration, i, &entry); ++i) {
            vela_buffer_appendf(
                json, "%s{\"id\":%d,\"x\":%d,\"w\":%d}", i > 0 ? "," : "", entry.id, entry.x, entry.width);
        }
        vela_buffer_append(json, "]}");
        first = false;
    }
    // The layer-shell surfaces, bottom to top, and the one with the keyboard.
    vela_buffer_append(json, "],\"layers\":[");
    first = true;
    struct vela_layer_surface *layer;
    struct vela_layer_surface *keyboard_layer = NULL;
    struct wlr_surface *keyboard_surface = server->seat->keyboard_state.focused_surface;
    wl_list_for_each (layer, &server->layer_surfaces, link) {
        const struct wlr_layer_surface_v1 *wlr = layer->wlr;
        struct vela_output *out = vela_layer_surface_output(layer);
        vela_buffer_append(json, first ? "{\"namespace\":" : ",{\"namespace\":");
        vela_buffer_append_json(json, wlr->namespace ? wlr->namespace : "");
        vela_buffer_appendf(json, ",\"layer\":%d,\"keyboard\":%d,\"mapped\":%s,\"output\":", (int)wlr->current.layer,
            (int)wlr->current.keyboard_interactive, wlr->surface->mapped ? t : f);
        if (out) {
            vela_buffer_append_json(json, out->wlr->name);
        } else {
            vela_buffer_append(json, "null");
        }
        double lx = 0, ly = 0;
        vela_node_coords(&layer->tree->node, &lx, &ly);
        vela_buffer_appendf(json, ",\"x\":%g,\"y\":%g,\"w\":%d,\"h\":%d}", lx, ly,
            wlr->surface->current.width, wlr->surface->current.height);
        if (keyboard_surface && wlr->surface == keyboard_surface) {
            keyboard_layer = layer;
        }
        first = false;
    }
    vela_buffer_append(json, "],\"focusedLayer\":");
    if (keyboard_layer) {
        vela_buffer_append_json(json, keyboard_layer->wlr->namespace ? keyboard_layer->wlr->namespace : "");
    } else {
        vela_buffer_append(json, "null");
    }
    // Who captures the screen (docs/screen-sharing.md §4.1).
    vela_buffer_append(json, ",\"capture\":");
    vela_capture_json(server, json);
    vela_buffer_append(json, "}");
}

// The visible windows of the current desktop, topmost first, with their frame
// (bar included): for the Snipping Tool.
static void window_rects_json(struct vela_server *server, struct vela_buffer *json)
{
    // [{"id":...,"title":...,"x":..,"y":..,"w":..,"h":..}], topmost first.
    vela_buffer_append(json, "[");
    bool first = true;
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (!view->mapped || view->minimized || !vela_view_on_current_workspace(view) || !view->ext_handle) {
            continue;
        }
        struct wlr_box frame = vela_view_frame_box(view);
        vela_buffer_append(json, first ? "{\"id\":" : ",{\"id\":");
        vela_buffer_append_json(json, view->ext_handle->identifier);
        vela_buffer_append(json, ",\"title\":");
        vela_buffer_append_json(json, vela_view_title(view));
        vela_buffer_appendf(json, ",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}", frame.x, frame.y, frame.width,
            frame.height);
        first = false;
    }
    vela_buffer_append(json, "]");
}

// Questions with an answer: false if the line isn't one of them.
static bool answer(struct client *client, const char *line, const struct vela_command_parsed *command)
{
    struct vela_server *server = client->server;
    struct vela_buffer reply = { 0 };
    switch (command->kind) {
    case VELA_CMD_QUERY_MODIFIERS: {
        // The shell doesn't have the keyboard when the taskbar is clicked, so
        // it doesn't know whether Shift is held (Shift+right click: the window
        // menu).
        struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
        vela_buffer_appendf(&reply, "%u", keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0);
        break;
    }
    case VELA_CMD_QUERY_WORKSPACES:
        vela_workspaces_json(server, &reply); // for a shell that has just started
        break;
    case VELA_CMD_QUERY_WINDOW_RECTS: window_rects_json(server, &reply); break;
    case VELA_CMD_QUERY_STATE: state_json(server, &reply); break;
    case VELA_CMD_QUERY_SCANOUT_POLICY:
        // Settings must report the compositor's environment, not its own.
        vela_buffer_appendf(&reply, "{\"envDisabled\":%s,\"enabled\":%s}",
            vela_env_off("VELA_SCANOUT") ? "true" : "false",
            server->scene->allow_scanout ? "true" : "false");
        break;
    case VELA_CMD_QUERY_BRIGHTNESS: vela_brightness_json(server, &reply); break;
    case VELA_CMD_QUERY_LOCK_STATE:
        // The lock's state now, told from the "watch lock" lines a watcher
        // may still have to read: SleepGuard trusts none from before it.
        vela_buffer_append(&reply, "{\"answer\":\"lock\",\"state\":");
        vela_lock_json(server, &reply);
        vela_buffer_append(&reply, "}");
        break;
    case VELA_CMD_QUERY_CAFFEINE_STATUS: vela_buffer_append(&reply, server->lock->caffeine ? "on" : "off"); break;
    case VELA_CMD_CAFFEINE_SET: {
        // Unlike the fire-and-forget CLI, the shell waits for this reply.
        // Apply first, then report the resulting compositor state, not the
        // requested one. A failed delivery cannot masquerade as "off".
        // Invalid arguments are applied too: they log, change nothing and
        // still get {"ok":false} back.
        const bool ok = set_caffeine_command(server, line + 13, &command->data.caffeine);
        char json[512];
        if (!vela_a11y_json(server->a11y, json, sizeof(json))) {
            return true;
        }
        vela_buffer_appendf(&reply, "{\"ok\":%s,\"state\":%s}", ok ? "true" : "false", json);
        break;
    }
    case VELA_CMD_ALLOW_ACTIVATION:
        // The user clicked a notification of this process. Answered, because
        // the shell tells the app only once its request would be approved.
        if (command->valid) {
            vela_activation_grant_x11(server, command->data.pid);
        }
        vela_buffer_append(&reply, command->valid ? "ok" : "invalid");
        break;
    case VELA_CMD_QUERY_ACCESSIBILITY: {
        char json[512];
        if (!vela_a11y_json(server->a11y, json, sizeof(json))) {
            return true; // doesn't fit: no answer
        }
        vela_buffer_append(&reply, json);
        break;
    }
    case VELA_CMD_TEST_INPUT:
        // test-touch, test-pen: answered once handled, so that a test's events
        // arrive in the order it sends them (docs/touch.md §10).
        if (!vela_commands_test_mode(server)) {
            wlr_log(WLR_ERROR, "Refused a test-only command: start a headless compositor with VELA_TEST_COMMANDS=1");
            vela_buffer_append(&reply, "{\"ok\":false,\"error\":\"test commands are off\"}");
        } else if (!command->valid) {
            vela_buffer_append(&reply, "{\"ok\":false,\"error\":\"invalid arguments\"}");
        } else {
            vela_test_input_command(server, &command->data.test_input, &reply);
        }
        break;
    default: return false;
    }
    vela_buffer_append(&reply, "\n");
    client->reply = reply.data;
    return true;
}

// ------------------------------------------------------------ commands --

static void refresh_decorations(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        vela_view_refresh_decoration(view);
    }
}

static struct wlr_render_color to_wlr_color(struct vela_command_color c)
{
    return (struct wlr_render_color) { c.r, c.g, c.b, c.a };
}

static bool same_color(const struct wlr_render_color *a, const struct wlr_render_color *b)
{
    return a->r == b->r && a->g == b->g && a->b == b->b && a->a == b->a;
}

// mica #active #inactive: the title bars' colors, computed by the shell
// (common/src/mica.h, micaFromTint) in the apps' mode.
static void mica(struct vela_server *server, const struct vela_mica_args *args)
{
    const struct wlr_render_color active = to_wlr_color(args->active);
    const struct wlr_render_color inactive = to_wlr_color(args->inactive);
    if (server->has_mica && same_color(&active, &server->mica_active)
        && same_color(&inactive, &server->mica_inactive)) {
        return;
    }
    server->has_mica = true;
    server->mica_active = active;
    server->mica_inactive = inactive;
    ++server->look_version;
    refresh_decorations(server);
}

// blur-look <scope> <saturation> <strength> <tint> <glass>: a theme's blur-*
// keys (struct vela_blur_look), for every acrylic surface ("*") or for the
// shell panel with that layer namespace (the theme and its style's). -1:
// Vela's own; glass 1: the panel has a style.
static void blur_look(struct vela_server *server, const struct vela_blur_look_args *args)
{
    const struct vela_blur_look look = {
        .saturation = args->saturation,
        .strength = args->strength,
        .tint = args->tint,
        .glass = args->glass,
    };
    const struct vela_blur_look now =
        vela_scene_blur_look(server->scene, strcmp(args->scope, "*") == 0 ? NULL : args->scope);
    if (look.saturation == now.saturation && look.strength == now.strength && look.tint == now.tint
        && look.glass == now.glass && vela_scene_has_blur_look(server->scene, args->scope)) {
        return; // the shell sends the whole look again on every change
    }
    if (!vela_scene_set_blur_look(server->scene, args->scope, look)) {
        wlr_log(WLR_ERROR, "blur-look: no room for %s", args->scope);
        return;
    }
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        vela_output_frame_damage_whole(output->frame);
    }
}

// theme <shell> <apps> [<accent>]: "light" or "dark", Vela's mode and the
// apps' mode, and the accent as #rrggbb (an older shell doesn't send it: the
// default stays).
static void theme(struct vela_server *server, const struct vela_theme_args *args)
{
    const bool shell_light = args->shell_light;
    const bool apps_light = args->apps_light;
    const struct wlr_render_color accent = args->has_accent ? to_wlr_color(args->accent) : server->accent;
    if (shell_light == server->light_shell && apps_light == server->light_apps
        && same_color(&accent, &server->accent)) {
        return;
    }
    server->accent = accent;
    server->light_shell = shell_light;
    server->light_apps = apps_light;
    // Windows 11's acrylic tint, dark or light (premultiplied sRGB).
    server->scene->acrylic_tint = shell_light
        ? (struct wlr_render_color) { 0.95f * 0.55f, 0.95f * 0.55f, 0.96f * 0.55f, 0.55f }
        : (struct wlr_render_color) { 0.11f * 0.55f, 0.11f * 0.55f, 0.12f * 0.55f, 0.55f };
    ++server->look_version;
    refresh_decorations(server);
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        vela_output_frame_damage_whole(output->frame);
    }
}

// workspace switch|close <n>, workspace new [switch], workspace rename <n>
// <name>, workspace move <from> <to>: from Task View.
static void workspace(struct vela_server *server, const struct vela_workspace_args *args)
{
    if (server->locked) {
        return;
    }
    switch (args->verb) {
    case VELA_WORKSPACE_SWITCH: vela_workspaces_switch(server, args->a, true); break;
    case VELA_WORKSPACE_NEW: {
        int index = vela_workspaces_add(server);
        if (args->switch_to_new) {
            vela_workspaces_switch(server, index, true);
        }
        break;
    }
    case VELA_WORKSPACE_CLOSE: vela_workspaces_remove(server, args->a); break;
    case VELA_WORKSPACE_RENAME: vela_workspaces_rename(server, args->a, args->name); break;
    case VELA_WORKSPACE_MOVE: vela_workspaces_move(server, args->a, args->b); break;
    case VELA_WORKSPACE_INVALID: break;
    }
}

// on, off or toggle.
static bool wanted(enum vela_command_toggle mode, bool now)
{
    return mode == VELA_COMMAND_TOGGLE_FLIP ? !now : mode == VELA_COMMAND_TOGGLE_ON;
}

// window <ext-foreign-toplevel identifier | active> <action>: from the window
// menu.
static void window(struct vela_server *server, const struct vela_window_args *args)
{
    struct vela_view *target = NULL;
    if (args->active) {
        target = vela_views_focused(server);
    } else {
        struct vela_view *view;
        wl_list_for_each (view, &server->views, link) {
            const char *identifier = view->ext_handle ? view->ext_handle->identifier : NULL;
            if (identifier && strlen(identifier) == args->id_length
                && strncmp(identifier, args->id, args->id_length) == 0) {
                target = view;
            }
        }
    }
    if (target && !server->locked) {
        vela_window_action(server, target, &args->parsed_action);
    }
}

// "End task": kills the processes of that app's windows at once, without
// asking (like Windows).
static void end_task(struct vela_server *server, const char *app_id)
{
    int count = wl_list_length(&server->views);
    pid_t *pids = VELA_NEW_N(pid_t, (size_t)count + 1);
    int n = 0;
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        pid_t pid = vela_view_pid(view);
        bool known = false;
        for (int i = 0; i < n; ++i) {
            known = known || pids[i] == pid;
        }
        if (strcmp(app_id, vela_view_app_id(view)) == 0 && pid > 1 && pid != getpid() && !known) {
            pids[n++] = pid;
        }
    }
    for (int i = 0; i < n; ++i) {
        wlr_log(WLR_INFO, "End task: %s (process %d)", app_id, (int)pids[i]);
        kill(pids[i], SIGKILL);
    }
    free(pids);
}

// brightness <output> <value>, value from 0 to 1 (docs/brightness.md §7.2).
static void brightness(struct vela_server *server, const char *arguments, const struct vela_command_parsed *command)
{
    if (!command->valid
        || !vela_brightness_set(server, command->data.brightness.output, command->data.brightness.value)) {
        wlr_log(WLR_DEBUG, "Brightness: \"%s\" not applied", arguments);
    }
}

// Commands without an answer. vela_command_parse_line has classified the line
// once (command_parse.c, the code libFuzzer runs): a verb whose arguments
// don't parse does nothing.
static void run_command(struct vela_server *server, const char *line, const struct vela_command_parsed *command)
{
    struct vela_a11y *a11y = server->a11y;
    if (command->test_only && !(server->commands && server->commands->test_commands)) {
        wlr_log(WLR_ERROR, "Refused a test-only command: start a headless compositor with VELA_TEST_COMMANDS=1");
        return;
    }
    const bool valid = command->valid;
    switch (command->kind) {
    case VELA_CMD_LOGOUT:
        wlr_log(WLR_INFO, "Exit requested by the shell");
        vela_server_quit(server);
        break;
    case VELA_CMD_MICA:
        if (valid) {
            mica(server, &command->data.mica);
        }
        break;
    case VELA_CMD_THEME:
        if (valid) {
            theme(server, &command->data.theme);
        }
        break;
    case VELA_CMD_BLUR_LOOK:
        if (valid) {
            blur_look(server, &command->data.blur_look);
        }
        break;
    case VELA_CMD_PASTE:
        vela_input_paste(server->input); // Win+V: the shell has put the item on the clipboard
        break;
    case VELA_CMD_BRIGHTNESS_PROBE:
        vela_brightness_probe(server, command->data.text); // Settings is showing this output
        break;
    case VELA_CMD_BRIGHTNESS: brightness(server, line + 11, command); break;
    case VELA_CMD_RELOAD_CURSOR: vela_input_reload_cursor(server->input); break;
    case VELA_CMD_RELOAD_ICONS:
        vela_icons_destroy(server->icons);
        server->icons = NULL;
        vela_views_refresh_decoration_icons(server);
        break;
    case VELA_CMD_RELOAD_FONT:
        vela_text_destroy(server->text);
        server->text = NULL;
        server->text_loaded = false;
        vela_views_refresh_decoration_text(server);
        break;
    case VELA_CMD_WORKSPACE:
        if (valid) {
            workspace(server, &command->data.workspace);
        }
        break;
    case VELA_CMD_RELOAD_CONFIG:
        // Settings changed vela.conf.
        wlr_log(WLR_INFO, "Settings: reloading vela.conf");
        vela_lock_load_settings(server->lock);
        vela_input_reload(server->input); // keyboards, mice and touchpads
        vela_output_load_settings(server);
        vela_brightness_load_settings(server);
        vela_a11y_load(a11y);
        break;
    case VELA_CMD_NIGHT_LIGHT:
        // From quick settings: night-light on|off|toggle (and likewise
        // filters, magnifier, sticky keys).
        vela_a11y_set_night_light(a11y, wanted(command->data.toggle, a11y->night_light), true);
        break;
    case VELA_CMD_COLOR_FILTER:
        vela_a11y_set_color_filter(a11y, wanted(command->data.toggle, a11y->color_filter), true);
        break;
    case VELA_CMD_MAGNIFIER: vela_a11y_set_magnifier(a11y, wanted(command->data.toggle, a11y->magnifier)); break;
    case VELA_CMD_STICKY_KEYS:
        vela_a11y_set_sticky_keys(a11y, wanted(command->data.toggle, a11y->sticky_keys), true);
        break;
    case VELA_CMD_CAFFEINE:
        // Existing CLI remains fire-and-forget; only the shell uses the
        // caffeine-set command with a synchronized state reply.
        (void)set_caffeine_command(server, line + 9, &command->data.caffeine);
        break;
    case VELA_CMD_SWITCHER_PICK:
        // A click on an Alt+Tab preview: switch to that window.
        if (valid) {
            vela_switcher_pick(server, command->data.index);
        }
        break;
    case VELA_CMD_TEST_SHELL:
        vela_capture_watch_test_shell(server->capture_watch, command->data.text);
        vela_layers_identify_shell(server);
        break;
    case VELA_CMD_TEST_OUTPUT: vela_test_output_command(server, command->data.text); break;
    case VELA_CMD_TEST_TITLE_LINE_BOX:
        // For tests: titles drawn from now on keep only their line box and a
        // column, uncropped, as before their ink was kept (decoration.c).
        server->test_title_line_box = command->data.flag;
        break;
    case VELA_CMD_TEST_POWER: {
        // For tests: turns outputs off and on like inactivity does, headless
        // ones only (like test-output).
        struct vela_output *output;
        wl_list_for_each (output, &server->outputs, link) {
            if (wlr_output_is_headless(output->wlr)) {
                vela_output_set_powered(output, command->data.flag);
            }
        }
        break;
    }
    case VELA_CMD_LOCK:
        vela_lock_screen(server->lock); // for example before suspending the computer
        break;
    case VELA_CMD_WINDOW:
        if (valid) {
            window(server, &command->data.window);
        }
        break;
    case VELA_CMD_APP_MENU:
        if (valid) {
            vela_app_menu_set(server, &command->data.app_menu);
        }
        break;
    case VELA_CMD_APP_MENU_ACTIVE:
        if (valid) {
            vela_app_menu_set_active(server, &command->data.app_menu_active);
        }
        break;
    case VELA_CMD_APP_MENU_REGISTRAR: vela_app_menu_registrar(server); break;
    case VELA_CMD_APP_MENU_REGISTER:
        if (valid) {
            vela_app_menu_register(server, &command->data.app_menu_registration);
        }
        break;
    case VELA_CMD_APP_MENU_UNREGISTER:
        if (valid) {
            vela_app_menu_unregister(server, &command->data.app_menu_registration);
        }
        break;
    case VELA_CMD_END_TASK: end_task(server, command->data.text); break;
    case VELA_CMD_UNKNOWN: wlr_log(WLR_DEBUG, "Unknown command: %s", line); break;
    default: break; // empty lines; connection lines and questions are handled before
    }
}

// -------------------------------------------------------------- watching --

static int topic_index(const char *name)
{
    for (int i = 0; i < TOPICS; ++i) {
        if (strcmp(topics[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static void stop_watching(struct client *client)
{
    for (int i = 0; i < TOPICS; ++i) {
        client->watching[i] = false;
        free(client->queued[i]);
        client->queued[i] = NULL;
    }
    free(client->reply);
    client->reply = NULL;
    free(client->out);
    client->out = NULL;
}

// Writes what it can without blocking; the rest when the socket has room. A
// watcher that stops reading misses states in between, never the last one.
static void flush(struct client *client)
{
    for (;;) {
        if (!client->out) {
            client->out = client->reply;
            client->reply = NULL;
            for (int i = 0; i < TOPICS && !client->out; ++i) {
                if (client->queued[i]) {
                    client->out = client->queued[i];
                    client->queued[i] = NULL;
                }
            }
            if (!client->out) {
                break;
            }
            client->out_length = strlen(client->out);
            client->out_done = 0;
        }
        ssize_t n = send(client->fd, client->out + client->out_done, client->out_length - client->out_done,
            MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        }
        if (n <= 0) {
            stop_watching(client); // gone: the hangup closes it
            break;
        }
        client->out_done += (size_t)n;
        if (client->out_done == client->out_length) {
            free(client->out);
            client->out = NULL;
        }
    }
    uint32_t mask = client->reply || client->input_closed ? 0 : WL_EVENT_READABLE;
    wl_event_source_fd_update(client->source, mask | (client->out ? WL_EVENT_WRITABLE : 0));
}

static void queue(struct client *client, int topic, const char *line)
{
    free(client->queued[topic]);
    client->queued[topic] = vela_strdup(line);
    // The writable callback also resumes dispatch of buffered requests.
    wl_event_source_fd_update(
        client->source, WL_EVENT_WRITABLE | (client->reply || client->input_closed ? 0 : WL_EVENT_READABLE));
}

static char *topic_line(struct vela_server *server, int topic)
{
    struct vela_buffer line = { 0 };
    topics[topic].write(server, &line);
    vela_buffer_append(&line, "\n");
    char *text = vela_strdup(vela_buffer_text(&line));
    vela_buffer_finish(&line);
    return text;
}

bool vela_commands_test_mode(struct vela_server *server)
{
    return server->commands && server->commands->test_commands;
}

void vela_commands_notify(struct vela_server *server, const char *name)
{
    int topic = topic_index(name);
    if (!server->commands || topic < 0) {
        return;
    }
    char *line = NULL;
    struct client *client;
    wl_list_for_each (client, &server->commands->clients, link) {
        if (client->watching[topic]) {
            if (!line) {
                line = topic_line(server, topic);
            }
            queue(client, topic, line);
        }
    }
    free(line);
}

static void watch(struct client *client, const char *name)
{
    int topic = topic_index(name);
    if (topic < 0) {
        wlr_log(WLR_DEBUG, "Nothing to watch called \"%s\"", name);
        return;
    }
    client->watching[topic] = true;
    char *line = topic_line(client->server, topic);
    queue(client, topic, line); // the state now, then every change
    free(line);
}

// Live sync is on while any connection shows a slider: a client that closes
// counts as off (§7.2).
static void update_brightness_live(struct vela_server *server)
{
    bool live = false;
    struct client *client;
    wl_list_for_each (client, &server->commands->clients, link) {
        live = live || client->brightness_live;
    }
    vela_brightness_live(server, live);
}

// Lines about the connection itself: false if the line isn't one of them.
static bool connection_line(struct client *client, const struct vela_command_parsed *command)
{
    switch (command->kind) {
    case VELA_CMD_WATCH: watch(client, command->data.text); return true;
    case VELA_CMD_BRIGHTNESS_LIVE:
        client->brightness_live = command->data.flag;
        update_brightness_live(client->server);
        return true;
    default: return false;
    }
}

// --------------------------------------------------------------- socket --

static void client_destroy(struct client *client)
{
    bool live = client->brightness_live;
    wl_list_remove(&client->link);
    vela_power_disconnect(client->server, &client->power);
    if (client->server->commands) {
        --client->server->commands->client_count;
    }
    wl_event_source_remove(client->source);
    close(client->fd);
    stop_watching(client);
    if (live && client->server->commands) {
        update_brightness_live(client->server);
    }
    free(client);
}

// Only the installed backend may declare that the Inhibit route works.
// Check on its first request, never on an input or frame path.
static bool portal_peer(pid_t pid)
{
    char expected[PATH_MAX], peer[64];
    struct stat target, running;
    snprintf(peer, sizeof(peer), "/proc/%d/exe", (int)pid);
    return vela_find_executable("xdg-desktop-portal-vela", "shell/portal", expected, sizeof(expected))
        && stat(expected, &target) == 0 && stat(peer, &running) == 0 && target.st_dev == running.st_dev
        && target.st_ino == running.st_ino;
}

static int handle_client(int fd, uint32_t mask, void *data)
{
    struct client *client = data;
    struct vela_server *server = client->server;
    if (mask & WL_EVENT_WRITABLE) {
        flush(client);
    }
    // At most one input buffer per turn. When a reply is waiting, leave the
    // remaining requests here and apply socket backpressure until it moves.
    if (!client->reply && !client->input_closed && client->length < MAX_LINE) {
        ssize_t n;
        do {
            n = read(fd, client->buffer + client->length, MAX_LINE - client->length);
        } while (n < 0 && errno == EINTR);
        if (n > 0) {
            client->length += (size_t)n;
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            client->input_closed = true;
        }
    }
    size_t used = 0;
    while (!client->reply && used < client->length) {
        const char *line = NULL;
        const enum vela_command_line_status status =
            vela_command_next_line(client->buffer, client->length, &used, &line);
        if (status == VELA_COMMAND_LINE_NEED_MORE) {
            break;
        }
        if (status == VELA_COMMAND_LINE_MALFORMED) {
            continue; // discard the entire malformed line
        }
        if (starts_with(line, "power-")) {
            if (starts_with(line, "power-portal ") && !client->power.portal && !portal_peer(client->pid)) {
                client->reply = vela_strdup("error\n");
                flush(client);
                continue;
            }
            const bool connected = !client->input_closed && !(mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR));
            const char *answer = vela_power_command(
                server, &client->power, connected && client->shell > 0 && client->shell == server->shell.pid, line);
            if (answer) {
                client->reply = vela_strdup(answer);
                flush(client);
            }
            continue;
        }
        struct vela_command_parsed command;
        vela_command_parse_line(line, &command);
        if (connection_line(client, &command) || answer(client, line, &command)) {
            flush(client);
        } else {
            run_command(server, line, &command);
        }
    }
    client->length -= used;
    memmove(client->buffer, client->buffer + used, client->length);
    if ((mask & (WL_EVENT_ERROR | WL_EVENT_HANGUP)) || (!used && client->length == MAX_LINE && !client->reply)
        || (client->input_closed && !client->out && !client->reply)) {
        client_destroy(client);
    }
    return 0;
}

// The socket file is private to this user, but the descriptor may have been
// passed on, and the runtime directory may be reachable from a sandbox.
// Every command acts on the whole session: only this user's unsandboxed
// processes may talk to it.
static bool peer_allowed(struct vela_server *server, int fd, pid_t *shell, pid_t *pid)
{
    struct ucred peer = { 0 };
    socklen_t length = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0 || length != sizeof(peer)) {
        wlr_log_errno(WLR_ERROR, "Command socket: can't identify a peer; refused");
        return false;
    }
    if (peer.uid != geteuid()) {
        wlr_log(WLR_ERROR, "Command socket: refused a peer of another user (uid %u)", (unsigned)peer.uid);
        return false;
    }
    // Only a peer verified to be outside a sandbox: one that exited right
    // after sending its commands, or hides its /proc root, is refused too.
    enum vela_sandbox sandbox = vela_peer_sandbox(fd, peer.pid);
    if (sandbox != VELA_SANDBOX_NONE) {
        wlr_log(WLR_ERROR, "Command socket: refused a %s peer (process %d)",
            sandbox == VELA_SANDBOX_UNKNOWN ? "unverifiable" : "sandboxed", (int)peer.pid);
        return false;
    }
    *pid = peer.pid;
    *shell = vela_supervised_shell_peer(server, peer.pid) ? server->shell.pid : 0;
    // Keep the last slot for the supervised shell until its power channel
    // is established. A replacement gets that slot back on disconnect.
    const int limit = *shell || vela_power_managed(server) ? MAX_CLIENTS : MAX_CLIENTS - 1;
    if (*shell && server->commands->client_count == MAX_CLIENTS && !vela_power_managed(server)) {
        // A different socket of this shell can win the race at startup.
        // Give the incoming connection a chance to establish control.
        struct client *client;
        wl_list_for_each(client, &server->commands->clients, link)
        {
            if (client->shell && !client->power.control) {
                client_destroy(client);
                break;
            }
        }
    }
    if (server->commands->client_count >= limit) {
        wlr_log(WLR_ERROR, "Command socket: %d connections already open; refused another", MAX_CLIENTS);
        return false;
    }
    return true;
}

static void find_headless(struct wlr_backend *candidate, void *data)
{
    if (wlr_backend_is_headless(candidate)) {
        *(bool *)data = true;
    }
}

// Only the functional tests drive outputs, power and the capture indicator
// through the socket: they ask for it, and only on the headless backend.
static bool test_commands_enabled(struct vela_server *server)
{
    if (!vela_env_one("VELA_TEST_COMMANDS")) {
        return false;
    }
    bool headless = false;
    wlr_multi_for_each_backend(server->backend, find_headless, &headless);
    if (!headless || server->session) {
        wlr_log(WLR_ERROR, "VELA_TEST_COMMANDS ignored: only for a headless compositor");
        return false;
    }
    wlr_log(WLR_INFO, "VELA_TEST_COMMANDS: test-only commands enabled on the command socket");
    return true;
}

static int handle_connection(int fd, uint32_t mask, void *data)
{
    struct vela_server *server = data;
    int client_fd = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (client_fd < 0) {
        return 0;
    }
    pid_t shell = 0, pid = 0;
    if (!peer_allowed(server, client_fd, &shell, &pid)) {
        close(client_fd);
        return 0;
    }
    struct client *client = VELA_NEW(struct client);
    client->server = server;
    client->fd = client_fd;
    client->shell = shell;
    client->pid = pid;
    client->source = wl_event_loop_add_fd(server->loop, client_fd, WL_EVENT_READABLE, handle_client, client);
    if (!client->source) {
        // Descriptors exhausted (epoll or the duplicate): drop this client.
        wlr_log_errno(WLR_ERROR, "Can't watch a command connection");
        close(client_fd);
        free(client);
        return 0;
    }
    wl_list_insert(server->commands->clients.prev, &client->link);
    ++server->commands->client_count;
    return 0;
}

void vela_commands_listen(struct vela_server *server)
{
    struct vela_commands *commands = VELA_NEW(struct vela_commands);
    commands->fd = -1;
    wl_list_init(&commands->clients);
    server->commands = commands;
    commands->test_commands = test_commands_enabled(server);
    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir || !vela_runtime_dir_private(runtime_dir)
        || !vela_path_component_safe(server->socket_name)
        || !vela_format(commands->path, sizeof(commands->path), "%s/vela-%s.sock", runtime_dir,
            server->socket_name)) {
        wlr_log(WLR_ERROR, "No command socket: XDG_RUNTIME_DIR must be a private directory owned by this user");
        commands->path[0] = '\0';
        return;
    }
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", commands->path);
    // Left over from a previous run: only a socket of ours, never whatever
    // else has that name.
    struct stat previous;
    if (lstat(commands->path, &previous) == 0) {
        if (!S_ISSOCK(previous.st_mode) || previous.st_uid != geteuid()) {
            wlr_log(WLR_ERROR, "No command socket: %s exists and is not a socket of this user", commands->path);
            commands->path[0] = '\0';
            return;
        }
        unlink(commands->path);
    }
    commands->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    // No umask() around bind(): it is process-wide, and other threads (the
    // Vulkan driver's) could create files meanwhile. The private runtime
    // directory checked above already keeps other users from reaching the
    // socket before the chmod below.
    if (commands->fd < 0 || bind(commands->fd, (struct sockaddr *)&address, sizeof(address)) != 0
        || listen(commands->fd, 4) != 0) {
        wlr_log_errno(WLR_ERROR, "Can't listen for commands on %s", commands->path);
        if (commands->fd >= 0) {
            close(commands->fd);
            commands->fd = -1;
            unlink(commands->path);
        }
        return;
    }
    if (chmod(commands->path, 0600) != 0) {
        wlr_log_errno(WLR_ERROR, "Can't restrict %s", commands->path);
    }
    commands->source = wl_event_loop_add_fd(server->loop, commands->fd, WL_EVENT_READABLE, handle_connection, server);
    if (!commands->source) {
        wlr_log_errno(WLR_ERROR, "Can't watch for commands on %s", commands->path);
        close(commands->fd);
        commands->fd = -1;
        unlink(commands->path);
    }
}

void vela_commands_stop(struct vela_server *server)
{
    struct vela_commands *commands = server->commands;
    if (!commands) {
        return;
    }
    struct client *client, *next;
    wl_list_for_each_safe (client, next, &commands->clients, link) {
        client_destroy(client);
    }
    if (commands->source) {
        wl_event_source_remove(commands->source);
    }
    if (commands->fd >= 0) {
        close(commands->fd);
        unlink(commands->path);
    }
    free(commands);
    server->commands = NULL;
}

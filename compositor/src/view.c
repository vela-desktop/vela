// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "view.h"

#include "activation.h"
#include "alloc/alloc.h"
#include "capture_watch.h"
#include "client_policy.h"
#include "command.h"
#include "interact.h"
#include "input.h"
#include "focus.h"
#include "bindings.h"
#include "decoration.h"
#include "layer.h"
#include "listen.h"
#include "output.h"
#include "popup.h"
#include "render/renderer.h"
#include "scene/capture.h"
#include "scene/scene.h"
#include "security_policy.h"
#include "server.h"
#include "snapshot.h"
#include "util.h"
#include "workspace.h"
#include "vela-toplevel-identifier-v1-protocol.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/config.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#include <xcb/xcb_icccm.h>
#endif

#define CORNER_RADIUS 8.0 // logical, like Windows 11

// ------------------------------------------------------------ to the app --

struct wlr_surface *vela_view_surface(const struct vela_view *view)
{
#if WLR_HAS_XWAYLAND
    if (view->x11) {
        return view->x11->surface;
    }
#endif
    return view->xdg->base->surface;
}

int vela_view_title_bar_height(const struct vela_view *view)
{
    return view->decoration && !view->fullscreen ? VELA_DECORATION_HEIGHT : 0;
}

struct wlr_box vela_view_geometry(const struct vela_view *view)
{
    int bar = vela_view_title_bar_height(view);
    if (view->xdg) {
        // With Vela's bar the frame starts above the surface.
        struct wlr_box g = view->xdg->base->geometry;
        return (struct wlr_box) { g.x, g.y - bar, g.width, g.height + bar };
    }
#if WLR_HAS_XWAYLAND
    // X11: no shadow margins; Vela's bar, if any, sits on top. The window is
    // in pixels of its output.
    if (view->x11) {
        double density = view->x11_density > 0.0 ? view->x11_density : 1.0;
        return (struct wlr_box) { 0, -bar, (int)lround(view->x11->width / density),
            (int)lround(view->x11->height / density) + bar };
    }
#endif
    return (struct wlr_box) { 0 };
}

bool vela_view_configurable(const struct vela_view *view)
{
    if (view->xdg) {
        return view->xdg->base->initialized;
    }
#if WLR_HAS_XWAYLAND
    return view->x11->surface != NULL;
#else
    return false;
#endif
}

static size_t utf8_char_length(const unsigned char *s, size_t remaining)
{
    unsigned char b0 = s[0];
    if (b0 < 0x80) {
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        return remaining >= 2 && (s[1] & 0xC0) == 0x80 ? 2 : 0;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (remaining < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) {
            return 0;
        }
        if ((b0 == 0xE0 && s[1] < 0xA0) || (b0 == 0xED && s[1] >= 0xA0)) {
            return 0;
        }
        return 3;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (remaining < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) {
            return 0;
        }
        if ((b0 == 0xF0 && s[1] < 0x90) || (b0 == 0xF4 && s[1] > 0x8F)) {
            return 0;
        }
        return 4;
    }
    return 0;
}

// Copies `raw` into `out` (at most `max_bytes` UTF-8 bytes + NUL), stripping
// control characters and replacing invalid UTF-8 bytes with U+FFFD.
static void sanitize_client_text(const char *raw, char *out, size_t max_bytes, bool space_whitespace)
{
    if (!raw) {
        out[0] = '\0';
        return;
    }
    size_t used = 0;
    const unsigned char *s = (const unsigned char *)raw;
    size_t remaining = strlen(raw);
    while (remaining > 0) {
        if (*s < 0x20 || *s == 0x7F) {
            if (space_whitespace && (*s == '\t' || *s == '\n' || *s == '\r')) {
                if (used + 1 > max_bytes) {
                    break;
                }
                out[used++] = ' ';
            }
            ++s;
            --remaining;
            continue;
        }
        if (*s < 0x80) {
            if (used + 1 > max_bytes) {
                break;
            }
            out[used++] = (char)*s++;
            --remaining;
            continue;
        }
        size_t len = utf8_char_length(s, remaining);
        if (len > 0) {
            if (used + len > max_bytes) {
                break;
            }
            memcpy(out + used, s, len);
            used += len;
            s += len;
            remaining -= len;
        } else {
            if (used + 3 > max_bytes) {
                break;
            }
            memcpy(out + used, "\xEF\xBF\xBD", 3);
            used += 3;
            ++s;
            --remaining;
        }
    }
    out[used] = '\0';
}

void vela_view_sync_metadata(struct vela_view *view)
{
    const char *raw_title = view->xdg ? view->xdg->title : NULL;
    const char *raw_id = view->xdg ? view->xdg->app_id : NULL;
#if WLR_HAS_XWAYLAND
    if (view->x11) {
        raw_title = view->x11->title;
        raw_id = view->x11->class;
    }
#endif
    sanitize_client_text(raw_title, view->title_clean, VELA_VIEW_TITLE_MAX, true);
    sanitize_client_text(raw_id, view->app_id_clean, VELA_VIEW_APP_ID_MAX, false);
}

const char *vela_view_title(const struct vela_view *view)
{
    return view->title_clean;
}

const char *vela_view_app_id(const struct vela_view *view)
{
    return view->app_id_clean;
}

void vela_view_end_task(struct vela_server *server, struct vela_view *target)
{
    if (!target) {
        return;
    }
    const char *app_id = vela_view_app_id(target);
    int count = wl_list_length(&server->views);
    pid_t *pids = VELA_NEW_N(pid_t, (size_t)count + 2);
    int n = 0;
    pid_t self = getpid();
    pid_t target_pid = vela_view_pid(target);
    if (target_pid > 1 && target_pid != self) {
        pids[n++] = target_pid;
    }
    if (app_id[0]) {
        struct vela_view *view;
        wl_list_for_each(view, &server->views, link)
        {
            if (strcmp(app_id, vela_view_app_id(view)) != 0) {
                continue;
            }
            pid_t pid = vela_view_pid(view);
            if (pid <= 1 || pid == self) {
                continue;
            }
            bool known = false;
            for (int i = 0; i < n; ++i) {
                if (pids[i] == pid) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                pids[n++] = pid;
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        wlr_log(WLR_INFO, "End task: %s (process %d)", app_id[0] ? app_id : "(unnamed)", (int)pids[i]);
        kill(pids[i], SIGKILL);
    }
    free(pids);
}

bool vela_view_is_system_prompt(const struct vela_view *view)
{
    // The name is checked live (an app id can change after map); the
    // program, which can't, once at map (security_policy.h).
    return view->prompt_program && vela_system_prompt_name(vela_view_app_id(view));
}

// Whether the window's process is a system prompt program installed by the
// system, outside any sandbox. X11 windows never are: their client is
// Xwayland, and _NET_WM_PID is whatever the app writes.
static bool view_runs_prompt_program(struct vela_view *view)
{
    if (!view->xdg || !view->xdg->resource) {
        return false;
    }
    struct wl_client *client = wl_resource_get_client(view->xdg->resource);
    if (vela_client_sandboxed(view->server, client)) {
        return false;
    }
    pid_t pid = 0;
    wl_client_get_credentials(client, &pid, NULL, NULL);
    char exe[PATH_MAX];
    if (!vela_peer_program(wl_client_get_fd(client), pid, exe, sizeof(exe))) {
        return false;
    }
    // The functional tests install their stand-in prompt in a private
    // directory; only a headless compositor started for tests honours it.
    const char *test_dir = vela_commands_test_mode(view->server) ? getenv("VELA_TEST_PROMPT_DIR") : NULL;
    if (test_dir && test_dir[0] == '/') {
        return vela_system_prompt_program(exe, test_dir);
    }
    return vela_system_prompt_program(exe, "/usr") || vela_system_prompt_listed(exe, VELA_SYSTEM_PROMPTS_FILE, 0);
}

static struct vela_view *view_parent(const struct vela_view *view)
{
    if (view->xdg) {
        return view->xdg->parent ? view->xdg->parent->base->data : NULL;
    }
#if WLR_HAS_XWAYLAND
    return (view->x11 && view->x11->parent) ? view->x11->parent->data : NULL;
#else
    return NULL;
#endif
}

void vela_view_configure_size(struct vela_view *view, double width, double height)
{
    // Sizes are of the whole frame: the app gets the part below Vela's bar.
    double app_height = height > 0 ? fmax(1.0, height - vela_view_title_bar_height(view)) : 0;
    if (view->xdg) {
        // A resize, its cancellation and a restore can all be followed by
        // another shortcut before the client commits the requested size.
        view->size_serial = wlr_xdg_toplevel_set_size(view->xdg, (int)lround(width), (int)lround(app_height));
        view->size_pending = view->mapped && width > 0 && app_height > 0;
        view->margin_x = view->xdg->base->geometry.x;
        view->margin_y = view->xdg->base->geometry.y;
        return;
    }
    view->x11_width = width;
    view->x11_height = app_height;
    vela_view_sync_x11(view);
}

void vela_view_send_maximized(struct vela_view *view, bool on)
{
    if (view->xdg) {
        wlr_xdg_toplevel_set_maximized(view->xdg, on);
        return;
    }
#if WLR_HAS_XWAYLAND
    wlr_xwayland_surface_set_maximized(view->x11, on, on);
#endif
}

static void send_fullscreen(struct vela_view *view, bool on)
{
    if (view->xdg) {
        wlr_xdg_toplevel_set_fullscreen(view->xdg, on);
        return;
    }
#if WLR_HAS_XWAYLAND
    wlr_xwayland_surface_set_fullscreen(view->x11, on);
#endif
}

// The minimized state has no xdg_toplevel configure state to send, but an
// XWayland surface needs it mirrored: wlroots then writes the WM_STATE
// property (Iconic/Normal) that clients like Wine wait for before they
// accept focus again. Without it a deactivated Wine window stays in
// "WM_STATE change pending" forever and ignores every WM_TAKE_FOCUS.
static void send_minimized(struct vela_view *view, bool on)
{
#if WLR_HAS_XWAYLAND
    if (view->x11) {
        wlr_xwayland_surface_set_minimized(view->x11, on);
    }
#endif
}

void vela_view_send_tiled(struct vela_view *view, uint32_t edges)
{
    if (view->xdg) {
        wlr_xdg_toplevel_set_tiled(view->xdg, edges);
    }
}

static void send_activated(struct vela_view *view, bool on)
{
    if (view->xdg) {
        if (view->xdg->base->initialized) {
            wlr_xdg_toplevel_set_activated(view->xdg, on);
        }
        return;
    }
#if WLR_HAS_XWAYLAND
    if (view->x11->surface) {
        wlr_xwayland_surface_activate(view->x11, on);
        if (on) {
            wlr_xwayland_surface_restack(view->x11, NULL, XCB_STACK_MODE_ABOVE);
        }
    }
#endif
}

void vela_view_close(struct vela_view *view)
{
    if (view->xdg) {
        wlr_xdg_toplevel_send_close(view->xdg);
        return;
    }
#if WLR_HAS_XWAYLAND
    wlr_xwayland_surface_close(view->x11);
#endif
}

bool vela_view_resizable(const struct vela_view *view)
{
    if (view->xdg) {
        const struct wlr_xdg_toplevel_state *state = &view->xdg->current;
        bool fixed_width = state->max_width > 0 && state->min_width == state->max_width;
        bool fixed_height = state->max_height > 0 && state->min_height == state->max_height;
        return !(fixed_width && fixed_height);
    }
#if WLR_HAS_XWAYLAND
    if (view->x11 && view->x11->size_hints) {
        const xcb_size_hints_t *hints = view->x11->size_hints;
        bool has_min = hints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE;
        bool has_max = hints->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE;
        return !(has_min && has_max && hints->min_width == hints->max_width
            && hints->min_height == hints->max_height);
    }
#endif
    return true;
}

pid_t vela_view_pid(const struct vela_view *view)
{
#if WLR_HAS_XWAYLAND
    if (view->x11) {
        if (view->x11_client_pid > 0) {
            return view->x11_client_pid;
        }
        // When Xwayland exposes X-Resource, never fall back to client-writable
        // _NET_WM_PID.
        if (view->server && view->server->xwayland_xres_opcode != 0) {
            return 0;
        }
        return view->x11->pid;
    }
#endif
    if (view->xdg && view->xdg->resource) {
        pid_t pid = 0;
        wl_client_get_credentials(wl_resource_get_client(view->xdg->resource), &pid, NULL, NULL);
        return pid;
    }
    return 0;
}

// -------------------------------------------------------------- geometry --

struct wlr_box vela_view_frame_box(struct vela_view *view)
{
    struct wlr_box geometry = vela_view_geometry(view);
    // The logical layout owns the fullscreen frame. The X11 surface
    // itself can be a fraction of a unit wider or taller.
    if (view->fullscreen && view->x11 && view->tree->output_box.width > 0) {
        geometry.width = view->tree->output_box.width;
        geometry.height = view->tree->output_box.height;
    }
    return (struct wlr_box) {
        (int)lround(view->tree->node.x) + geometry.x,
        (int)lround(view->tree->node.y) + geometry.y,
        geometry.width,
        geometry.height,
    };
}

bool vela_view_image_fits(const struct vela_view *view)
{
    struct wlr_texture *texture = view->surface_node ? wlr_surface_get_texture(view->surface_node->surface) : NULL;
    if (texture && !vela_texture_shown(texture)) {
        return false;
    }
#if WLR_HAS_XWAYLAND
    if (view->x11 && view->x11->surface) {
        const struct wlr_surface_state *current = &view->x11->surface->current;
        // In fullscreen the two can round differently (vela_view_frame_box).
        return abs(current->width - view->x11->width) <= 1 && abs(current->height - view->x11->height) <= 1;
    }
#endif
    return true;
}

// Resolve a mapped XDG parent by protocol identity, not a retained view
// pointer. This also works before the child has entered server->views.
static struct vela_view *mapped_xdg_parent(struct vela_view *view)
{
    if (!view->xdg || !view->xdg->parent) {
        return NULL;
    }
    struct vela_view *candidate;
    wl_list_for_each (candidate, &view->server->views, link) {
        if (candidate->mapped && candidate->xdg == view->xdg->parent) {
            return candidate;
        }
    }
    return NULL;
}

static struct vela_output *initial_output(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (view->initial_output_name[0]) {
        struct vela_output *saved = vela_output_named(server, view->initial_output_name);
        if (saved && wlr_output_layout_get(server->output_layout, saved->wlr)) {
            return saved;
        }
        view->initial_output_name[0] = '\0';
    }
    struct vela_output *output = NULL;
    struct vela_view *parent = mapped_xdg_parent(view);
    if (!parent) {
        output = vela_output_under_cursor(server);
    } else {
        // Layout changes defer window rescue to an idle callback. A transient
        // can map first, so repair its parent synchronously.
        if (server->output_check) {
            wl_event_source_remove(server->output_check);
            server->output_check = NULL;
            vela_views_check_outputs(server);
        }
        output = vela_view_output(parent);
    }
    if (!view->mapped && output && output->wlr && output->wlr->name) {
        snprintf(view->initial_output_name, sizeof(view->initial_output_name), "%s", output->wlr->name);
    }
    return output;
}

// A fixed frame or a pending resize already occupies the requested
// position. An old buffer could put its center on a neighboring output
// or make the next shortcut save a tile as the floating size.
static struct wlr_box output_frame(struct vela_view *view)
{
    struct wlr_box frame = vela_view_frame_box(view);
    if (!view->size_pending && !view->fullscreen && !view->maximized && vela_snap_is_none(view->snap)) {
        return frame;
    }
    int bar = vela_view_title_bar_height(view);
    if (view->fullscreen && view->x11) {
        frame.width = frame.height = 0; // exact origin, no shadow margins
    } else if (view->xdg && view->xdg->scheduled.width > 0 && view->xdg->scheduled.height > 0) {
        frame.width = view->xdg->scheduled.width;
        frame.height = view->xdg->scheduled.height + bar;
    } else if (view->x11 && view->x11_width > 0 && view->x11_height > 0) {
        frame.width = (int)lround(view->x11_width);
        frame.height = (int)lround(view->x11_height) + bar;
    }
    return frame;
}

struct vela_output *vela_view_output(struct vela_view *view)
{
    struct wlr_box frame = output_frame(view);
    struct vela_output *output = vela_output_at(view->server, frame.x + frame.width / 2.0, frame.y + frame.height / 2.0);
    return output ? output : vela_output_under_cursor(view->server);
}

void vela_view_update_taskbar_output(struct vela_view *view)
{
    if (!view->mapped || !view->ext_handle) {
        return;
    }
    struct vela_output *output = vela_view_output(view);
    if (output != view->taskbar_output) {
        view->taskbar_output = output;
        vela_workspaces_announce(view->server);
    }
}

void vela_view_set_attention(struct vela_view *view, bool on)
{
    if (view->mapped && (!on || !view->activated || view->server->locked) && view->attention != on) {
        view->attention = on;
        vela_workspaces_announce(view->server);
    }
}

// The taskbar showing a window's button, if it still exists.
static struct vela_layer_surface *taskbar_layer(struct vela_server *server, struct wlr_surface *surface)
{
    struct vela_layer_surface *layer;
    wl_list_for_each (layer, &server->layer_surfaces, link) {
        if (layer->wlr->surface == surface) {
            return layer;
        }
    }
    return NULL;
}

struct wlr_box vela_view_minimize_target(struct vela_view *view)
{
    // Its button on the taskbar of its own output: every output has a
    // taskbar, and a window flying to another output's would leave the screen
    // at once.
    struct vela_output *output = vela_view_output(view);
    for (int i = 0; output && i < VELA_TASKBAR_BUTTONS; ++i) {
        struct vela_layer_surface *layer = view->taskbar_buttons[i].surface
            ? taskbar_layer(view->server, view->taskbar_buttons[i].surface)
            : NULL;
        if (layer && layer->mapped && layer->wlr->output == output->wlr) {
            double lx = 0.0;
            double ly = 0.0;
            vela_node_coords(&layer->tree->node, &lx, &ly);
            struct wlr_box box = view->taskbar_buttons[i].box;
            box.x += (int)lround(lx);
            box.y += (int)lround(ly);
            return box;
        }
    }
    // Unknown button: the center of the output's bottom edge.
    struct wlr_box area = output ? vela_output_box(output) : (struct wlr_box) { 0, 0, 1920, 1080 };
    return (struct wlr_box) { area.x + area.width / 2 - 24, area.y + area.height - 48, 48, 48 };
}

struct wlr_fbox vela_view_exact_frame(struct vela_view *view)
{
    struct wlr_box frame = output_frame(view);
    struct wlr_box g = vela_view_geometry(view);
    struct wlr_fbox exact = { view->tree->node.x + g.x, view->tree->node.y + g.y, frame.width, frame.height };
#if WLR_HAS_XWAYLAND
    if (view->x11 && !view->fullscreen) {
        // 402 and 403 native pixels both round to 322 logical units at 125%.
        double d = view->x11_density > 0.0 ? view->x11_density : 1.0;
        exact.width = view->x11_width > 0.0 ? view->x11_width : view->x11->width / d;
        exact.height = view->x11_height > 0.0 ? view->x11_height : view->x11->height / d;
        exact.height += vela_view_title_bar_height(view);
    }
#endif
    return exact;
}

struct wlr_box vela_round_frame(struct wlr_fbox frame)
{
    return (struct wlr_box) { (int)lround(frame.x), (int)lround(frame.y), (int)lround(frame.width),
        (int)lround(frame.height) };
}

struct wlr_fbox vela_view_fit_frame(
    const struct vela_view *view, const struct vela_output *output, struct wlr_fbox frame)
{
    const struct wlr_box *area = &output->usable;
    struct vela_area bounds = view->x11 ? vela_output_usable_area(output)
                                        : (struct vela_area) { area->x, area->y, area->width, area->height };
    frame.width = fmin(frame.width, bounds.width);
    frame.height = fmin(frame.height, bounds.height);
    double width = frame.width;
    double height = frame.height;
    if (view->x11) {
        // X11 rounds the client's origin and size independently. Bound the
        // origin using the rounded buffer below the bar, even when leaving
        // fullscreen. Keep the requested size for moves to another scale.
        double scale = output->wlr->scale;
        double bar = view->decoration ? VELA_DECORATION_HEIGHT : 0;
        // A full-height window has only the pixels below the rounded bar.
        double available = round(bounds.height * scale) - round(bar * scale);
        frame.height = fmin(frame.height, bar + available / scale);
        width = round(width * scale) / scale;
        height = bar + round((frame.height - bar) * scale) / scale;
    }
    frame.x = vela_clampd(frame.x, bounds.x, bounds.x + fmax(0, bounds.width - width));
    frame.y = vela_clampd(frame.y, bounds.y, bounds.y + fmax(0, bounds.height - height));
    return frame;
}

// A free window can straddle outputs or hang over an edge. Keep one usable
// patch of the title on any single output. For client decorations the top
// strip of the visible geometry is our best estimate (exclude shadow margins).
static struct wlr_fbox reachable_frame(struct vela_view *view, struct wlr_fbox frame)
{
    if (wlr_fbox_empty(&frame)) {
        return frame;
    }
    double left = 0;
    double right = frame.width;
    if (view->decoration) {
        // Exclude the icon hit area and the three caption buttons. Very
        // narrow windows may have no title text area, so allow Super+drag.
        double title_start = VELA_DECORATION_ICON_X + VELA_DECORATION_ICON_SIZE + 6;
        double title_end = frame.width - 3 * VELA_DECORATION_BUTTON_WIDTH;
        if (title_end > title_start) {
            left = title_start;
            right = title_end;
        }
    }
    struct wlr_fbox best = frame;
    double distance = INFINITY;
    struct vela_output *output;
    wl_list_for_each(output, &view->server->outputs, link)
    {
        const struct wlr_box area = output->usable;
        if (!output->wlr->enabled || wlr_box_empty(&area)
            || !wlr_output_layout_get(view->server->output_layout, output->wlr)) {
            continue;
        }
        // One title height wide and half as tall, capped on tiny windows
        // and outputs. Repair only the offending axis, without resizing.
        double width = fmin(VELA_DECORATION_HEIGHT, fmin(right - left, area.width));
        double bar = fmin(VELA_DECORATION_HEIGHT, frame.height);
        double height = fmin(VELA_DECORATION_HEIGHT / 2, fmin(bar, area.height));
        double x = vela_clampd(frame.x, area.x + width - right, area.x + (double)area.width - width - left);
        double y = frame.y;
        if (y + bar < area.y + height) {
            y = area.y;
        } else if (y > area.y + (double)area.height - height) {
            y = area.y + fmax(0, area.height - bar);
        }
        if (x == frame.x && y == frame.y) {
            return frame;
        }
        double d = hypot(x - frame.x, y - frame.y);
        if (d < distance) {
            distance = d;
            best.x = x;
            best.y = y;
        }
    }
    return best;
}

void vela_view_ensure_reachable(struct vela_view *view)
{
    if (!view->mapped || wl_list_empty(&view->link) || view->maximized || view->fullscreen
        || !vela_snap_is_none(view->snap) || view->server->grabbed == view) {
        return;
    }
    struct wlr_fbox frame = vela_view_exact_frame(view);
    struct wlr_box geometry = vela_view_geometry(view);
    if (view->animating) {
        frame.x = view->target_x + geometry.x;
        frame.y = view->target_y + geometry.y;
    }
    struct wlr_fbox next = reachable_frame(view, frame);
    if (next.x == frame.x && next.y == frame.y) {
        return;
    }
    struct vela_node *node = &view->tree->node;
    if (view->animating) {
        // Move the current animation frame along with its destination.
        view->target_x = next.x - geometry.x;
        view->target_y = next.y - geometry.y;
    }
    vela_node_set_position(node, node->x + (next.x - frame.x), node->y + (next.y - frame.y));
    vela_view_sync_x11(view);
    vela_view_update_taskbar_output(view);
    // The correction itself can overlap a fullscreen game on another output
    // even if the last pointer motion left that output entirely clear.
    vela_fullscreen_restack(view->server);
}

void vela_view_save_restore(struct vela_view *view)
{
    if (!view->mapped || view->maximized || view->fullscreen || !vela_snap_is_none(view->snap)) {
        return;
    }
    struct vela_output *output = vela_view_output(view);
    view->restore = vela_view_exact_frame(view);
    view->restore_bar = vela_view_title_bar_height(view);
    view->restore_area_width = output ? output->usable.width : 0;
    view->restore_area_height = output ? output->usable.height : 0;
}

// Where the window returns when it stops being maximized or fullscreen. If it
// appeared that way (many apps remember their state), there is no saved
// position: the size the X11 app asked for is used, otherwise two thirds of
// the output, centered.
struct wlr_fbox vela_view_restore_box(struct vela_view *view)
{
    struct wlr_fbox saved = view->restore;
    if (!wlr_fbox_empty(&saved)) {
        if (view->x11) {
            // Wine can drop the title before entering fullscreen and ask for
            // it again before leaving. Restore the same client rectangle,
            // with the new bar above it, even without a ConfigureRequest.
            int delta = (view->decoration ? VELA_DECORATION_HEIGHT : 0) - view->restore_bar;
            saved.y -= delta;
            saved.height += delta;
        }
        // A smaller area can strand just the title bar buttons. Fit only
        // on restore so an unchanged or reverted layout preserves even a
        // window deliberately straddling two outputs.
        struct vela_output *output = vela_view_output(view);
        if (output
            && (view->home_output[0] || output->usable.width < view->restore_area_width
                || output->usable.height < view->restore_area_height
                || !vela_output_at(view->server, saved.x + saved.width / 2.0, saved.y + saved.height / 2.0))) {
            return vela_view_fit_frame(view, output, saved);
        }
        return reachable_frame(view, saved);
    }
    struct vela_output *output = vela_view_output(view);
    if (!output) {
        return saved;
    }
    const struct wlr_box area = output->usable;
    struct wlr_fbox frame = { 0, 0, area.width * 2 / 3, area.height * 2 / 3 };
    // A game opened directly in fullscreen may report its monitor-sized
    // geometry as the "initial" X11 size. Restoring that would recreate the
    // same oversized window instead of making a usable normal window.
    struct wlr_box full = vela_output_box(output);
    // X11 sizes are in pixels of the output the window opened on.
    double density = view->x11 && view->x11_initial_density > 0.0 ? view->x11_initial_density : 1.0;
    double initial_width = view->x11_initial.width / density;
    double initial_height = view->x11_initial.height / density;
    bool initial_fullscreen = view->x11 && lround(initial_width) >= full.width && lround(initial_height) >= full.height;
    if (view->x11 && !initial_fullscreen && initial_width > 0 && initial_height > 0) {
        frame.width = initial_width;
        frame.height = initial_height + (view->decoration ? VELA_DECORATION_HEIGHT : 0);
    }
    // Round only the placement. The client size must survive the round trip
    // through logical units even on the first exit from fullscreen.
    frame.x = area.x + (area.width - lround(frame.width)) / 2;
    frame.y = area.y + (area.height - lround(frame.height)) / 2;
    return vela_view_fit_frame(view, output, frame);
}

static struct vela_placement fixed_placement(struct vela_view *view, struct vela_output *output)
{
    // The adjacent Wayland window could otherwise cover the last
    // native column of a fractional-scale fullscreen game.
    if (view->fullscreen && view->xdg) {
        vela_tree_set_output_box(view->tree, vela_output_box(output));
    }
    if (view->fullscreen && view->x11) {
        // X11 takes the output's exact pixel size (vela_view_sync_x11).
        // No need to spill past an open edge to fit an integer Wayland size.
        struct wlr_box box = vela_output_box(output);
        return (struct vela_placement) { box.x, box.y, box.width, box.height };
    }
    struct vela_area area = view->fullscreen ? vela_output_full_area(output)
        : view->maximized                    ? vela_output_usable_area(output)
                                             : vela_snap_area(output, view->snap);
    return vela_output_place(output, area);
}

void vela_view_keep_in_place(struct vela_view *view)
{
    // Maximized or fullscreen windows can change their shadow margin
    // (geometry.x/y) when redrawing: we keep them aligned.
    if (view->animating || (!view->maximized && !view->fullscreen && vela_snap_is_none(view->snap))) {
        return;
    }
    struct vela_output *output = vela_view_output(view);
    if (!output) {
        return;
    }
    struct vela_placement place = fixed_placement(view, output);
    struct wlr_box geometry = vela_view_geometry(view);
    vela_node_set_position(&view->tree->node, place.x - geometry.x, place.y - geometry.y);
}

// --------------------------------------------------------------- Vela's bar --

static struct vela_decoration_state decoration_state(struct vela_view *view)
{
    struct vela_output *output = vela_view_output(view);
    return (struct vela_decoration_state) {
        .geometry = vela_view_geometry(view),
        .scale = output ? output->wlr->scale : 1.0f,
        .title = vela_view_title(view),
        .app_id = vela_view_app_id(view),
        .active = view->activated,
        .maximized = view->maximized,
        .fullscreen = view->fullscreen,
    };
}

void vela_view_refresh_decoration(struct vela_view *view)
{
    vela_view_update_taskbar_output(view);
    if (view->decoration) {
        struct vela_decoration_state state = decoration_state(view);
        vela_decoration_update(view->decoration, &state);
        if (view->capture) {
            vela_window_capture_mark_dirty(view->capture);
        }
    }
}

void vela_views_refresh_decoration_text(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->decoration) {
            const struct vela_decoration_state state = decoration_state(view);
            vela_decoration_refresh_text(view->decoration, &state);
        }
    }
}

void vela_views_refresh_decoration_icons(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->decoration) {
            const struct vela_decoration_state state = decoration_state(view);
            vela_decoration_refresh_icon(view->decoration, &state);
        }
    }
}

void vela_view_update_decoration(struct vela_view *view)
{
    // X11 windows that leave the bar to the window manager (apps with a bar of
    // their own, like Steam, say no), but not splash screens; Wayland apps
    // that accept a server-side bar (xdg-decoration: Qt and KDE, Chromium if
    // chosen).
    bool wanted = view->xdg_decoration
        && view->xdg_decoration->current.mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
#if WLR_HAS_XWAYLAND
    if (view->x11) {
        wanted = !view->x11->override_redirect && view->x11->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL
            && !wlr_xwayland_surface_has_window_type(view->x11, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH);
    }
#endif
    bool changed = false;
    if (wanted && !view->decoration) {
        struct vela_decoration_state state = decoration_state(view); // still without the bar in the geometry
        view->decoration = vela_decoration_create(view->server, view->tree, &state);
        changed = true;
    } else if (!wanted && view->decoration) {
        vela_decoration_destroy(view->decoration);
        view->decoration = NULL;
        changed = true;
    } else {
        vela_view_refresh_decoration(view);
    }
    if (changed && view->mapped && !view->fullscreen) {
        struct vela_output *output = vela_view_output(view);
        if (view->maximized && output) {
            struct vela_placement place = vela_output_place(output, vela_output_usable_area(output));
            vela_view_configure_size(view, place.width, place.height);
            vela_view_keep_in_place(view);
        } else if (!vela_snap_is_none(view->snap) && output) {
            vela_view_apply_snap(view, output);
        } else {
            // A late server-side bar appears above the existing surface.
            vela_view_ensure_reachable(view);
        }
    }
}

// Vela's bar, unless the app explicitly asks to draw its own (§9.1): Chromium
// and Firefox with tabs in place of the title would draw theirs anyway, and
// the buttons would be doubled. Those that ask for nothing, or for ours, get
// Vela's.
static enum wlr_xdg_toplevel_decoration_v1_mode decoration_mode(const struct wlr_xdg_toplevel_decoration_v1 *decoration)
{
    return decoration->requested_mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
        ? WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
        : WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}

static void handle_decoration_mode(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, decoration_mode);
    if (view->xdg->base->initialized) {
        wlr_xdg_toplevel_decoration_v1_set_mode(view->xdg_decoration, decoration_mode(view->xdg_decoration));
    }
}

static void handle_decoration_destroy(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, decoration_destroy);
    vela_unlisten(&view->decoration_mode);
    vela_unlisten(&view->decoration_destroy);
    view->xdg_decoration = NULL;
    vela_view_update_decoration(view);
}

static void set_xdg_decoration(struct vela_view *view, struct wlr_xdg_toplevel_decoration_v1 *decoration)
{
    view->xdg_decoration = decoration;
    vela_unlisten(&view->decoration_mode);
    vela_unlisten(&view->decoration_destroy);
    vela_listen(&decoration->events.request_mode, &view->decoration_mode, handle_decoration_mode);
    vela_listen(&decoration->events.destroy, &view->decoration_destroy, handle_decoration_destroy);
    if (view->xdg->base->initialized) {
        wlr_xdg_toplevel_decoration_v1_set_mode(decoration, decoration_mode(decoration));
    }
}

static void handle_new_decoration(struct wl_listener *listener, void *data)
{
    struct wlr_xdg_toplevel_decoration_v1 *decoration = data;
    struct vela_view *view = decoration->toplevel->base->data;
    if (view) {
        set_xdg_decoration(view, decoration);
    }
}

// ---------------------------------------------------------------- taskbar --

static void update_ext_handle(struct vela_view *view)
{
    if (!view->ext_handle) {
        return;
    }
    const struct wlr_ext_foreign_toplevel_handle_v1_state state = {
        .title = vela_view_title(view),
        .app_id = vela_view_app_id(view),
    };
    wlr_ext_foreign_toplevel_handle_v1_update_state(view->ext_handle, &state);
}

// Dialogs declare the window they depend on, so the taskbar knows not to show
// them as separate apps.
static void update_handle_parent(struct vela_view *view)
{
    if (!view->handle) {
        return;
    }
    struct vela_view *owner = view_parent(view);
    wlr_foreign_toplevel_handle_v1_set_parent(view->handle, owner ? owner->handle : NULL);
}

void vela_view_title_changed(struct vela_view *view)
{
    vela_view_sync_metadata(view);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_title(view->handle, vela_view_title(view));
    }
    update_ext_handle(view);
    vela_capture_watch_refresh(view->server->capture_watch); // a shared window's title
}

void vela_view_app_id_changed(struct vela_view *view)
{
    vela_view_sync_metadata(view);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_app_id(view->handle, vela_view_app_id(view));
    }
    update_ext_handle(view);
    vela_capture_watch_refresh(view->server->capture_watch);
}

// Keep a transient above its fullscreen ancestor, but do not globally
// elevate unrelated windows above fullscreen content.
bool vela_view_is_transient_of(struct vela_view *view, struct vela_view *ancestor)
{
    struct vela_view *parent = view_parent(view);
    for (int depth = 0; parent && depth < 64; ++depth) {
        if (parent == ancestor) {
            return true;
        }
        parent = view_parent(parent);
    }
    return false;
}

bool vela_view_covers_panels(const struct vela_view *view)
{
    return view->tree->node.parent == view->server->layers.fullscreen;
}

bool vela_view_dialog_reaches(struct vela_view *view, struct vela_view *ancestor)
{
    enum { MAX_DEPTH = 64 };
    struct vela_output *output = vela_view_output(ancestor);
    if (!output) {
        return true;
    }
    struct wlr_box area = vela_output_box(output);
    // From `view` up: what of the chain is on screen.
    struct wlr_box frames[MAX_DEPTH];
    int count = 0;
    struct vela_view *each = view;
    for (int depth = 0; each && each != ancestor && depth < MAX_DEPTH; ++depth) {
        if (each == view || (each->mapped && !each->minimized && vela_view_on_current_workspace(each))) {
            frames[count++] = vela_view_frame_box(each);
        }
        each = view_parent(each);
    }
    bool reaches[MAX_DEPTH];
    for (int i = count - 1; i >= 0; --i) {
        struct wlr_box overlap;
        reaches[i] = wlr_box_intersection(&overlap, &area, &frames[i]);
        for (int above = i + 1; above < count && !reaches[i]; ++above) {
            reaches[i] = reaches[above] && wlr_box_intersection(&overlap, &frames[above], &frames[i]);
        }
    }
    return count > 0 && reaches[0];
}

// On another output than the fullscreen window a dialog is a window like the
// others there: above the panels it would hide Start and the taskbar of an
// output nothing is fullscreen on.
static bool transient_has_visible_fullscreen_ancestor(struct vela_view *view)
{
    struct vela_view *parent = view_parent(view);
    for (int depth = 0; parent && depth < 64; ++depth) {
        if (parent->mapped && parent->fullscreen && vela_view_covers_panels(parent)
            && vela_view_dialog_reaches(view, parent)) {
            return true;
        }
        parent = view_parent(parent);
    }
    return false;
}

// The layer a dialog belongs in now, or the one it is in if that is not
// decided here.
static struct vela_tree *transient_layer(struct vela_view *view)
{
    // Outgoing views are owned by the workspace slide until finish_switch.
    if (!view->mapped || view->fullscreen
        || view->tree->node.parent == view->server->layers.windows_out) {
        return view->tree->node.parent;
    }
    // A formerly fullscreen child must return to the normal window layer
    // when its parent is destroyed or its XDG parent relationship is cleared.
    if (!view_parent(view) && !vela_view_covers_panels(view)) {
        return view->tree->node.parent;
    }
    return transient_has_visible_fullscreen_ancestor(view) ? view->server->layers.fullscreen
                                                           : view->server->layers.windows;
}

static void update_transient_layer(struct vela_view *view)
{
    struct vela_tree *target = transient_layer(view);
    if (view->tree->node.parent != target) {
        vela_node_reparent(&view->tree->node, target);
    }
}

bool vela_views_transients_misplaced(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->tree->node.parent != transient_layer(view)) {
            return true;
        }
    }
    return false;
}

static bool node_is_below(const struct vela_node *node, const struct vela_node *other)
{
    for (const struct wl_list *at = node->link.next; at != &node->parent->children; at = at->next) {
        if (at == &other->link) {
            return true;
        }
    }
    return false;
}

void vela_views_keep_transients_above(struct vela_server *server)
{
    // One that moves can leave its own dialogs below it, for the next pass.
    bool moved = true;
    for (int pass = 0; moved && pass < 32; ++pass) {
        moved = false;
        struct vela_view *view;
        wl_list_for_each(view, &server->views, link)
        {
            struct vela_tree *layer = view->tree->node.parent;
            if (!view->mapped || !layer || vela_view_stays_below(view)) {
                continue;
            }
            struct vela_view *parent = view_parent(view);
            for (int depth = 0; parent && depth < 64 && (!parent->mapped || parent->tree->node.parent != layer);
                 ++depth) {
                parent = view_parent(parent);
            }
            // A fullscreen window in the background goes below the others of its
            // output (focus.c), also the one it was opened from. And X11 windows
            // can name each other: neither goes first.
            if (parent && (!view->fullscreen || parent->fullscreen) && parent != view && parent->mapped
                && parent->tree->node.parent == layer && node_is_below(&view->tree->node, &parent->tree->node)
                && !vela_view_is_transient_of(parent, view)) {
                vela_node_place_above(&view->tree->node, &parent->tree->node);
                moved = true;
            }
        }
    }
}

void vela_views_sync_transient_layers(struct vela_server *server)
{
    // Each lands on top of its new layer: the last used last.
    struct vela_view *view;
    wl_list_for_each_reverse(view, &server->views, link)
    {
        update_transient_layer(view);
    }
    vela_views_keep_transients_above(server);
}

// Focusing a fullscreen parent must not raise it over an existing dialog.
// Keep each mapped child in `layer` above the immediate parent, recursively,
// including when a modal dialog has its own transient descendants. One in between
// can be in another layer.
static void raise_transient_descendants(struct vela_view *parent, const struct vela_tree *layer, unsigned depth)
{
    if (depth >= 32) {
        return;
    }
    struct vela_view *child;
    wl_list_for_each_reverse (child, &parent->server->views, link) {
        if (child == parent || view_parent(child) != parent) {
            continue;
        }
        if (child->mapped && child->tree->node.parent == layer) {
            vela_node_raise_to_top(&child->tree->node);
        }
        raise_transient_descendants(child, layer, depth + 1);
    }
}

void vela_views_raise_transients(struct vela_view *view)
{
    raise_transient_descendants(view, view->tree->node.parent, 0);
}

void vela_view_parent_changed(struct vela_view *view)
{
    update_handle_parent(view);
    // Descendants of this view can also need to leave/enter fullscreen layer.
    vela_views_sync_transient_layers(view->server);
}

static void handle_taskbar_activate(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, handle_activate);
    vela_focus_view(view->server, view);
}

static void handle_taskbar_close(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, handle_close);
    vela_view_close(view);
}

static void handle_taskbar_maximize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, handle_maximize);
    struct wlr_foreign_toplevel_handle_v1_maximized_event *event = data;
    vela_view_set_maximized(view, event->maximized, true);
}

static void handle_taskbar_minimize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, handle_minimize);
    struct wlr_foreign_toplevel_handle_v1_minimized_event *event = data;
    vela_view_set_minimized(view, event->minimized);
}

static void handle_taskbar_fullscreen(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, handle_fullscreen);
    struct wlr_foreign_toplevel_handle_v1_fullscreen_event *event = data;
    vela_view_set_fullscreen(view, event->fullscreen);
}

static void handle_taskbar_rectangle(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, handle_rectangle);
    struct wlr_foreign_toplevel_handle_v1_set_rectangle_event *event = data;
    // A taskbar tells us where this window's button is, in its surface
    // coordinates; each taskbar (one per output) its own. An empty one: no
    // button there.
    int slot = -1;
    for (int i = 0; i < VELA_TASKBAR_BUTTONS; ++i) {
        struct wlr_surface *surface = view->taskbar_buttons[i].surface;
        if (surface == event->surface) {
            slot = i;
            break;
        }
        // A free slot, or one of a taskbar that is gone.
        if (slot < 0 && (!surface || !taskbar_layer(view->server, surface))) {
            slot = i;
        }
    }
    if (slot < 0) {
        return;
    }
    bool shown = event->width > 0 && event->height > 0;
    view->taskbar_buttons[slot].surface = shown ? event->surface : NULL;
    view->taskbar_buttons[slot].box = (struct wlr_box) { event->x, event->y, event->width, event->height };
}

static void create_taskbar_handle(struct vela_view *view)
{
#if WLR_HAS_XWAYLAND
    if (view->x11 && view->x11->skip_taskbar) {
        return; // _NET_WM_STATE_SKIP_TASKBAR (Wine's fullscreen backdrop)
    }
#endif
    struct wlr_foreign_toplevel_handle_v1 *handle
        = VELA_MUST(wlr_foreign_toplevel_handle_v1_create(view->server->foreign_toplevels));
    view->handle = handle;
    handle->data = view;
    wlr_foreign_toplevel_handle_v1_set_title(handle, vela_view_title(view));
    wlr_foreign_toplevel_handle_v1_set_app_id(handle, vela_view_app_id(view));
    wlr_foreign_toplevel_handle_v1_set_maximized(handle, view->maximized);
    wlr_foreign_toplevel_handle_v1_set_fullscreen(handle, view->fullscreen);
    wlr_foreign_toplevel_handle_v1_set_minimized(handle, view->minimized);
    wlr_foreign_toplevel_handle_v1_set_activated(handle, view->activated);
    update_handle_parent(view);
    vela_listen(&handle->events.request_activate, &view->handle_activate, handle_taskbar_activate);
    vela_listen(&handle->events.request_close, &view->handle_close, handle_taskbar_close);
    vela_listen(&handle->events.request_maximize, &view->handle_maximize, handle_taskbar_maximize);
    vela_listen(&handle->events.request_minimize, &view->handle_minimize, handle_taskbar_minimize);
    vela_listen(&handle->events.request_fullscreen, &view->handle_fullscreen, handle_taskbar_fullscreen);
    vela_listen(&handle->events.set_rectangle, &view->handle_rectangle, handle_taskbar_rectangle);
}

static void destroy_taskbar_handle(struct vela_view *view)
{
    if (!view->handle) {
        return;
    }
    // wlroots checks that nobody listens to the handle any more when
    // destroying it.
    vela_unlisten(&view->handle_activate);
    vela_unlisten(&view->handle_close);
    vela_unlisten(&view->handle_maximize);
    vela_unlisten(&view->handle_minimize);
    vela_unlisten(&view->handle_fullscreen);
    vela_unlisten(&view->handle_rectangle);
    wlr_foreign_toplevel_handle_v1_destroy(view->handle);
    view->handle = NULL;
    memset(view->taskbar_buttons, 0, sizeof(view->taskbar_buttons));
}

static void create_handles(struct vela_view *view)
{
    const struct wlr_ext_foreign_toplevel_handle_v1_state state = {
        .title = vela_view_title(view),
        .app_id = vela_view_app_id(view),
    };
    // Not OOM-only: wlroots reads its identifier from /dev/urandom, which
    // can fail with descriptors exhausted. The window then has no
    // ext-foreign-toplevel handle, which every user of ext_handle allows.
    view->ext_handle = wlr_ext_foreign_toplevel_handle_v1_create(view->server->ext_toplevels, &state);
    if (view->ext_handle) {
        view->ext_handle->data = view;
    } else {
        wlr_log(WLR_ERROR, "No ext-foreign-toplevel handle for \"%s\"", state.app_id ? state.app_id : "");
    }
    // Every desktop's windows: the shell filters them (docs/taskbar.md §4.2).
    create_taskbar_handle(view);
}

static void destroy_handles(struct vela_view *view)
{
    if (view->ext_handle) {
        wlr_ext_foreign_toplevel_handle_v1_destroy(view->ext_handle);
        view->ext_handle = NULL;
    }
    destroy_taskbar_handle(view);
}

void vela_view_show_in_taskbar(struct vela_view *view, bool on)
{
    if (on && !view->handle && view->mapped) {
        create_taskbar_handle(view);
    } else if (!on && view->handle) {
        destroy_taskbar_handle(view);
    }
}

void vela_view_set_activated(struct vela_view *view, bool on)
{
    view->activated = on;
    if (on) {
        vela_view_set_attention(view, false);
    }
    send_activated(view, on);
    vela_view_refresh_decoration(view);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_activated(view->handle, on);
    }
}

// ------------------------------------------------------------- animation --

static void apply_open_frame(struct vela_view *view, double progress)
{
    // Maximized and fullscreen windows only fade in, and so does every window
    // without animation effects.
    int rise = (view->maximized || view->fullscreen || !vela_motion_effects()) ? 0 : VELA_WINDOW_OPEN_RISE;
    double y = view->target_y + (1.0 - progress) * rise;
    vela_node_set_position(&view->tree->node, view->target_x, y);
    // Opacity reaches 1 a little before the motion ends: the window is
    // readable at once, the final motion is just "settling".
    float opacity = (float)fmin(1.0, progress * 1.4);
    vela_node_set_opacity(&view->tree->node, opacity);
    if (vela_motion_logger) {
        wlr_log(WLR_INFO, "animation: open #%u geometry %.3f %.3f 1 1 opacity %.3f", view->open_tween.serial,
            view->target_x, y, opacity);
    }
}

static void start_open_animation(struct vela_view *view)
{
    vela_tween_start(&view->open_tween, "open", vela_motion_ms(VELA_WINDOW_OPEN_MS), &vela_decelerate);
    view->animating = true;
    view->open_frames = 0;
    apply_open_frame(view, 0.0);
    vela_server_schedule_frames(view->server);
}

void vela_view_finish_open_animation(struct vela_view *view)
{
    if (!view->animating) {
        return;
    }
    view->animating = false;
    apply_open_frame(view, 1.0);
    if (view->mapped) {
        vela_view_keep_in_place(view);
    }
}

bool vela_views_tick(struct vela_server *server, double now_ms, double wall_ms)
{
    bool running = false;
    struct vela_view *view, *next;
    wl_list_for_each_safe (view, next, &server->views, link) {
        if (view->decoration) {
            running |= vela_decoration_tick(view->decoration, now_ms, wall_ms);
        }
        if (!view->animating) {
            continue;
        }
        apply_open_frame(view, vela_tween_progress(&view->open_tween, now_ms));
        ++view->open_frames;
        if (vela_tween_retired(&view->open_tween, wall_ms)) {
            wlr_log(WLR_DEBUG, "Open animation: %d frames", view->open_frames);
            vela_view_finish_open_animation(view);
        } else {
            running = true;
        }
    }
    return running;
}

// Apps with their own shadow margins (GTK) keep their own corners too.
static bool has_own_shadow(const struct vela_view *view)
{
    if (!view->xdg || !view->xdg->base->surface) {
        return false;
    }
    struct wlr_box g = view->xdg->base->geometry;
    int width = view->xdg->base->surface->current.width;
    int height = view->xdg->base->surface->current.height;
    return g.x > 0 || g.y > 0 || (g.width > 0 && g.width < width) || (g.height > 0 && g.height < height);
}

void vela_view_update_shape(struct vela_view *view)
{
    struct vela_shape shape = { 0 };
    if (view->mapped && !view->minimized && !view->maximized && !view->fullscreen && vela_snap_is_none(view->snap)
        && !has_own_shadow(view)) {
        struct wlr_box g = vela_view_geometry(view);
        if (g.width > 0 && g.height > 0) {
            shape.enabled = true;
            shape.x = g.x;
            shape.y = g.y;
            shape.width = g.width;
            shape.height = g.height;
            shape.radius = CORNER_RADIUS;
            shape.shadow = true;
            shape.active = view->activated;
        }
    }
    vela_tree_set_shape(view->tree, &shape);
}

// ----------------------------------------------------- maximize/fullscreen --

static void apply_maximized_on(struct vela_view *view, struct vela_output *target_output)
{
    struct vela_output *output =
        target_output ? target_output : (view->mapped ? vela_view_output(view) : initial_output(view));
    if (!vela_view_configurable(view)) {
        return;
    }
    if (!output) {
        // Still answer the protocol request with a configure when no outputs
        // are connected so clients do not stall waiting for initial configure.
        vela_view_send_maximized(view, true);
        if (view->handle) {
            wlr_foreign_toplevel_handle_v1_set_maximized(view->handle, true);
        }
        return;
    }
    vela_view_send_maximized(view, true);
    struct vela_placement place = vela_output_place(output, vela_output_usable_area(output));
    // Set the scene position directly on `output` first (before
    // vela_view_configure_size sends an X11 ConfigureWindow request), so
    // pre-map maximize on a secondary output does not mix with output (0,0).
    struct wlr_box geometry = vela_view_geometry(view);
    vela_node_set_position(&view->tree->node, place.x - geometry.x, place.y - geometry.y);
    vela_view_configure_size(view, place.width, place.height);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_maximized(view->handle, true);
    }
}

static void apply_maximized(struct vela_view *view)
{
    apply_maximized_on(view, NULL);
}

void vela_view_restore_frame(struct vela_view *view, struct wlr_fbox frame)
{
    if (view->mapped && frame.width > 0) {
        struct wlr_box geometry = vela_view_geometry(view);
        vela_node_set_position(&view->tree->node, frame.x - geometry.x, frame.y - geometry.y);
    }
    // For X11, configure after positioning: size-only then move-only
    // configurations can leave the X11 window offset from Vela's scene.
    vela_view_configure_size(view, frame.width, frame.height);
}

void vela_view_morph(struct vela_view *view, struct wlr_box to, bool corners)
{
    if (!vela_view_resizable(view)) {
        // It only moves there: stretched, it would jump back at the end.
        const struct wlr_box frame = vela_view_frame_box(view);
        to.width = frame.width;
        to.height = frame.height;
    }
    if (view->mapped && !view->minimized && view->tree->node.enabled && vela_view_on_current_workspace(view)) {
        vela_snapshot_morph(view->server, view, to, corners && !has_own_shadow(view) ? CORNER_RADIUS : 0.0);
    }
}

void vela_view_set_maximized_on(struct vela_view *view, bool on, struct vela_output *target_output, bool animate)
{
    if (!vela_view_configurable(view)) {
        return;
    }
    if (on == view->maximized || view->fullscreen) {
        // The protocol wants an answer to the request anyway.
        if (view->xdg) {
            wlr_xdg_surface_schedule_configure(view->xdg->base);
        }
        return;
    }
    vela_view_finish_open_animation(view);
    if (!animate) {
        vela_snapshot_cancel(view->server, view); // on its way to a frame it no longer takes
    }

    if (on) {
        struct vela_output *output =
            target_output ? target_output : (view->mapped ? vela_view_output(view) : initial_output(view));
        if (animate && output) {
            struct vela_placement place = vela_output_place(output, vela_output_usable_area(output));
            vela_view_morph(
                view, (struct wlr_box) { (int)lround(place.x), (int)lround(place.y), place.width, place.height }, false);
        }
        vela_view_leave_snap_group(view);
        vela_view_save_restore(view);
        if (!vela_snap_is_none(view->snap)) {
            view->snap = vela_snap_none;
            vela_view_send_tiled(view, WLR_EDGE_NONE);
        }
        view->maximized = true;
        apply_maximized_on(view, output);
        vela_view_refresh_decoration(view); // the button becomes "restore"
        return;
    }

    // Resolve the output while the requested fixed size still applies.
    // An older buffer may span a neighboring output during rollback.
    struct wlr_fbox back = vela_view_restore_box(view);
    if (animate) {
        vela_view_morph(view, vela_round_frame(back), true);
    }
    view->maximized = false;
    vela_view_send_maximized(view, false);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_maximized(view->handle, false);
    }
    vela_view_restore_frame(view, back);
    vela_view_refresh_decoration(view);
}

void vela_view_set_maximized(struct vela_view *view, bool on, bool animate)
{
    vela_view_set_maximized_on(view, on, NULL, animate);
}

void vela_view_set_fullscreen(struct vela_view *view, bool on)
{
    if (!vela_view_configurable(view)) {
        return;
    }
    // Actual fullscreen state changes override an outstanding Wine restore
    // hint. Redundant requests must not: Wine can echo fullscreen-off after
    // Vela reconciled a popup -> decorated style change.
    if (on != view->fullscreen) {
        view->x11_wine_restore_fullscreen = false;
        view->x11_wine_exit_ns = 0;
        if (on) {
            view->x11_wine_title_ns = 0;
        }
    }
    if (on == view->fullscreen) {
        if (view->xdg) {
            wlr_xdg_surface_schedule_configure(view->xdg->base);
        }
        return;
    }
    vela_view_finish_open_animation(view);
    vela_snapshot_cancel(view->server, view); // its old image would stay in the layer it leaves
    struct vela_output *output = view->mapped ? vela_view_output(view) : initial_output(view);

    if (on) {
        vela_view_save_restore(view);
        view->fullscreen = true;
        send_fullscreen(view, true);
        if (view->handle) {
            wlr_foreign_toplevel_handle_v1_set_fullscreen(view->handle, true);
        }
        // Above taskbar and panels. Position the scene before configuring
        // the X11 window so it gets the final fullscreen origin (not the
        // old centered windowed origin) in the same ConfigureWindow request.
        // Keep an outgoing window in the input-transparent layer until
        // the desktop switch has finished, even on a late client request.
        if (view->tree->node.parent != view->server->layers.windows_out) {
            vela_node_reparent(&view->tree->node, view->server->layers.fullscreen);
        }
        vela_view_keep_below(view); // Wine's backdrop must not cover the game
        if (output) {
            struct vela_placement place = fixed_placement(view, output);
            struct wlr_box geometry = vela_view_geometry(view);
            vela_node_set_position(&view->tree->node, place.x - geometry.x, place.y - geometry.y);
            vela_view_configure_size(view, place.width, place.height);
        }
        vela_view_refresh_decoration(view); // fullscreen hides the bar
        if (view->mapped) {
            vela_views_sync_transient_layers(view->server);
            vela_views_raise_transients(view);
            vela_fullscreen_restack(view->server);
        }
        return;
    }

    struct wlr_fbox back = vela_view_restore_box(view);
    view->fullscreen = false;
    vela_tree_set_output_box(view->tree, (struct wlr_box) { 0 });
    send_fullscreen(view, false);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_fullscreen(view->handle, false);
    }
    if (view->tree->node.parent != view->server->layers.windows_out) {
        vela_node_reparent(&view->tree->node, view->server->layers.windows);
    }
    vela_view_keep_below(view);
    if (view->maximized) {
        apply_maximized(view);
    } else if (!vela_snap_is_none(view->snap)) {
        vela_view_apply_snap(view, output);
    } else {
        vela_view_restore_frame(view, back);
    }
    vela_view_refresh_decoration(view);
    if (view->mapped) {
        vela_views_sync_transient_layers(view->server);
        vela_views_raise_transients(view);
        vela_fullscreen_restack(view->server);
    }
}

// ------------------------------------------------------------ minimize --

void vela_view_finish_restore(struct vela_view *view)
{
    if (view->mapped && !view->minimized && vela_view_on_current_workspace(view)) {
        vela_node_set_enabled(&view->tree->node, true);
    }
}

// Like Windows: the window disappears, goes to the end of the Alt+Tab order
// and the keyboard moves to the next window. It's restored from the taskbar or
// with Alt+Tab.
void vela_view_set_minimized(struct vela_view *view, bool on)
{
    struct vela_server *server = view->server;
    if (!view->mapped || on == view->minimized) {
        return;
    }
    view->minimized = on;
    // Before any focus work below: the WM_STATE ack must reach an X11
    // client before the take-focus that comes with (re)activation.
    send_minimized(view, on);
    if (view->handle) {
        wlr_foreign_toplevel_handle_v1_set_minimized(view->handle, on);
    }
    if (!on) {
        view->restored_fullscreen_ns = view->fullscreen ? vela_now_ns() : 0;
        vela_view_ensure_reachable(view);
        // The real window shows again at the end of the flight
        // (finish_restore); meanwhile it already gets the keyboard.
        vela_focus_view(server, view);
        if (!vela_snapshot_animate(server, view, VELA_SNAPSHOT_RESTORE)) {
            vela_view_finish_restore(view);
        }
        return;
    }
    vela_view_finish_open_animation(view);
    bool was_focused = vela_views_focused(server) == view;
    vela_node_set_enabled(&view->tree->node, false);
    vela_interact_hide_view(view);
    vela_snapshot_animate(server, view, VELA_SNAPSHOT_MINIMIZE);
    wl_list_remove(&view->link);
    wl_list_insert(server->views.prev, &view->link);
    if (was_focused) {
        vela_view_set_activated(view, false);
        vela_focus_refocus(server);
    }
    // A minimized, nonfocused fullscreen view may have been visually above
    // the next fullscreen view. Promote the next eligible view immediately.
    vela_fullscreen_restack(server);
}

static struct wlr_box prepare_output_move(struct vela_view *view)
{
    vela_view_finish_open_animation(view);
    // Cancel Move/Size before rescue or return home. Otherwise a later
    // Escape or desktop switch could restore the old layout coordinates.
    // A resize configure may still be awaiting the client's response.
    struct vela_interaction *interaction = view->server->interaction;
    if (interaction->keyboard.view == view) {
        struct wlr_box frame = vela_round_frame(interaction->keyboard.frame);
        vela_interact_cancel_keyboard(view->server);
        return frame;
    }
    vela_interact_cancel_drag(view);
    bool fixed = view->fullscreen || view->maximized || !vela_snap_is_none(view->snap);
    if (fixed) {
        return !wlr_fbox_empty(&view->restore) ? vela_round_frame(view->restore) : vela_view_frame_box(view);
    }
    return output_frame(view);
}

// Keep the normal frame's position even while another geometry is in use,
// so Restore stays reachable.
static void move_to_output(struct vela_view *view, struct vela_output *output, struct wlr_box normal)
{
    struct wlr_box geometry = vela_view_geometry(view);
    if (view->fullscreen || view->maximized || !vela_snap_is_none(view->snap)) {
        if (!wlr_fbox_empty(&view->restore) && !wlr_box_empty(&normal)) {
            view->restore.x = normal.x;
            view->restore.y = normal.y;
        }
        // The old frame can be larger than the destination. Its center
        // cannot identify the output until the client has resized.
        struct vela_placement place = fixed_placement(view, output);
        vela_node_set_position(&view->tree->node, place.x - geometry.x, place.y - geometry.y);
        vela_view_configure_size(view, place.width, place.height);
        return;
    }
    struct wlr_box frame = vela_output_fit(output, normal);
    vela_node_set_position(&view->tree->node, frame.x - geometry.x, frame.y - geometry.y);
    if (frame.width != normal.width || frame.height != normal.height) {
        vela_view_configure_size(view, frame.width, frame.height);
    } else {
        vela_view_sync_x11(view);
    }
}

// ----------------------------------------------------------- life cycle --

// Every listener of a view: they all start disconnected, so all of them
// can be disconnected at the end.
enum { VIEW_LISTENERS = 33 };

static void listeners(struct vela_view *view, struct wl_listener *out[VIEW_LISTENERS])
{
    struct wl_listener *all[VIEW_LISTENERS] = {
        &view->map,
        &view->unmap,
        &view->commit,
        &view->client_commit,
        &view->destroy,
        &view->request_move,
        &view->request_resize,
        &view->request_maximize,
        &view->request_fullscreen,
        &view->request_minimize,
        &view->request_window_menu,
        &view->set_title,
        &view->set_app_id,
        &view->set_parent,
        &view->new_popup,
        &view->decoration_mode,
        &view->decoration_destroy,
        &view->associate,
        &view->dissociate,
        &view->request_configure,
        &view->map_request,
        &view->request_activate,
        &view->set_hints,
        &view->set_decorations,
        &view->set_override_redirect,
        &view->request_below,
        &view->request_skip_taskbar,
        &view->handle_activate,
        &view->handle_close,
        &view->handle_maximize,
        &view->handle_minimize,
        &view->handle_fullscreen,
        &view->handle_rectangle,
    };
    memcpy(out, all, sizeof(all));
}

bool vela_view_stays_below(const struct vela_view *view)
{
#if WLR_HAS_XWAYLAND
    return view->x11 && view->x11->below;
#else
    return false;
#endif
}

void vela_view_keep_below(struct vela_view *view)
{
    struct vela_tree *parent = view->tree->node.parent;
    if (!vela_view_stays_below(view) || !parent) {
        return;
    }
    struct vela_node *bottom = wl_container_of(parent->children.next, bottom, link);
    if (bottom != &view->tree->node) {
        vela_node_place_below(&view->tree->node, bottom);
    }
}

void vela_view_init(struct vela_view *view, struct vela_server *server)
{
    view->owner.kind = VELA_OWNER_VIEW;
    view->server = server;
    view->open_tween = (struct vela_tween) { -1.0, 1.0, NULL };
    wl_list_init(&view->link);
    view->tree = vela_tree_create(server->layers.windows);
    view->tree->node.data = &view->owner;
    // All listeners start disconnected: they can always be removed.
    struct wl_listener *all[VIEW_LISTENERS];
    listeners(view, all);
    for (int i = 0; i < VIEW_LISTENERS; ++i) {
        wl_list_init(&all[i]->link);
    }
}

// The window no longer exists for the user: out of the list and of whoever
// remembered it (desktops, snap group, animations, drags).
static void forget(struct vela_view *view)
{
    struct vela_server *server = view->server;
    bool was_focused = vela_views_focused(server) == view;
    vela_workspaces_forget(server, view);
    vela_view_leave_snap_group(view);
    wl_list_remove(&view->link);
    wl_list_init(&view->link);
    vela_snapshot_cancel(server, view);
    vela_focus_forget_view(server, view, was_focused);
}

void vela_view_mapped(struct vela_view *view, uint64_t background_workspace)
{
    struct vela_server *server = view->server;
    vela_view_sync_metadata(view);
    view->mapped = true;
    view->prompt_program = view_runs_prompt_program(view);
    if (view->xdg) {
        vela_view_update_decoration(view); // the bar is part of the frame to place
    }
    // Initial configure and map must agree on the selected output.
    struct vela_output *output = initial_output(view);
    view->initial_output_name[0] = '\0';
    struct wlr_box geometry = vela_view_geometry(view);
    if (output && (view->fullscreen || view->maximized)) {
        struct vela_placement place = fixed_placement(view, output);
        view->target_x = place.x - geometry.x;
        view->target_y = place.y - geometry.y;
        if (geometry.width != place.width || geometry.height != place.height) {
            vela_view_configure_size(view, place.width, place.height);
        }
    } else if (output) {
        // New windows in the center of the usable area, like Windows; never
        // larger than it (some apps remember the size they had on another
        // output or in another session).
        const struct wlr_box area = output->usable;
        struct wlr_box frame = vela_output_fit(output, (struct wlr_box) { 0, 0, geometry.width, geometry.height });
        if (frame.width < geometry.width || frame.height < geometry.height) {
            vela_view_configure_size(view, frame.width, frame.height);
        }
        view->target_x = area.x + (area.width - frame.width) / 2 - geometry.x;
        view->target_y = area.y + (area.height - frame.height) / 2 - geometry.y;
    }
    // Focus/restack must test the real output, not the default (0, 0)
    // position before the opening animation starts.
    vela_node_set_position(&view->tree->node, view->target_x, view->target_y);
    vela_workspaces_view_mapped(server, view);
    struct wl_list *after = &server->views;
    if (background_workspace) {
        view->activated = false;
        struct vela_workspaces *ws = server->workspaces;
        for (int i = 0; i < ws->count; ++i) {
            if (ws->desktops[i].id == background_workspace) {
                view->workspace = i;
                break;
            }
        }
        // A panel or the lock screen may have the keyboard. Leave the
        // desktop's last active window first for the eventual refocus.
        after = server->views.prev;
        struct vela_view *other;
        wl_list_for_each(other, &server->views, link)
        {
            if (!other->minimized && (other->workspace == view->workspace || other->sticky)
                && !vela_view_stays_below(other)) {
                after = &other->link;
                if (other->tree->node.parent == view->tree->node.parent) {
                    vela_node_place_below(&view->tree->node, &other->tree->node);
                }
                break;
            }
        }
    }
    wl_list_insert(after, &view->link);
    struct vela_view *parent = view_parent(view);
    if (parent && parent->mapped) {
        view->workspace = parent->workspace;
        view->sticky = view->sticky || parent->sticky;
    }
    // Mapping a transient on another desktop must not expose its scene node
    // until its workspace is actually selected, including XWayland backdrops.
    vela_node_set_enabled(&view->tree->node, vela_view_on_current_workspace(view));
    // An already-mapped child may need to rejoin the fullscreen layer when
    // its parent maps again after a temporary unmap.
    vela_views_sync_transient_layers(server);
    create_handles(view);
    view->taskbar_output = vela_view_output(view);
    if (vela_view_stays_below(view)) {
        vela_view_keep_below(view); // no keyboard either: it is a backdrop
    } else if (!background_workspace) {
        vela_focus_new_view(server, view);
    }
    start_open_animation(view);
    // A capturing client's window names it (docs/screen-sharing.md §4.1).
    vela_capture_watch_refresh(server->capture_watch);
    // The scene node now has its final output coordinates. Decorations were
    // created before placement, and must be rerasterized at the actual scale.
    if (view->xdg) {
        vela_view_refresh_decoration(view);
    }
    vela_workspaces_announce(server);
}

/** Tear down an unmapped view and revoke any retained window-capture source. */
void vela_view_unmapped(struct vela_view *view)
{
    // Close: the scene still has the last buffers (even if it has already
    // disabled the tree), we photograph them and fade them out. If the window
    // was hidden with a null buffer, the snapshot exists already.
    if (!view->minimized && !view->close_animated) {
        vela_snapshot_animate(view->server, view, VELA_SNAPSHOT_CLOSE);
    }
    view->close_animated = false;
    view->initial_output_name[0] = '\0';
    view->attention = false;
    view->x11_urgent = false;
    view->mapped = false;
    view->minimized = false;
    view->maximized = false;
    view->fullscreen = false;
    view->snap = vela_snap_none;
    view->x11_width = 0.0;
    view->x11_height = 0.0;
    view->x11_sent = (struct wlr_box) { 0 };
    view->size_pending = false;
    view->animating = false;
    vela_tree_set_output_box(view->tree, (struct wlr_box) { 0 });
    vela_view_update_shape(view);
    vela_node_set_enabled(&view->tree->node, false);
    if (vela_view_covers_panels(view)) {
        vela_node_reparent(&view->tree->node, view->server->layers.windows);
    }
    destroy_handles(view);
    // An unmapped view drops out of server->views; revoke its capture source
    // now so a retained session cannot outlive the view's visible lifetime
    // (and evade the lock-time revocation loop).
    vela_window_capture_destroy(view->capture);
    view->capture = NULL;
    // Release any pointer constraint owned by this surface before unmapping so
    // an unmapped window cannot keep the pointer frozen.
    struct wlr_surface *surface = vela_view_surface(view);
    if (surface) {
        vela_input_release_constraint(view->server->input, surface);
        struct wlr_surface *ptr = view->server->seat->pointer_state.focused_surface;
        if (ptr && wlr_surface_get_root_surface(ptr) == surface) {
            wlr_seat_pointer_clear_focus(view->server->seat);
        }
    }
    forget(view);
    vela_views_sync_transient_layers(view->server);
    vela_workspaces_announce(view->server);
    vela_capture_watch_refresh(view->server->capture_watch); // its client loses the name it gave
}

void vela_view_committed(struct vela_view *view)
{
    if (view->xdg) {
        vela_view_update_decoration(view); // the server-side bar starts (or ends) with this commit
    } else {
        vela_view_refresh_decoration(view); // size and scale may have changed
    }
    if (view->mapped) {
        vela_view_keep_in_place(view);
    }
    vela_window_capture_mark_dirty(view->capture);
}

void vela_view_destroy(struct vela_view *view)
{
    vela_decoration_destroy(view->decoration);
    view->decoration = NULL;
    destroy_handles(view);
    vela_window_capture_destroy(view->capture);
    view->capture = NULL;
    view->mapped = false;
    // Release any pointer constraint owned by this surface before unmapping so
    // an unmapped window cannot keep the pointer frozen.
    struct wlr_surface *surface = vela_view_surface(view);
    if (surface) {
        vela_input_release_constraint(view->server->input, surface);
        struct wlr_surface *ptr = view->server->seat->pointer_state.focused_surface;
        if (ptr && wlr_surface_get_root_surface(ptr) == surface) {
            wlr_seat_pointer_clear_focus(view->server->seat);
        }
    }
    forget(view);
    vela_views_sync_transient_layers(view->server);
    struct wl_listener *all[VIEW_LISTENERS];
    listeners(view, all);
    for (int i = 0; i < VIEW_LISTENERS; ++i) {
        wl_list_remove(&all[i]->link);
    }
    if (view->surface_node) {
        vela_node_destroy(&view->surface_node->node);
    }
    vela_node_destroy(&view->tree->node);
    free(view);
}

// -------------------------------------------------------- Wayland windows --

static void handle_map(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, map);
    vela_view_mapped(view, 0);
}

static void handle_unmap(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, unmap);
    vela_view_unmapped(view);
}

// A client can add its shadows back when it leaves a tile. Keep the
// window geometry anchored even if a drag started during the redraw.
static void update_size_request(struct vela_view *view)
{
    struct wlr_xdg_surface *base = view->xdg->base;
    double dx = (double)view->margin_x - base->geometry.x;
    double dy = (double)view->margin_y - base->geometry.y;
    view->margin_x = base->geometry.x;
    view->margin_y = base->geometry.y;
    if ((dx || dy) && !view->maximized && !view->fullscreen && vela_snap_is_none(view->snap)) {
        struct vela_node *node = &view->tree->node;
        vela_node_set_position(node, node->x + dx, node->y + dy);
        struct vela_server *server = view->server;
        struct vela_interaction *interaction = server->interaction;
        if (server->grabbed == view && server->cursor_mode == VELA_CURSOR_MOVE) {
            interaction->grab_x -= dx;
            interaction->grab_y -= dy;
        }
    }
    // The client can skip configures and commit a later one, even across
    // serial wrap. From then on its actual size takes precedence.
    if ((int32_t)(base->current.configure_serial - view->size_serial) >= 0) {
        view->size_pending = false;
    }
}

static void handle_commit(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, commit);
    struct wlr_xdg_toplevel *xdg = view->xdg;
    bool pending = view->size_pending;
    if (pending) {
        update_size_request(view);
    }
    if (xdg->base->initial_commit) {
        // First commit: tell the client what we can do and let it choose its
        // size (0x0), unless it has already asked to start maximized or
        // fullscreen.
        wlr_xdg_toplevel_set_wm_capabilities(xdg,
            WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN
                | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU);
        // Vela draws the bar, if the app doesn't want one of its own (§9.1).
        if (view->xdg_decoration) {
            wlr_xdg_toplevel_decoration_v1_set_mode(view->xdg_decoration, decoration_mode(view->xdg_decoration));
        }
        if (xdg->requested.fullscreen) {
            vela_view_set_fullscreen(view, true);
        } else if (xdg->requested.maximized) {
            vela_view_set_maximized(view, true, true);
        } else {
            wlr_xdg_toplevel_set_size(xdg, 0, 0);
        }
        return;
    }
    vela_view_committed(view);
    if (pending && !view->size_pending) {
        // The client may have kept a smaller width than the one the user
        // moved while waiting for this configure. Use the committed frame.
        vela_view_ensure_reachable(view);
    }
}

// The app is about to remove its content with a null buffer (window hidden):
// photograph it before the commit applies and the scene loses the buffer.
static void handle_client_commit(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, client_commit);
    const struct wlr_surface_state *pending = &view->xdg->base->surface->pending;
    if (view->mapped && !view->minimized && !view->close_animated && (pending->committed & WLR_SURFACE_STATE_BUFFER)
        && !pending->buffer) {
        view->close_animated = vela_snapshot_animate(view->server, view, VELA_SNAPSHOT_CLOSE);
    }
}

static void handle_destroy(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, destroy);
    vela_discovery_remove(&view->server->discovery, &view->discovery);
    vela_view_destroy(view);
}

static void handle_request_move(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, request_move);
    struct wlr_xdg_toplevel_move_event *event = data;
    vela_interact_begin_xdg(view, VELA_CURSOR_MOVE, 0, event->seat, event->serial);
}

static void handle_request_resize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, request_resize);
    struct wlr_xdg_toplevel_resize_event *event = data;
    vela_interact_begin_xdg(view, VELA_CURSOR_RESIZE, event->edges, event->seat, event->serial);
}

static void handle_request_maximize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, request_maximize);
    if (view->xdg->base->initialized) {
        vela_view_set_maximized(view, view->xdg->requested.maximized, true);
    }
}

static void handle_request_fullscreen(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, request_fullscreen);
    if (view->xdg->base->initialized) {
        vela_view_set_fullscreen(view, view->xdg->requested.fullscreen);
    }
}

static void handle_request_minimize(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, request_minimize);
    vela_view_set_minimized(view, true);
}

// Apps with their own bar (GTK, libadwaita) ask for the window menu with a
// right click on their bar.
static void handle_request_window_menu(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, request_window_menu);
    struct wlr_xdg_toplevel_show_window_menu_event *event = data;
    if (!vela_interact_validate_window_menu(view, event->seat, event->serial)) {
        return;
    }
    vela_window_menu_show(view->server, view, view->tree->node.x + event->x, view->tree->node.y + event->y, false);
}

static void handle_set_title(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, set_title);
    vela_view_title_changed(view);
}

static void handle_set_app_id(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, set_app_id);
    vela_view_app_id_changed(view);
}

static void handle_set_parent(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, set_parent);
    vela_view_parent_changed(view);
}

static void handle_new_popup(struct wl_listener *listener, void *data)
{
    struct vela_view *view = wl_container_of(listener, view, new_popup);
    vela_popup_create(data, view->tree, &view->owner);
}

static void handle_new_toplevel(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, new_toplevel);
    struct wlr_xdg_toplevel *xdg = data;
    struct vela_view *view = VELA_NEW(struct vela_view);
    vela_view_init(view, server);
    view->xdg = xdg;
    view->surface_node = vela_surface_node_create(view->tree, xdg->base->surface);
    xdg->base->data = view; // to get back to the parent window

    struct wlr_surface *surface = xdg->base->surface;
    vela_discovery_add(&server->discovery, &view->discovery, surface->resource, NULL, NULL);
    vela_listen(&surface->events.map, &view->map, handle_map);
    vela_listen(&surface->events.unmap, &view->unmap, handle_unmap);
    vela_listen(&surface->events.commit, &view->commit, handle_commit);
    vela_listen(&surface->events.client_commit, &view->client_commit, handle_client_commit);
    vela_listen(&xdg->events.destroy, &view->destroy, handle_destroy);
    vela_listen(&xdg->events.request_move, &view->request_move, handle_request_move);
    vela_listen(&xdg->events.request_resize, &view->request_resize, handle_request_resize);
    vela_listen(&xdg->events.request_maximize, &view->request_maximize, handle_request_maximize);
    vela_listen(&xdg->events.request_fullscreen, &view->request_fullscreen, handle_request_fullscreen);
    vela_listen(&xdg->events.request_minimize, &view->request_minimize, handle_request_minimize);
    vela_listen(&xdg->events.request_show_window_menu, &view->request_window_menu, handle_request_window_menu);
    vela_listen(&xdg->events.set_title, &view->set_title, handle_set_title);
    vela_listen(&xdg->events.set_app_id, &view->set_app_id, handle_set_app_id);
    vela_listen(&xdg->events.set_parent, &view->set_parent, handle_set_parent);
    vela_listen(&xdg->base->events.new_popup, &view->new_popup, handle_new_popup);
}

// -------------------------------------------------------- active windows --

struct vela_view *vela_views_focused(struct vela_server *server)
{
    struct wlr_surface *focused = server->seat->keyboard_state.focused_surface;
    if (!focused) {
        return NULL;
    }
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (vela_view_surface(view) == focused) {
            return view;
        }
    }
    return NULL;
}

struct vela_view *vela_views_system_prompt(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (view->mapped && !view->minimized && vela_view_on_current_workspace(view)
            && vela_view_is_system_prompt(view)) {
            return view;
        }
    }
    return NULL;
}

/** Reject foreign-toplevel capture during lock; accept only visible-session requests. */
static void handle_capture_request(struct wl_listener *listener, void *data)
{
    struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request *request = data;
    struct vela_view *view = request->toplevel_handle->data;
    if (!view || view->server->locked) {
        // An isolated window source can bypass visible composition; create an
        // inert source resource on refusal so the client receives `stopped`
        // instead of an "unknown object" protocol disconnect.
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, NULL);
        return;
    }
    // The current look, even if minimized or covered by other windows: the
    // renderer draws the window alone.
    struct vela_server *server = view->server;
    if (!view->capture) {
        view->capture
            = vela_window_capture_create(server->scene, &view->tree->node, view, server->renderer, server->allocator);
    }
    struct wlr_ext_image_capture_source_v1 *source = vela_window_capture_source(view->capture);
    wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, source);
}

/** Revoke active foreign-toplevel capture sources when locking the session. */
void vela_views_revoke_capture_on_lock(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        vela_window_capture_destroy(view->capture);
        view->capture = NULL;
    }
}

static void identify_toplevel(struct wl_client *client, struct wl_resource *resource, uint32_t id)
{
    struct vela_server *server = wl_resource_get_user_data(resource);
    struct wl_resource *requested = wl_client_get_object(client, id);
    struct vela_view *view;
    if (requested) {
        wl_list_for_each(view, &server->views, link)
        {
            if (!view->handle || !view->ext_handle) {
                continue;
            }
            struct wl_resource *handle;
            wl_resource_for_each(handle, &view->handle->resources)
            {
                if (handle == requested) {
                    vela_toplevel_identifier_v1_send_identified(resource, id, view->ext_handle->identifier);
                    return;
                }
            }
        }
    }
    vela_toplevel_identifier_v1_send_identified(resource, id, "");
}

static void destroy_identifier(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void bind_identifier(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    static const struct vela_toplevel_identifier_v1_interface impl = {
        .identify = identify_toplevel,
        .destroy = destroy_identifier,
    };
    struct wl_resource *resource =
        VELA_MUST(wl_resource_create(client, &vela_toplevel_identifier_v1_interface, version, id));
    wl_resource_set_implementation(resource, &impl, data, NULL);
}

static void handle_surface_committed(struct wlr_surface *surface, void *data)
{
    struct vela_server *server = data;
    struct wlr_surface *root = wlr_surface_get_root_surface(surface);
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->capture && vela_view_surface(view) == root) {
            vela_window_capture_mark_dirty(view->capture);
            break;
        }
    }
}

void vela_views_init(struct vela_server *server)
{
    struct wl_display *display = server->display;
    wl_list_init(&server->views);
    if (server->scene) {
        server->scene->surface_committed = handle_surface_committed;
        server->scene->surface_committed_data = server;
    }
    server->xdg_shell = VELA_MUST(wlr_xdg_shell_create(display, 5));
    vela_listen(&server->xdg_shell->events.new_toplevel, &server->new_toplevel, handle_new_toplevel);

    // The window list for the taskbar, with activate/minimize/close.
    server->foreign_toplevels = VELA_MUST(wlr_foreign_toplevel_manager_v1_create(display));

    VELA_MUST(wl_global_create(display, &vela_toplevel_identifier_v1_interface, 1, server, bind_identifier));

    // Output and window capture (Alt+Tab previews, and later screen sharing):
    // the standard ext-* protocols.
    server->ext_toplevels = VELA_MUST(wlr_ext_foreign_toplevel_list_v1_create(display, 1));
    server->copy_capture = VELA_MUST(wlr_ext_image_copy_capture_manager_v1_create(display, 1));
    vela_output_capture_manager_create(server);
    struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1 *capture
        = VELA_MUST(wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(display, 1));
    vela_listen(&capture->events.new_request, &server->new_capture_request, handle_capture_request);

    // Vela's title bar for the apps that accept it (§9.1).
    struct wlr_xdg_decoration_manager_v1 *decorations = VELA_MUST(wlr_xdg_decoration_manager_v1_create(display));
    vela_listen(&decorations->events.new_toplevel_decoration, &server->new_decoration, handle_new_decoration);

    vela_activation_init(server);
}

void vela_views_finish(struct vela_server *server)
{
    if (server->scene) {
        server->scene->surface_committed = NULL;
        server->scene->surface_committed_data = NULL;
    }
    vela_unlisten(&server->new_toplevel);
    vela_unlisten(&server->new_capture_request);
    vela_unlisten(&server->new_decoration);
    vela_activation_finish(server);
    if (server->output_check) {
        wl_event_source_remove(server->output_check);
        server->output_check = NULL;
    }
    free(server->seen_outputs);
    server->seen_outputs = NULL;
}

// ------------------------------------------------------------- outputs --

void vela_views_usable_changed(struct vela_server *server, struct vela_output *output)
{
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (view->fullscreen || vela_view_output(view) != output) {
            continue;
        }
        if (view->maximized) {
            apply_maximized(view);
        } else if (!vela_snap_is_none(view->snap)) {
            vela_view_apply_snap(view, output);
        }
    }
}

bool vela_views_fullscreen_on(struct vela_server *server, struct vela_output *output)
{
    return vela_views_front_fullscreen(server, output) != NULL;
}

struct vela_view *vela_views_front_fullscreen(struct vela_server *server, struct vela_output *output)
{
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (view->mapped && view->fullscreen && !view->minimized && vela_view_on_current_workspace(view)
            && vela_view_covers_panels(view) && vela_view_output(view) == output) {
            return view;
        }
    }
    return NULL;
}

static const struct vela_seen_output *seen_output(const struct vela_seen_output *list, int count, const char *name)
{
    for (int i = 0; i < count; ++i) {
        if (strcmp(list[i].name, name) == 0) {
            return &list[i];
        }
    }
    return NULL;
}

static int compare_seen(const void *a, const void *b)
{
    return strcmp(((const struct vela_seen_output *)a)->name, ((const struct vela_seen_output *)b)->name);
}

static void view_output_point(struct vela_view *view, double *cx, double *cy)
{
    struct wlr_box frame = output_frame(view);
    // The old fullscreen size can reach into a different output after
    // a mode change. Sample just inside the origin to allow for rounding
    // at an open edge (vela_place_axis), but never past the center
    // of a frame only one logical unit wide or high.
    double dx = frame.width / 2.0;
    double dy = frame.height / 2.0;
    *cx = frame.x + (view->fullscreen ? fmin(1.0, dx) : dx);
    *cy = frame.y + (view->fullscreen ? fmin(1.0, dy) : dy);
}

void vela_view_rescue(struct vela_view *view, const char *from, int old_x, int old_y)
{
    struct vela_server *server = view->server;
    struct vela_interaction *interaction = server->interaction;
    char start_name[sizeof(interaction->keyboard.output)];
    if (interaction->keyboard.view == view) {
        struct vela_output *start = vela_output_named(server, interaction->keyboard.output);
        if (start && start->wlr->enabled && wlr_output_layout_get(server->output_layout, start->wlr)) {
            // Only the in-progress position left the layout. Cancel to
            // the starting output, without assigning a temporary home.
            vela_interact_cancel_keyboard(server);
            return;
        }
        memcpy(start_name, interaction->keyboard.output, sizeof(start_name));
        from = start_name[0] ? start_name : NULL;
        old_x = interaction->keyboard.output_box.x;
        old_y = interaction->keyboard.output_box.y;
    }
    struct wlr_box normal = prepare_output_move(view);
    normal.x = from ? normal.x - old_x : 0;
    normal.y = from ? normal.y - old_y : 0;
    // Remember the first output even if the temporary one also goes away.
    if (from && !view->home_output[0]) {
        snprintf(view->home_output, sizeof(view->home_output), "%s", from);
        view->home_x = normal.x;
        view->home_y = normal.y;
    }

    double cx, cy, nx = 0.0, ny = 0.0;
    view_output_point(view, &cx, &cy);
    wlr_output_layout_closest_point(server->output_layout, NULL, cx, cy, &nx, &ny);
    struct vela_output *target = vela_output_at(server, nx, ny);
    if (!target && !wl_list_empty(&server->outputs)) {
        target = wl_container_of(server->outputs.next, target, link);
    }
    if (!target || !wlr_output_layout_get(server->output_layout, target->wlr)) {
        return; // no output: wait for one to come back
    }
    wlr_log(WLR_INFO, "%s disconnected: \"%s\" moves to %s", from ? from : "An output", vela_view_title(view),
        target->wlr->name);
    struct wlr_box to = vela_output_box(target);
    normal.x += to.x;
    normal.y += to.y;
    // Applying a new usable area and rebasing the layout can temporarily
    // strand the fixed frame outside both layouts. If its floating center
    // already belongs to the target, keep the translated restore position.
    const struct wlr_fbox saved = view->restore;
    if (!from && (view->maximized || view->fullscreen || !vela_snap_is_none(view->snap)) && !wlr_fbox_empty(&saved)
        && vela_output_at(server, saved.x + saved.width / 2, saved.y + saved.height / 2) == target) {
        normal = (struct wlr_box) { 0 };
    }
    move_to_output(view, target, normal);
}

// Left to right, then top to bottom.
static int compare_boxes(const struct wlr_box *a, const struct wlr_box *b)
{
    return a->x != b->x ? (a->x < b->x ? -1 : 1) : a->y != b->y ? (a->y < b->y ? -1 : 1) : 0;
}

// The monitor before or after `from`; past the last one, the other end. NULL
// if there is no other (one at the same place shows the same windows).
static struct vela_output *next_output(struct vela_server *server, struct vela_output *from, bool forward)
{
    const struct wlr_box start = vela_output_box(from);
    const int side = forward ? 1 : -1;
    struct vela_output *next = NULL;
    struct vela_output *wrapped = NULL;
    struct wlr_box next_box = { 0 };
    struct wlr_box wrapped_box = { 0 };
    struct vela_output *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        if (!output->wlr->enabled || !wlr_output_layout_get(server->output_layout, output->wlr)) {
            continue;
        }
        const struct wlr_box box = vela_output_box(output);
        const int order = compare_boxes(&box, &start) * side;
        if (order > 0 && (!next || compare_boxes(&box, &next_box) * side < 0)) {
            next = output;
            next_box = box;
        } else if (order < 0 && (!wrapped || compare_boxes(&box, &wrapped_box) * side < 0)) {
            wrapped = output;
            wrapped_box = box;
        }
    }
    return next ? next : wrapped;
}

static void send_to_output(struct vela_view *view, struct vela_output *from, struct vela_output *to)
{
    struct wlr_box normal = prepare_output_move(view);
    vela_snapshot_cancel(view->server, view);
    vela_view_leave_snap_group(view); // the group stays on the other monitor
    view->home_output[0] = '\0'; // the user chose: it no longer goes back to an unplugged one
    const struct wlr_box old = vela_output_box(from);
    const struct wlr_box box = vela_output_box(to);
    normal.x += box.x - old.x;
    normal.y += box.y - old.y;
    if (view->fullscreen || view->maximized || !vela_snap_is_none(view->snap)) {
        // Restored later, it must stay on this monitor.
        normal = vela_output_fit(to, normal);
    }
    move_to_output(view, to, normal);
    vela_view_refresh_decoration(view); // another scale, and the taskbar's monitor
}

// Wine's black backdrop goes wherever its game does.
static bool is_backdrop_of(struct vela_view *view, struct vela_view *game)
{
    const char *app_id = vela_view_app_id(view);
    const char *game_id = vela_view_app_id(game);
    return view != game && game->fullscreen && view->fullscreen && vela_view_stays_below(view) && app_id && app_id[0]
        && game_id && strcmp(app_id, game_id) == 0;
}

void vela_view_move_to_next_output(struct vela_view *view, bool forward)
{
    struct vela_server *server = view->server;
    if (!view->mapped || !vela_view_configurable(view)) {
        return;
    }
    // First: a cancelled Move/Size can put the window back on another monitor.
    prepare_output_move(view);
    struct vela_output *from = vela_view_output(view);
    struct vela_output *to = from ? next_output(server, from, forward) : NULL;
    if (!to) {
        return;
    }
    const struct vela_carried_pointer pointer = vela_interact_lift_pointer(view);
    struct vela_view *other;
    wl_list_for_each(other, &server->views, link)
    {
        if (other->mapped && other != view && vela_view_configurable(other) && vela_view_output(other) == from
            && (vela_view_is_transient_of(other, view) || is_backdrop_of(other, view))) {
            send_to_output(other, from, to);
        }
    }
    send_to_output(view, from, to);
    const struct wlr_box box = vela_output_box(to);
    vela_interact_drop_pointer(view, &pointer, &box);
    if (pointer.carried) {
        vela_view_resync_x11_pointer(view);
    }
    vela_fullscreen_restack(server);
}

void vela_views_check_outputs(struct vela_server *server)
{
    // The current outputs, by name (as they will be remembered next time).
    int count = wl_list_length(&server->outputs);
    struct vela_seen_output *now = VELA_NEW_N(struct vela_seen_output, count);
    int n = 0;
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        if (output->wlr->enabled && wlr_output_layout_get(server->output_layout, output->wlr)
            && !seen_output(now, n, output->wlr->name)) {
            snprintf(now[n].name, sizeof(now[n].name), "%s", output->wlr->name);
            now[n++].box = vela_output_box(output);
        }
    }
    qsort(now, (size_t)n, sizeof(*now), compare_seen);

    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (!view->mapped) {
            continue;
        }
        // The output it was moved away from is back: it returns there.
        const struct vela_seen_output *home = view->home_output[0] ? seen_output(now, n, view->home_output) : NULL;
        if (home) {
            struct vela_output *back = vela_output_named(server, view->home_output);
            if (back) {
                wlr_log(WLR_INFO, "%s connected again: \"%s\" goes back there", view->home_output,
                    vela_view_title(view));
                view->home_output[0] = '\0';
                struct wlr_box normal = prepare_output_move(view);
                normal.x = home->box.x + view->home_x;
                normal.y = home->box.y + view->home_y;
                move_to_output(view, back, normal);
            }
            continue;
        }
        double cx, cy;
        view_output_point(view, &cx, &cy);
        struct vela_output *current = vela_output_at(server, cx, cy);
        if (current) {
            // The center can survive even when the title's output is gone.
            vela_view_ensure_reachable(view);
            // Wait for the complete layout. Per-head commits can overlap
            // another output before its windows have moved. Compare with
            // the last request so a rollback also supersedes an unacked size.
            if (view->fullscreen && view->xdg) {
                struct vela_placement place = fixed_placement(view, current);
                const struct wlr_xdg_toplevel_configure *requested = &view->xdg->scheduled;
                if (requested->width != place.width || requested->height != place.height) {
                    vela_view_configure_size(view, place.width, place.height);
                }
            }
            continue;
        }
        // Its output is gone: remember which it was (from last time's
        // positions) and move to the nearest output.
        const struct vela_seen_output *from = NULL;
        for (int i = 0; i < server->seen_output_count; ++i) {
            if (wlr_box_contains_point(&server->seen_outputs[i].box, cx, cy)) {
                from = &server->seen_outputs[i];
                break;
            }
        }
        vela_view_rescue(view, from ? from->name : NULL, from ? from->box.x : 0, from ? from->box.y : 0);
    }
    free(server->seen_outputs);
    server->seen_outputs = now;
    server->seen_output_count = n;
    wl_list_for_each(view, &server->views, link)
    {
        view->taskbar_output = vela_view_output(view);
    }
    vela_workspaces_announce(server);
    // Hotplug rescue may have moved a fullscreen view into another monitor's
    // foreground without altering its Wayland fullscreen protocol state.
    vela_fullscreen_restack(server);
}

static void handle_output_check(void *data)
{
    struct vela_server *server = data;
    server->output_check = NULL;
    vela_views_check_outputs(server);
}

void vela_views_check_outputs_later(struct vela_server *server)
{
    if (!server->output_check) {
        server->output_check = VELA_MUST(wl_event_loop_add_idle(server->loop, handle_output_check, server));
    }
}

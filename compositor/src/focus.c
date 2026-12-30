// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "focus.h"

#include "alloc/alloc.h"
#include "input.h"
#include "interact.h"
#include "layer.h"
#include "output.h"
#include "scene/scene.h"
#include "server.h"
#include "snap.h"
#include "switcher.h"
#include "touch.h"
#include "view.h"
#include "workspace.h"

#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>

// How long the keyboard waits for a modal dialog to come back when there is an
// output for it. It takes a few hundredths of a second; a client that stays
// but doesn't show it again must not keep the keyboard. Timers run before the
// clients' requests, so after a stall here (a slow modeset) the limit alone
// could pass before the client is heard: the grace starts only then.
#define VELA_MODAL_HOLD_MS 1500
#define VELA_MODAL_HOLD_GRACE_MS 500

bool vela_focus_modal_held(const struct vela_server *server)
{
    return server->modal_hold != NULL;
}

bool vela_focus_is_modal(struct vela_server *server)
{
    return vela_focus_modal_held(server) || vela_focus_modal_layer(server);
}

static void end_modal_hold(struct vela_server *server)
{
    if (!server->modal_hold) {
        return;
    }
    server->modal_hold = NULL;
    wl_list_remove(&server->modal_hold_gone.link);
    wl_event_source_timer_update(server->modal_hold_timer, 0);
}

// Nobody is coming back: the keyboard goes where it would have gone.
static void give_up_modal_hold(struct vela_server *server)
{
    end_modal_hold(server);
    if (!server->focused_layer) {
        vela_focus_refocus(server);
    }
    // With no windows to refocus there may be no scene change.
    vela_shell_recovery_refresh(server, false);
}

static void handle_modal_client_gone(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, modal_hold_gone);
    give_up_modal_hold(server);
}

static int modal_hold_timeout(void *data)
{
    struct vela_server *server = data;
    if (server->modal_hold && !server->modal_hold_due) {
        server->modal_hold_due = true;
        wl_event_source_timer_update(server->modal_hold_timer, VELA_MODAL_HOLD_GRACE_MS);
    } else if (server->modal_hold) {
        wlr_log(WLR_INFO, "The modal dialog didn't come back on another output: the keyboard goes to the windows");
        give_up_modal_hold(server);
    }
    return 0;
}

void vela_focus_modal_outputs_changed(struct vela_server *server)
{
    if (server->modal_hold) {
        // Without outputs there is no window to type in either: wait for one.
        server->modal_hold_due = false;
        bool any = !wl_list_empty(&server->output_layout->outputs);
        wl_event_source_timer_update(server->modal_hold_timer, any ? VELA_MODAL_HOLD_MS : 0);
    }
}

void vela_focus_modal_hold(struct vela_server *server, struct vela_layer_surface *layer)
{
    // Another overlay can lose its output before the original dialog returns.
    // It never got the keyboard, so its client must not inherit the hold.
    if (vela_focus_modal_held(server) || layer != vela_focus_modal_layer(server) || !layer->wlr->resource) {
        return;
    }
    server->modal_hold = wl_resource_get_client(layer->wlr->resource);
    server->modal_hold_gone.notify = handle_modal_client_gone;
    wl_client_add_destroy_listener(server->modal_hold, &server->modal_hold_gone);
    vela_focus_modal_outputs_changed(server);
}

void vela_focus_modal_init(struct vela_server *server)
{
    // Not when the output goes: without a timer the hold could never end, and
    // without the hold the keys of a password would reach a window.
    server->modal_hold_timer = VELA_MUST(wl_event_loop_add_timer(server->loop, modal_hold_timeout, server));
}

void vela_focus_modal_finish(struct vela_server *server)
{
    end_modal_hold(server);
    if (server->modal_hold_timer) {
        wl_event_source_remove(server->modal_hold_timer);
        server->modal_hold_timer = NULL;
    }
}

// A completed Super tap is routed to Qt, but Qt may need another event-loop
// turn to create/commit the Start surface. Expose the passive taskbar in the
// *current* frame instead of waiting for that map. Cancel the preview when a
// real shell layer accepts keyboard focus; never keep the game uncovered when
// the shell is missing or unresponsive.
static int start_preview_timeout(void *data)
{
    struct vela_server *server = data;
    if (server->start_preview) {
        server->start_preview = false;
        vela_fullscreen_restack(server);
    }
    return 0;
}

void vela_fullscreen_preview_start(struct vela_server *server)
{
    if (server->locked || server->focused_layer || vela_focus_is_modal(server)) {
        return;
    }
    struct vela_view *active = vela_views_focused(server);
    if (!active || !active->fullscreen) {
        return;
    }
    if (!vela_view_covers_panels(active)) {
        // A second Super tap closes Start before it maps: cancel the preview
        // immediately rather than exposing the taskbar until the timeout.
        if (server->start_preview) {
            server->start_preview = false;
            vela_fullscreen_restack(server);
        }
        return;
    }
    if (!server->start_preview_timer) {
        server->start_preview_timer = wl_event_loop_add_timer(server->loop, start_preview_timeout, server);
        if (!server->start_preview_timer) {
            return;
        }
    }
    server->start_preview = true;
    vela_fullscreen_restack(server);
    // Fallback only: a real mapped Start menu takes over before this expires.
    wl_event_source_timer_update(server->start_preview_timer, 500);
}

// Fullscreen is a client/geometry state, not a permanent global Z-order.
// The most recently activated window *intersecting each output* determines
// whether fullscreen owns that output. A window focused on monitor B must not
// unexpectedly expose the taskbar over a game on monitor A.
static bool view_overlaps_output(struct vela_view *view, struct vela_output *output)
{
    // A client may still be drawing at its previous size. Match the
    // output used to promote this fullscreen window below.
    if (view->fullscreen) {
        return vela_view_output(view) == output;
    }
    struct wlr_box area = vela_output_box(output);
    struct wlr_box frame = vela_view_frame_box(view);
    struct wlr_box overlap;
    return wlr_box_intersection(&overlap, &area, &frame);
}

// A normal window taking foreground over a game must expose the other normal
// windows on that monitor too. Place the background game below the lowest
// regular window, but above Wine BELOW backdrops. Do not do this when Start
// alone opens over an otherwise foreground game: it should still be visible
// behind Start, with only the taskbar additionally exposed.
static void background_game_below_windows(struct vela_server *server, struct vela_view *game,
    struct vela_output *output)
{
    // Children are bottom-to-top. If the game is already below the
    // lowest eligible normal window, do nothing: a no-op reorder invalidates
    // the entire scene on every pointer-motion event during a drag.
    bool game_is_lower = false;
    struct vela_node *node;
    wl_list_for_each (node, &server->layers.windows->children, link) {
        if (node == &game->tree->node) {
            game_is_lower = true;
            continue;
        }
        struct vela_owner *owner = node->data;
        if (!owner || owner->kind != VELA_OWNER_VIEW) {
            continue;
        }
        struct vela_view *other = (struct vela_view *)owner;
        if (other->mapped && !other->minimized && !other->fullscreen && !vela_view_stays_below(other)
            && vela_view_on_current_workspace(other) && view_overlaps_output(other, output)) {
            if (!game_is_lower) {
                vela_node_place_below(&game->tree->node, node);
            }
            break;
        }
    }
}

// The output of the panel with the keyboard, if it is one that shows over the
// windows. NULL: none.
static struct vela_output *active_panel_output(struct vela_server *server)
{
    struct vela_layer_surface *panel = server->focused_layer;
    if (!panel || !panel->wlr->surface->mapped
        || (panel->wlr->current.layer != ZWLR_LAYER_SHELL_V1_LAYER_TOP
            && panel->wlr->current.layer != ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY)) {
        return NULL;
    }
    return vela_layer_surface_output(panel);
}

// Whether a fullscreen window makes room for the panel on `panel_output`,
// another output, as it does for one on its own. A dialog in its layer that is
// also over there is drawn once: above the panels of both or of neither, and
// never behind its fullscreen window. One wholly over there doesn't need it.
static bool steps_back_for_dialog(struct vela_view *view, struct vela_output *panel_output)
{
    if (!panel_output || !view->mapped || !view->fullscreen) {
        return false;
    }
    struct vela_output *output = vela_view_output(view);
    if (!output || output == panel_output) {
        return false;
    }
    struct vela_view *dialog;
    wl_list_for_each(dialog, &view->server->views, link)
    {
        if (dialog->mapped && !dialog->fullscreen && !dialog->minimized && vela_view_on_current_workspace(dialog)
            && vela_view_is_transient_of(dialog, view) && vela_view_dialog_reaches(dialog, view)
            && view_overlaps_output(dialog, panel_output)) {
            return true;
        }
    }
    return false;
}

void vela_fullscreen_restack_if_stale(struct vela_server *server)
{
    if (server->locked) {
        return;
    }
    // Neither answer depends on the order a restack leaves: after one, both are
    // up to date. Otherwise its own changes would call for another, forever.
    bool stale = vela_views_transients_misplaced(server);
    struct vela_output *panel_output = active_panel_output(server);
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        stale = stale || view->stepped_back != steps_back_for_dialog(view, panel_output);
    }
    if (stale) {
        vela_fullscreen_restack(server);
    }
}

void vela_fullscreen_restack(struct vela_server *server)
{
    if (server->locked) {
        return;
    }
    // A dialog dragged to another output leaves its fullscreen window's layer,
    // or comes back to it. Nothing changes in the scene otherwise.
    vela_views_sync_transient_layers(server);
    struct vela_output *panel_output = active_panel_output(server);
    struct vela_view *each;
    wl_list_for_each(each, &server->views, link)
    {
        each->stepped_back = steps_back_for_dialog(each, panel_output);
    }
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        bool layers_changed = false;
        struct vela_view *front = NULL;
        struct vela_view *view;
        wl_list_for_each (view, &server->views, link) {
            if (view->mapped && !view->minimized && vela_view_on_current_workspace(view)
                && view->tree->node.parent != server->layers.windows_out
                && !vela_view_stays_below(view) && view_overlaps_output(view, output)) {
                // Security prompts must remain visually accessible even if a
                // fullscreen app is activated while the prompt is mapped.
                bool is_prompt = vela_view_is_system_prompt(view);
                if (!front || is_prompt) {
                    front = view;
                }
                if (is_prompt) {
                    break;
                }
            }
        }

        // Start, Run, Quick Settings, etc. are TOP keyboard-interactive
        // surfaces. While one is mapped on this output, the passive TOP
        // taskbar should become visible as well.
        bool shell_above = panel_output == output
            || (server->start_preview && front && front->fullscreen && vela_views_focused(server) == front
                && vela_view_output(front) == output);

        wl_list_for_each (view, &server->views, link) {
            if (!view->mapped || !view->fullscreen
                || view->tree->node.parent == server->layers.windows_out
                || vela_view_output(view) != output) {
                continue;
            }
            // Wine's BELOW fullscreen backdrops must never be promoted.
            bool foreground = !shell_above && !view->stepped_back && !vela_view_stays_below(view)
                && (front == view || (front && vela_view_is_transient_of(front, view)));
            struct vela_tree *target = foreground ? server->layers.fullscreen : server->layers.windows;
            if (view->tree->node.parent != target) {
                vela_node_reparent(&view->tree->node, target);
                layers_changed = true;
            }
            if (vela_view_stays_below(view)) {
                vela_view_keep_below(view);
            }
        }

        // When a fullscreen view switches scene layer, its dialogs follow.
        if (layers_changed) {
            vela_views_sync_transient_layers(server);
        }
        if (front && !front->fullscreen) {
            wl_list_for_each (view, &server->views, link) {
                if (view->mapped && view->fullscreen && !vela_view_stays_below(view)
                    && view->tree->node.parent == server->layers.windows
                    && vela_view_output(view) == output
                    && !vela_view_is_transient_of(front, view)) {
                    background_game_below_windows(server, view, output);
                }
            }
        }
        if (front && front->tree->node.parent == server->layers.windows) {
            vela_node_raise_to_top(&front->tree->node);
            vela_views_raise_transients(front);
        } else if (front && vela_view_covers_panels(front)) {
            vela_node_raise_to_top(&front->tree->node);
            vela_views_raise_transients(front);
        }
    }
    // A window that isn't in front can have changed layer after its dialogs.
    vela_views_keep_transients_above(server);
    if (server->input) {
        vela_touch_check_tabs(server->input->touch);
    }
}

static void focus_view(struct vela_server *server, struct vela_view *view, bool release_pointer_lock)
{
    if (!view || !view->mapped || server->locked || vela_view_stays_below(view)) {
        return;
    }
    // Any explicit activation cancels the speculative taskbar reveal.
    server->start_preview = false;
    // A window on another desktop: go to that desktop, like Windows.
    if (!vela_view_on_current_workspace(view)) {
        vela_workspaces_switch(server, view->workspace, false);
    }
    if (view->minimized) {
        vela_view_set_minimized(view, false); // turns it back on and returns here
        return;
    }
    if (vela_view_is_system_prompt(view)) {
        vela_input_cancel_swipe(server->input);
    }

    // Bring it forward and to the head of the list in any case. System dialogs
    // stay above (but the keyboard goes where the user clicked).
    vela_node_raise_to_top(&view->tree->node);
    vela_views_raise_transients(view);
    wl_list_remove(&view->link);
    wl_list_insert(&server->views, &view->link);
    vela_fullscreen_restack(server);
    if (!vela_view_is_system_prompt(view)) {
        struct vela_view *prompt = vela_views_system_prompt(server);
        if (prompt) {
            vela_node_raise_to_top(&prompt->tree->node);
            vela_views_raise_transients(prompt);
        }
    }

    // A panel that asked for exclusive keyboard (such as the polkit dialog)
    // doesn't give it to a window.
    struct vela_layer_surface *layer = server->focused_layer;
    if ((layer && layer->wlr->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
        || vela_focus_is_modal(server)) {
        return;
    }
    server->focused_layer = NULL;
    server->previous_layer = NULL;
    server->deferred_layer = NULL;
    // The previously focused TOP panel no longer masks the fullscreen game.
    // The first restack above intentionally still handled modal early returns.
    if (layer) {
        vela_fullscreen_restack(server);
    }

    // Deactivate every other live window so no two windows ever remain
    // marked activated (e.g. after lock/unlock or an X11 OR popup).
    struct vela_view *other;
    wl_list_for_each(other, &server->views, link)
    {
        if (other != view && other->activated) {
            vela_view_set_activated(other, false);
        }
    }
    struct wlr_surface *surface = vela_view_surface(view);
    if (!view->activated || view->attention || server->seat->keyboard_state.focused_surface != surface) {
        vela_view_set_activated(view, true);
    }
    if (release_pointer_lock) {
        vela_input_release_constraint_if_other(server->input, surface);
    }
    if (server->seat->keyboard_state.focused_surface == surface) {
        return;
    }
    vela_input_keyboard_enter(server->input, surface);
}

void vela_focus_view(struct vela_server *server, struct vela_view *view)
{
    focus_view(server, view, true);
}

void vela_focus_new_view(struct vela_server *server, struct vela_view *view)
{
    if (!view || !view->mapped || server->locked || vela_view_stays_below(view)) {
        return;
    }
    // Never deliver wl_keyboard.enter (which carries currently held keys) or
    // switch workspaces away from an active system prompt.
    if (!vela_view_is_system_prompt(view)) {
        struct vela_view *prompt = vela_views_system_prompt(server);
        if (prompt) {
            if (vela_view_on_current_workspace(view) && !view->minimized) {
                vela_node_raise_to_top(&view->tree->node);
                vela_views_raise_transients(view);
                vela_node_raise_to_top(&prompt->tree->node);
                vela_views_raise_transients(prompt);
                // Keep the prompt at the head of server->views with the new
                // window immediately behind it so closing the prompt focuses it.
                wl_list_remove(&prompt->link);
                wl_list_insert(&server->views, &prompt->link);
                wl_list_remove(&view->link);
                wl_list_insert(&prompt->link, &view->link);
                vela_fullscreen_restack(server);
            }
            vela_view_set_attention(view, true);
            return;
        }
    }
    focus_view(server, view, vela_view_is_system_prompt(view));
}

void vela_focus_layer(struct vela_server *server, struct vela_layer_surface *layer)
{
    // Use the surface's state: the "map" event comes before the commit that
    // updates layer->mapped.
    if (!layer || !layer->wlr->surface->mapped) {
        return;
    }
    if (server->modal_hold && layer == vela_focus_modal_layer(server)
        && wl_resource_get_client(layer->wlr->resource) == server->modal_hold) {
        end_modal_hold(server); // the dialog is back
    }
    if (server->locked) {
        return;
    }
    // Before that not even another client's overlay: the keys are for the
    // dialog. One that asks for them gets them afterwards, before the panel
    // the dialog took them from: it can close first. A modal one doesn't need
    // the place, vela_focus_refocus finds it.
    struct vela_layer_surface *modal = vela_focus_modal_layer(server);
    if (vela_focus_modal_held(server)) {
        if (layer != modal && layer->wlr->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY) {
            server->deferred_layer = layer;
        }
        return;
    }
    // A panel opening while the polkit dialog waits doesn't take its
    // keyboard (another "overlay" surface does: shown last, it is on top).
    if (modal && modal != layer && layer->wlr->current.layer != ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY) {
        return;
    }
    // The dialog takes the keyboard: a keyboard Move/Size or swipe in progress
    // would swallow its keys or switch desktops behind it.
    if (layer == modal) {
        vela_interact_cancel_keyboard(server);
        vela_input_cancel_swipe(server->input);
    }
    // Like Windows: opening the Start menu "dims" the active window.
    struct vela_view *other;
    wl_list_for_each(other, &server->views, link)
    {
        if (other->activated) {
            vela_view_set_activated(other, false);
        }
    }
    // A menu opened from a panel (such as the Start menu): once the menu
    // closes, the keyboard goes back to the panel.
    if (server->focused_layer && server->focused_layer != layer) {
        server->previous_layer = server->focused_layer;
    }
    server->focused_layer = layer;
    if (layer != modal) {
        server->deferred_layer = NULL; // it, or one shown after it
    }
    // The real shell surface is now mapped: its normal layer/focus policy
    // owns the taskbar, with no speculative deadline.
    server->start_preview = false;
    vela_fullscreen_restack(server);
    vela_input_release_constraint_if_other(server->input, layer->wlr->surface);
    vela_input_keyboard_enter(server->input, layer->wlr->surface);
}

struct vela_layer_surface *vela_focus_modal_layer(struct vela_server *server)
{
    // In the order they are drawn, not that of creation: a surface shown again
    // is in front of those created after it (show_in_front, layer.c).
    struct vela_node *node;
    wl_list_for_each_reverse(node, &server->layers.overlay->children, link)
    {
        struct vela_owner *owner = node->data;
        if (!owner || owner->kind != VELA_OWNER_LAYER) {
            continue;
        }
        struct vela_layer_surface *layer = (struct vela_layer_surface *)owner;
        const struct wlr_layer_surface_v1 *wlr = layer->wlr;
        if (wlr->surface->mapped && !layer->held_initial && wlr->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY
            && wlr->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
            return layer;
        }
    }
    return NULL;
}

struct vela_output *vela_active_output(struct vela_server *server)
{
    struct vela_view *view = vela_views_focused(server);
    struct vela_output *output = view ? vela_view_output(view) : NULL;
    if (!output && server->focused_layer) {
        output = vela_layer_surface_output(server->focused_layer);
    }
    // No window and no panel (the desktop, the lock screen): the pointer's.
    return output ? output : vela_output_under_cursor(server);
}

void vela_focus_refocus(struct vela_server *server)
{
    if (server->locked) {
        return; // the keyboard belongs to the lock screen
    }
    // The polkit dialog first, if there is one (after unlocking, or when a
    // panel under it closes).
    struct vela_layer_surface *modal = vela_focus_modal_layer(server);
    if (modal) {
        server->focused_layer = NULL;
        vela_focus_layer(server, modal);
        return;
    }
    server->focused_layer = NULL;
    // Nobody has the keyboard until the dialog is back; the panels waiting for
    // it still are.
    bool held = vela_focus_modal_held(server);
    // The overlay can have gone under the windows since. The panel from before
    // the dialog can be there rightly: the desktop, clicked.
    struct vela_layer_surface *deferred = server->deferred_layer;
    if (deferred && deferred->wlr->current.layer < ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
        server->deferred_layer = NULL;
    }
    struct vela_layer_surface **waiting[] = { &server->deferred_layer, &server->previous_layer };
    for (size_t i = 0; !held && i < sizeof(waiting) / sizeof(waiting[0]); ++i) {
        struct vela_layer_surface *layer = *waiting[i];
        *waiting[i] = NULL;
        if (layer && layer->wlr->surface->mapped && vela_layer_surface_wants_keyboard(layer)) {
            vela_focus_layer(server, layer);
            return;
        }
    }
    struct vela_view *view;
    wl_list_for_each (view, &server->views, link) {
        if (!held && view->mapped && !view->minimized && vela_view_on_current_workspace(view)
            && !vela_view_stays_below(view)) {
            vela_focus_view(server, view);
            return;
        }
    }
    vela_fullscreen_restack(server);
    // No window on this desktop: the keyboard goes to nobody.
    struct vela_view *other;
    wl_list_for_each(other, &server->views, link)
    {
        if (other->activated) {
            vela_view_set_activated(other, false);
        }
    }
    vela_input_end_grabs(server->input, false);
    if (server->input->active_constraint) {
        struct wlr_surface *constrained = server->input->active_constraint->surface;
        vela_input_constrain(server->input, NULL);
        if (server->seat->pointer_state.focused_surface == constrained) {
            wlr_seat_pointer_clear_focus(server->seat);
        }
    }
    wlr_seat_keyboard_notify_clear_focus(server->seat);
}

void vela_focus_forget_view(struct vela_server *server, struct vela_view *view, bool was_focused)
{
    vela_snap_forget(server, view);
    vela_interact_forget(server, view);
    // A window that goes away during Alt+Tab closes the switcher.
    vela_switcher_forget(server, view);
    if (server->grabbed == view) {
        vela_snap_end_zone(server, false);
        server->grabbed = NULL;
        server->cursor_mode = VELA_CURSOR_PASSTHROUGH;
    }
    if (was_focused && !server->focused_layer) {
        vela_focus_refocus(server);
    }
    vela_fullscreen_restack(server);
}

void vela_focus_layer_unmapped(struct vela_server *server, struct vela_layer_surface *layer)
{
    if (server->focused_layer == layer) {
        vela_focus_refocus(server);
    }
}

void vela_focus_forget_layer(struct vela_server *server, struct vela_layer_surface *layer)
{
    if (server->previous_layer == layer) {
        server->previous_layer = NULL;
    }
    if (server->deferred_layer == layer) {
        server->deferred_layer = NULL;
    }
    if (server->focused_layer == layer) {
        vela_focus_refocus(server);
    }
}

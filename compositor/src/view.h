// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_VIEW_H
#define VELA_VIEW_H

// A window: of a Wayland app (xdg-shell) or an X11 one (Xwayland). Everything
// Vela does with windows (animations, snap, taskbar, Alt+Tab) goes through
// here; the few things that depend on the kind are in the "to the app"
// functions (view.c for Wayland, xwayland.c for X11).
//
// Windows are in vela_server.views in order of recent use: the first is the
// active one. A window is born with its surface and dies with it; the list
// holds it only while it's "mapped" (visible to the user).

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>

#include "discovery.h"
#include "motion.h"
#include "snap.h"

struct vela_decoration;
struct vela_output;
struct vela_server;
struct vela_surface_node;
struct vela_tree;
struct vela_window_capture;
struct wlr_ext_foreign_toplevel_handle_v1;
struct wlr_ext_image_capture_source_v1;
struct wlr_foreign_toplevel_handle_v1;
struct wlr_surface;
struct wlr_xdg_toplevel;
struct wlr_xdg_toplevel_decoration_v1;
struct wlr_xwayland_surface;

// Who owns a scene tree (its vela_node.data): a window or a shell piece. It's
// the first field of their structs, so the result of vela_scene_at leads back
// to them.
enum vela_owner_kind {
    VELA_OWNER_VIEW,
    VELA_OWNER_LAYER, // struct vela_layer_surface (layer.h)
};

struct vela_owner {
    enum vela_owner_kind kind;
};

// Taskbars that can show a window's button: one per output.
#define VELA_TASKBAR_BUTTONS 8

#define VELA_VIEW_TITLE_MAX 1024
#define VELA_VIEW_APP_ID_MAX 512

struct vela_view {
    struct vela_owner owner; // first field: the tree's vela_node.data
    struct vela_discovery_role discovery;
    struct wl_list link; // vela_server.views, while mapped
    struct vela_server *server;
    struct wlr_xdg_toplevel *xdg; // one of the two
    struct wlr_xwayland_surface *x11;
    // The tree's origin: the surface's (not the geometry's, which can have a
    // shadow margin).
    struct vela_tree *tree;
    struct vela_surface_node *surface_node;

    bool mapped;
    // Its process is a system prompt program, unsandboxed (set at map,
    // vela_view_is_system_prompt): the name alone gives no special place.
    bool prompt_program;
    bool attention;
    bool x11_urgent;
    struct vela_output *taskbar_output;
    bool activated; // the active window (keyboard)
    bool maximized;
    bool fullscreen;
    bool stepped_back; // fullscreen, below a panel of another output (focus.c)
    bool minimized;
    // When Vela last restored it in fullscreen (CLOCK_MONOTONIC ns, 0: not
    // since its last restore): an X11 client's minimize request just after
    // is its stale state (xwayland.c).
    int64_t restored_fullscreen_ns;
    struct vela_snap snap; // where it is, if snapped (snap.h)
    // Snap group, like Windows 11: the windows arranged together with Snap
    // Assist; the taskbar shows them and brings them forward together. 0:
    // none. A window leaves by being moved away (or closed).
    uint32_t snap_group;
    // Virtual desktops (workspace.c): the window's, or all.
    int workspace;
    bool sticky;
    uint64_t map_serial; // opening order, for the taskbar
    struct wlr_fbox restore; // position and size before maximizing or snapping
    int restore_bar; // title height included in the saved X11 frame
    int restore_area_width, restore_area_height; // usable size when the free frame was saved
    uint32_t size_serial; // most recent XDG size request
    bool size_pending;
    int margin_x, margin_y; // client geometry origin at the last request or commit
    // Sanitized, UTF-8-valid, length-bounded copies of title and app_id/class
    // so oversized X11 strings cannot disconnect foreign-toplevel clients and
    // control characters cannot inject IPC or config lines.
    char title_clean[VELA_VIEW_TITLE_MAX + 1];
    char app_id_clean[VELA_VIEW_APP_ID_MAX + 1];

    // The output chosen for pre-map configures so moving the pointer before the
    // first buffer commits does not relocate the window onto another output.
    char initial_output_name[64];
    // The output it was moved away from because it was unplugged (empty: none)
    // and where it was there: when the output comes back, so does the window.
    char home_output[64];
    int home_x;
    int home_y;
    // Its taskbar buttons: one per taskbar (one per output), each in that
    // taskbar's surface coordinates (vela_view_minimize_target).
    struct {
        struct wlr_surface *surface;
        struct wlr_box box;
    } taskbar_buttons[VELA_TASKBAR_BUTTONS];

    // How the taskbar sees and commands this window (foreign-toplevel). It
    // exists only while the window is mapped, on any desktop.
    struct wlr_foreign_toplevel_handle_v1 *handle;
    // The same window in the ext-foreign-toplevel-list protocol: it has a
    // unique identifier and is used to capture its image (Alt+Tab). It exists
    // while the window is mapped.
    struct wlr_ext_foreign_toplevel_handle_v1 *ext_handle;
    // To capture its image (Alt+Tab previews): our renderer draws it alone.
    struct vela_window_capture *capture;
    // Vela's title bar (decoration.h), if the window uses it, and the app's
    // xdg-decoration request.
    struct vela_decoration *decoration;
    struct wlr_xdg_toplevel_decoration_v1 *xdg_decoration;

    // Open animation.
    bool animating;
    bool close_animated; // close snapshot already taken
    struct vela_tween open_tween;
    int open_frames;
    double target_x;
    double target_y;

    // X11: logical size asked of the app (0: its own), last geometry sent and
    // the one the app asked for before appearing (these two in root pixels).
    double x11_width;
    double x11_height;
    struct wlr_box x11_sent;
    struct wlr_box x11_initial;
    double x11_initial_density; // that of the output it opened on, for x11_initial
    // X11 pixels per logical unit: the scale of its output, where the root
    // is in pixels (x11_root.h, docs/renderer.md §3.9).
    double x11_density;
    // Wine's private X11 style reports window mode changes that some games
    // do not mirror to _NET_WM_STATE_FULLSCREEN (e.g. fullscreen popup -> captioned).
    uint32_t x11_wine_style;
    unsigned int x11_wine_style_cookie;
    bool x11_wine_style_known;
    bool x11_wine_style_pending;
    bool x11_wine_style_dirty;
    // Only a fullscreen exit initiated by a Wine style change arms re-entry.
    bool x11_wine_restore_fullscreen;
    int64_t x11_wine_exit_ns; // recent exit from a visible fullscreen popup, before withdrawal
    bool x11_no_title;
    int64_t x11_wine_title_ns; // Proton requested a title but kept the old popup style
    uint64_t x11_remap_workspace; // an X11 map sent by Vela, even if its focus grant expires
    // The _NET_WM_STATE the app set before mapping, read at its MapRequest.
    unsigned int x11_initial_state_cookie;
    bool x11_initial_state_pending;
    bool x11_start_fullscreen;
    bool x11_start_maximized;
    // Kernel-verified PID from X-Resource (XResQueryClientIds), immune to
    // client-spoofed _NET_WM_PID.
    pid_t x11_client_pid;
    unsigned int x11_client_pid_cookie;
    bool x11_client_pid_pending;
    bool x11_pending_activate;
    // Moved with the pointer on it: a request that Xwayland answers after it
    // has moved the window (vela_view_resync_x11_pointer).
    unsigned int x11_moved_cookie;
    bool x11_moved_pending;

    struct wl_listener map_request; // X11
    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener commit;
    struct wl_listener client_commit;
    struct wl_listener destroy;
    struct wl_listener request_move;
    struct wl_listener request_resize;
    struct wl_listener request_maximize;
    struct wl_listener request_fullscreen;
    struct wl_listener request_minimize;
    struct wl_listener request_window_menu;
    struct wl_listener set_title;
    struct wl_listener set_app_id;
    struct wl_listener set_parent;
    struct wl_listener new_popup;
    struct wl_listener decoration_mode;
    struct wl_listener decoration_destroy;
    // X11 only.
    struct wl_listener associate;
    struct wl_listener dissociate;
    struct wl_listener request_configure;
    struct wl_listener request_activate;
    struct wl_listener set_hints;
    struct wl_listener set_decorations;
    struct wl_listener set_override_redirect;
    struct wl_listener request_below;
    struct wl_listener request_skip_taskbar;
    // The taskbar's requests through the handle.
    struct wl_listener handle_activate;
    struct wl_listener handle_close;
    struct wl_listener handle_maximize;
    struct wl_listener handle_minimize;
    struct wl_listener handle_fullscreen;
    struct wl_listener handle_rectangle;
};

// The Wayland window protocols (xdg-shell, xdg-decoration, foreign-toplevel,
// xdg-activation) and the vela_server.views list.
void vela_views_init(struct vela_server *server);
void vela_views_finish(struct vela_server *server);
// Revoke existing window capture sources before hiding the desktop on lock.
void vela_views_revoke_capture_on_lock(struct vela_server *server);

// The active window (the one with the keyboard), or NULL.
struct vela_view *vela_views_focused(struct vela_server *server);
// A visible system dialog waiting for an answer, or NULL.
struct vela_view *vela_views_system_prompt(struct vela_server *server);

// -------------------------------------------------------------- geometry --

// The visible part, relative to the surface origin (Wayland apps can draw a
// shadow margin around it), Vela's bar included.
struct wlr_box vela_view_geometry(const struct vela_view *view);
// The window's visible frame (Vela's bar included), in global logical
// coordinates.
struct wlr_box vela_view_frame_box(struct vela_view *view);
// Keep subpixel positions and native X11 sizes through resize and restore.
struct wlr_fbox vela_view_exact_frame(struct vela_view *view);
struct wlr_box vela_round_frame(struct wlr_fbox frame);
struct wlr_fbox vela_view_fit_frame(
    const struct vela_view *view, const struct vela_output *output, struct wlr_fbox frame);
// Keep a grab area on screen after a move, restore or layout change.
void vela_view_ensure_reachable(struct vela_view *view);
// The output under the window's center, or the cursor's.
struct vela_output *vela_view_output(struct vela_view *view);
void vela_view_update_taskbar_output(struct vela_view *view);
void vela_view_set_attention(struct vela_view *view, bool on);
// Where it "goes" when minimized: its taskbar button.
struct wlr_box vela_view_minimize_target(struct vela_view *view);
// Save the floating frame before a snap, maximize or fullscreen transition.
void vela_view_save_restore(struct vela_view *view);
struct wlr_fbox vela_view_restore_box(struct vela_view *view);
void vela_view_restore_frame(struct vela_view *view, struct wlr_fbox frame);
// Whether the window shows an image of its frame's size. An X11 window's frame
// changes as soon as Vela asks, its image when the app redraws; a Wayland one's
// both with the app's commit, but a large image may still be uploading.
bool vela_view_image_fits(const struct vela_view *view);
// Height of Vela's title bar (logical), 0 if the window has none or is
// fullscreen.
int vela_view_title_bar_height(const struct vela_view *view);

// ---------------------------------------------------------------- states --

// animate: false when the window leaves maximized because it's being dragged
// (it already follows the cursor).
void vela_view_set_maximized(struct vela_view *view, bool on, bool animate);
void vela_view_set_maximized_on(struct vela_view *view, bool on, struct vela_output *output, bool animate);
// Like Windows 11: the window's current image morphs into the frame `to` it is
// about to take (maximize, snap and back), with corners if that frame has
// them. Call it before changing the window's state.
void vela_view_morph(struct vela_view *view, struct wlr_box to, bool corners);
void vela_view_set_fullscreen(struct vela_view *view, bool on);
// Like Windows: the window disappears, goes to the end of the Alt+Tab order
// and the keyboard moves to the next one.
void vela_view_set_minimized(struct vela_view *view, bool on);
// End of the restore animation: the real window shows again.
void vela_view_finish_restore(struct vela_view *view);
void vela_view_set_activated(struct vela_view *view, bool on); // for the app and for the taskbar
// Maximized, snapped or fullscreen: realigns it to its output.
void vela_view_keep_in_place(struct vela_view *view);
void vela_view_finish_open_animation(struct vela_view *view);
// The open animations at `now_ms` (the frame's time), retired at `wall_ms`:
// true while some remain.
bool vela_views_tick(struct vela_server *server, double now_ms, double wall_ms);
// Rounded corners and shadow (docs/renderer.md §8), like Windows 11: not when
// maximized, fullscreen or snapped, nor for apps that draw their own shadow
// and borders (margins outside the geometry, such as GTK).
void vela_view_update_shape(struct vela_view *view);
// Creates or removes Vela's bar as the window asks, or realigns it to the
// window.
void vela_view_update_decoration(struct vela_view *view);
void vela_view_refresh_decoration(struct vela_view *view);
// Off for windows that skip the taskbar (_NET_WM_STATE_SKIP_TASKBAR).
void vela_view_show_in_taskbar(struct vela_view *view, bool on);

// ------------------------------------------------------------ to the app --

struct wlr_surface *vela_view_surface(const struct vela_view *view); // NULL until X11 is associated
bool vela_view_configurable(const struct vela_view *view); // can already receive sizes and states
const char *vela_view_title(const struct vela_view *view); // never NULL
const char *vela_view_app_id(const struct vela_view *view); // never NULL (X11: the class)
void vela_view_sync_metadata(struct vela_view *view);
// Kills the processes owning every view matching `view`'s app_id (or `view`'s
// own process when its app_id is empty).
void vela_view_end_task(struct vela_server *server, struct vela_view *view);
// A system dialog waiting for an answer (keyring, administrator password,
// GnuPG PIN): it stays above normal windows.
bool vela_view_is_system_prompt(const struct vela_view *view);
// An X11 window that asked to stay below the others (_NET_WM_STATE_BELOW, such
// as the black backdrop Wine puts under a fullscreen game).
bool vela_view_stays_below(const struct vela_view *view);
// It goes back to the bottom of its layer, if it stays below.
void vela_view_keep_below(struct vela_view *view);
// Keep mapped XDG/XWayland transient descendants above a focused parent.
void vela_views_raise_transients(struct vela_view *view);
// Whether a mapped XDG/X11 transient belongs to an ancestor, even across layers.
bool vela_view_is_transient_of(struct vela_view *view, struct vela_view *ancestor);
// Whether `view`, a dialog of the fullscreen window `ancestor`, is on its output,
// or over one it belongs to that is, which it must stay above. Such a dialog is
// in the layer of that window.
bool vela_view_dialog_reaches(struct vela_view *view, struct vela_view *ancestor);
// Whether it is drawn above the "top" panels, the taskbar among them. Not the
// same as `fullscreen`: such a window steps back when another one or a panel
// comes forward, and a dialog of one in the foreground is above them too.
bool vela_view_covers_panels(const struct vela_view *view);
// Reconcile transient scene layers after fullscreen visual stacking changes.
void vela_views_sync_transient_layers(struct vela_server *server);
// Each dialog above the windows it belongs to that are in its layer. Not a
// fullscreen one of a window that isn't: in the background it goes below.
void vela_views_keep_transients_above(struct vela_server *server);
// Whether a dialog is in the wrong layer for where it is now.
bool vela_views_transients_misplaced(struct vela_server *server);
bool vela_view_resizable(const struct vela_view *view); // not if min = max
pid_t vela_view_pid(const struct vela_view *view); // the process (for "End task")
// Size of the whole frame (bar included); 0x0: the app chooses.
void vela_view_configure_size(struct vela_view *view, double width, double height);
void vela_view_send_maximized(struct vela_view *view, bool on);
void vela_view_send_tiled(struct vela_view *view, uint32_t edges);
void vela_view_close(struct vela_view *view);
// X11: apps must know where the window is on screen (to place their own
// menus). Called on every frame.
void vela_view_sync_x11(struct vela_view *view);
// The window moved and took the pointer along: Xwayland is told where the
// pointer is once it has moved the window too. Nothing for Wayland windows.
void vela_view_resync_x11_pointer(struct vela_view *view);

// ------------------------------------------------------- outputs and scene --

// An output's usable area changed: the maximized and snapped windows on it are
// rearranged.
void vela_views_usable_changed(struct vela_server *server, struct vela_output *output);
// A visible fullscreen app on that output (VRR "games").
bool vela_views_fullscreen_on(struct vela_server *server, struct vela_output *output);
struct vela_view *vela_views_front_fullscreen(struct vela_server *server, struct vela_output *output);
// Outputs plugged and unplugged: the windows of an output that goes away move
// to another, and come back when it does. "later": after everything has
// settled (an output that goes away leaves the layout before being destroyed),
// on the next loop iteration.
void vela_views_check_outputs_later(struct vela_server *server);
void vela_views_check_outputs(struct vela_server *server);
// The old output may have been replaced at the same layout coordinates.
void vela_view_rescue(struct vela_view *view, const char *from, int old_x, int old_y);
// Win+Shift+←/→: the window, with its dialogs, to the previous or next monitor
// from left to right, wrapping around. It stays fullscreen, maximized or
// snapped there; a floating one keeps its place relative to the monitor.
void vela_view_move_to_next_output(struct vela_view *view, bool forward);

// --------------------------------------------- for view.c and xwayland.c --

// The common life cycle: map, unmap, commit (view.c).
void vela_view_init(struct vela_view *view, struct vela_server *server);
// A nonzero desktop identity restores in the background without taking focus.
void vela_view_mapped(struct vela_view *view, uint64_t background_workspace);
void vela_view_unmapped(struct vela_view *view);
void vela_view_committed(struct vela_view *view);
void vela_view_destroy(struct vela_view *view);
void vela_view_title_changed(struct vela_view *view);
void vela_views_refresh_decoration_text(struct vela_server *server);
void vela_views_refresh_decoration_icons(struct vela_server *server);
void vela_view_app_id_changed(struct vela_view *view);
void vela_view_parent_changed(struct vela_view *view);
// X11 apps (xwayland.c).
void vela_xwayland_init(struct vela_server *server);
void vela_xwayland_finish(struct vela_server *server);
void vela_xwayland_sync(struct vela_server *server); // on every frame: X11 apps know where they are
void vela_xwayland_reload_cursor(struct vela_server *server);

#endif

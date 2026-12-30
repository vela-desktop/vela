// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SERVER_H
#define VELA_SERVER_H

// The compositor: Wayland display, backend, renderer, scene and everything
// that lives as long as the session. main.c creates it and destroys it at the
// end.
//
// The struct holds the global objects and pointers to the subsystems; each
// subsystem has its module, which creates and destroys it (server.c says in
// which order).

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>
#include <wlr/render/pass.h>
#include <wlr/util/box.h>

#include "discovery.h"
#include "process.h"
#include "scene/ready.h"
#include "shell.h"

struct vela_a11y;
struct vela_capture_watch;
struct vela_brightness;
struct vela_commands;
struct vela_icons;
struct vela_input;
struct vela_interaction;
struct vela_layer_surface;
struct vela_snapping;
struct vela_switcher;
struct vela_lock;
struct vela_text;
struct vela_output;
struct vela_output_previews;
struct vela_renderer;
struct vela_client_policy;
struct vela_scene;
struct vela_tree;
struct vela_view;
struct vela_wine_recovery;
struct vela_vulkan;
struct vela_workspaces;
struct vela_x11_root;
struct wlr_allocator;
struct wlr_compositor;
struct wlr_ext_foreign_toplevel_list_v1;
struct wlr_ext_image_copy_capture_manager_v1;
struct wlr_foreign_toplevel_manager_v1;
struct wlr_xdg_output_manager_v1;
struct wlr_xdg_shell;
struct wlr_xwayland;
struct wlr_backend;
struct wlr_cursor;
struct wlr_output_layout;
struct vela_test_input_devices;
struct wlr_renderer;
struct wlr_seat;
struct wlr_layer_shell_v1;
struct wlr_output_manager_v1;
struct wlr_session;
struct wlr_xcursor_manager;

// The scene layers, bottom to top. Creation order is stacking order.
struct vela_layers {
    struct vela_tree *background;
    struct vela_tree *bottom;
    struct vela_tree *windows;
    // The windows of the desktop being left, while they slide away: above the
    // windows and below the panels.
    struct vela_tree *windows_out;
    struct vela_tree *top;
    // The fullscreen windows in the foreground of their output, and their
    // dialogs. One steps back to `windows` when another window or a panel with
    // the keyboard comes forward there (vela_fullscreen_restack).
    struct vela_tree *fullscreen;
    struct vela_tree *x11_popups; // menus and tooltips of X11 apps
    struct vela_tree *overlay;
    struct vela_tree *drag; // the icon of what's being dragged between apps
    struct vela_tree *lock; // lock screen, above everything
};

// Where an output was last time (view.c: windows go back to their output when
// it comes back).
struct vela_seen_output {
    char name[64];
    struct wlr_box box;
};

// What the pointer does: nothing special, moving or resizing a window.
enum vela_cursor_mode {
    VELA_CURSOR_PASSTHROUGH,
    VELA_CURSOR_MOVE,
    VELA_CURSOR_RESIZE,
};

// A panel may receive several releases before it can request a token.
// Bound the history even with several touchscreens on the same seat.
#define VELA_MAX_TOUCH_GRANTS 16
struct vela_touch_grant {
    uint32_t serial;
    int64_t released_ns;
};

struct vela_server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wl_event_source *redraw_signal;
    struct wl_event_source *interrupt_signal;
    struct wl_event_source *terminate_signal;
    struct wlr_backend *backend;
    struct wlr_session *session; // only in the real session (DRM): VT switching
    // Vela's renderer (docs/renderer.md): our own Vulkan device, the renderer
    // (also a wlr_renderer for wlroots) and the GBM allocator for output,
    // cursor and capture buffers.
    struct vela_vulkan *vulkan;
    struct vela_renderer *renderer; // belongs to wlroots: see vela_server_destroy
    struct wlr_renderer *wlr_renderer; // the same, as wlroots sees it
    struct wlr_allocator *allocator;
    struct wlr_allocator *cursor_allocator; // optional dedicated DRM cursor BOs
    struct wlr_output_layout *output_layout;
    struct vela_scene *scene;
    struct wl_list outputs; // vela_output.link
    bool lid_closed;
    struct wl_event_source *lid_update;
    // Variable refresh rate (VRR): 0 never, 1 with a fullscreen app (games), 2
    // always. vela.conf "variable-refresh".
    int vrr_mode;
    bool nested; // inside another session (Wayland or X11 window)
    bool unsupported_gpu; // renderer initialization failed; supervisor must not retry
    bool init_device_lost; // Vulkan context could not be created after a device loss
    bool supervised; // socket was handed over by supervisor; it owns the final stop hook
    int wayland_listener_fd; // supervised only, borrowed from wl_display until its destruction
    char socket_name[64]; // our WAYLAND_DISPLAY
    // Exact XDG_RUNTIME_DIR inode inherited from the supervisor; -1 when
    // running nested/headless without supervision.
    int runtime_dir_fd;
    // Lock state shared with the supervisor (lock_state.h); NULL when not
    // supervised, or started by an older supervisor.
    struct vela_lock_state *lock_state;

    struct vela_layers layers;
    struct wlr_layer_shell_v1 *layer_shell;
    struct vela_discovery discovery;
    struct wl_list layer_surfaces; // vela_layer_surface.link (layer.h)
    struct wl_listener new_layer_surface;
    struct wlr_seat *seat;
    struct wlr_cursor *cursor;
    struct wlr_xcursor_manager *cursor_manager;
    enum vela_cursor_mode cursor_mode;
    struct vela_input *input; // devices, keyboards, gestures (input.h)
    struct vela_a11y *a11y; // night light, filters, magnifier, sticky keys (a11y.h)
    struct vela_lock *lock; // screen lock and inactivity (lock.h)
    struct vela_power *power;
    struct vela_sleep *sleep;
    // Locked (ext-session-lock-v1): only the lock program shows.
    bool locked;

    // The theme chosen in Settings ("Choose your mode"), sent by the shell:
    // light shell (acrylic tint) and light apps (title bars), and the accent
    // (the snap preview; sRGB, opaque).
    bool light_shell;
    bool light_apps;
    struct wlr_render_color accent;
    // The title bars' Mica colors, active and inactive (docs/renderer.md
    // §9.4): computed by the shell from the wallpaper, in the apps' mode, as
    // Vela's apps compute their content's. Without them the bars keep their
    // base grays. The version changes with them and with the theme: title
    // bars redraw.
    bool has_mica;
    struct wlr_render_color mica_active;
    struct wlr_render_color mica_inactive;
    uint32_t look_version;
    // Title bar text and icons, loaded on first use (decoration.c);
    // text_loaded: tried, even if there is no font.
    struct vela_text *text;
    bool text_loaded;
    // test-title-line-box (functional tests only): titles drawn as they were
    // before their ink was kept, the line box and a column (decoration.c).
    bool test_title_line_box;
    // test-output add WxH NAME (functional tests only): the name the next
    // headless output takes, before it is announced (docs/touch.md §10).
    char test_output_name[64];
    // test-touch and test-pen devices (test_input.h).
    struct vela_test_input_devices *test_input;
    struct vela_icons *icons;
    struct wl_list snapshot_animations; // the snapshot animations (snapshot.h)
    // In vela_server_animate's ticks: the frames they ask for are the
    // animations', one per vblank (output.c), not those of a change.
    bool ticking;

    // The windows (view.h): in order of recent use, the first is the active
    // one; the protocols that bring them.
    struct wl_list views; // vela_view.link
    struct wlr_compositor *compositor;
    struct wlr_xdg_shell *xdg_shell;
    struct wlr_foreign_toplevel_manager_v1 *foreign_toplevels;
    struct wlr_ext_foreign_toplevel_list_v1 *ext_toplevels;
    struct wlr_ext_image_copy_capture_manager_v1 *copy_capture; // (view.c)
    // Who captures the screen or a window (capture_watch.h).
    struct vela_capture_watch *capture_watch;
    struct wl_listener new_toplevel;
    struct wl_listener set_window_icon;
    struct wl_list icon_clients; // privileged vela_toplevel_icon_v1 resources
    size_t window_icon_bytes; // including pending and cached commits
    struct wl_listener new_capture_request;
    struct wl_listener new_decoration;
    struct wlr_xdg_activation_v1 *activation;
    struct wl_protocol_logger *activation_logger;
    struct wl_listener new_activation_token;
    struct wl_listener request_activation;
    // vela_activation_grant_x11(): the process, 0 when there is none, and
    // when it ends (vela_now_ns).
    pid_t x11_grant_pid;
    int64_t x11_grant_until;
    struct vela_touch_grant touch_grants[VELA_MAX_TOUCH_GRANTS];
    int touch_grant_count;
    struct wl_listener touch_grant_destroy;
    struct wlr_xwayland *xwayland; // NULL without Xwayland
    struct wl_listener xwayland_ready;
    struct wl_listener xwayland_new_surface;
    struct wl_listener xwayland_shell_surface;
    uint32_t xwayland_wake_atom; // the root property that wakes the X window manager (xwayland.c)
    uint32_t xwayland_wine_style_atom; // _WINE_HWND_STYLE, interned on Xwayland ready
    uint32_t xwayland_icon_atom; // _NET_WM_ICON
    struct wl_list xwayland_icons; // vela_view.x11_icon_link, in request order
    struct vela_view *xwayland_icon_view; // NULL if the pending reply was cancelled
    unsigned int xwayland_icon_cookie;
    bool xwayland_icon_pending;
    uint8_t xwayland_xres_opcode; // X-Resource major opcode for kernel-verified X11 client PIDs
    // _NET_WM_STATE and its FULLSCREEN, MAXIMIZED_VERT and MAXIMIZED_HORZ, for
    // the state an app sets before mapping (xwayland.c)
    uint32_t xwayland_state_atoms[4];
    struct wl_event_source *xwayland_property_timer; // non-blocking property reply polling
    struct vela_wine_recovery *wine_recovery; // a foreground game withdrawn during fullscreen exit
    // Paces the X11 windows that no output paces, while they ask for frames
    // (xwayland.c); armed: a tick is due.
    struct wl_event_source *xwayland_hidden_timer;
    bool xwayland_hidden_armed;
    // The outputs as Xwayland sees them, in pixels (x11_root.h).
    struct vela_x11_root *x11_root;
    int xwayland_dpi; // the Xft.dpi published (xwayland.c), 0: none yet
    // The pointer published with it (Xcursor.theme, Xcursor.size in the
    // root's pixels), 0: none yet.
    char xwayland_cursor_theme[256];
    int xwayland_cursor_pixels;
    // Reading the root's RESOURCE_MANAGER after a change (xwayland.c).
    unsigned int xwayland_resources_cookie;
    bool xwayland_resources_pending;
    struct wlr_xdg_output_manager_v1 *xdg_outputs;
    struct wl_event_source *output_check;
    struct vela_seen_output *seen_outputs;
    int seen_output_count;
    // The window the pointer is moving or resizing (cursor_mode), or NULL.
    struct vela_view *grabbed;
    struct vela_workspaces *workspaces; // virtual desktops (workspace.h)
    // The keyboard for shell pieces (focus.h): the one that has it and the one
    // it returns to when the one above closes.
    struct vela_layer_surface *focused_layer;
    struct vela_layer_surface *previous_layer;
    // The last overlay, not modal, that asked for the keyboard while nobody
    // could have it (modal_hold): it gets it before previous_layer, which stays.
    struct vela_layer_surface *deferred_layer;
    // The client whose modal dialog went with its output (focus.h,
    // vela_focus_modal_hold). NULL: none.
    struct wl_client *modal_hold;
    struct wl_listener modal_hold_gone;
    struct wl_event_source *modal_hold_timer;
    bool modal_hold_due; // the limit passed: only the grace is left
    // Super tap: show the taskbar before Qt finishes mapping Start. A bounded
    // timer restores fullscreen if no panel ever arrives.
    bool start_preview;
    struct wl_event_source *start_preview_timer;
    struct vela_interaction *interaction; // the pointer on windows (interact.h)
    struct vela_switcher *switcher; // Alt+Tab (switcher.h)
    struct vela_snapping *snapping; // preview, assist, snap layouts (snap.h)

    // App commits held until their GPU has finished (§7.3).
    struct vela_ready ready;
    struct vela_child shell; // the launched and supervised shell (shell.h)
    struct vela_shell_recovery shell_recovery;
    struct vela_recovery_panel *recovery_panel;
    struct vela_child polkit_agent; // the polkit agent (polkit.h)
    struct vela_child bluetooth; // vela-bluetooth (bluetooth.h)
    struct vela_child updates; // vela-update-daemon (updates.h)
    struct vela_brightness *brightness; // every output's brightness (brightness.h)
    struct vela_commands *commands; // the command socket (command.h)
    // Which globals each client may bind (client_policy.h).
    struct vela_client_policy *client_policy;
    // wlr-output-management (output_manager.h).
    struct wlr_output_manager_v1 *output_manager;
    struct vela_output_previews *output_previews;
    struct wl_event_source *output_rearrange;
    struct wl_event_source *output_fallback;
    int output_fallback_attempts;
    struct wl_listener output_manager_apply;
    struct wl_listener output_manager_test;
    struct wl_listener new_output;
    struct wl_listener layout_change;
};

// Creates the display, backend, renderer and protocols. NULL if something
// essential is missing (the reason is already in the log).
struct vela_server *vela_server_create(bool *unsupported_gpu, bool *device_lost);

// Opens the Wayland socket, starts the backend and launches `startup_command`
// (the shell, relaunched when it fails; NULL or empty: nothing). Returns
// zero on success or the exit status to report to the supervisor.
int vela_server_start(struct vela_server *server, const char *startup_command);

// The event loop, until exit.
void vela_server_run(struct vela_server *server);
void vela_server_quit(struct vela_server *server);

// Closes the clients and frees everything.
void vela_server_destroy(struct vela_server *server);


// An output goes away: panels closed, previews and magnifier off, the lock no
// longer waits for its frame.
void vela_server_output_destroyed(struct vela_server *server, struct vela_output *output);

// Before every frame: animations show the moment the frame will become light
// (docs/renderer.md §4.2), and retire on the wall clock.
void vela_server_animate(struct vela_server *server, int64_t present_ns);

// On every delivered frame (the lock waits for black on every output).
void vela_server_output_rendered(struct vela_server *server, struct vela_output *output);

// A frame on every output (something animates or changed).
void vela_server_schedule_frames(struct vela_server *server);



#endif

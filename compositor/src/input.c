// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "input.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "workspace.h"
#include "view.h"
#include "layer.h"
#include "focus.h"
#include "switcher.h"
#include "lock.h"
#include "power.h"
#include "interact.h"
#include "config.h"
#include "cursor_config.h"
#include "kde_config.h"
#include "keyboard.h"
#include "output.h"
#include "nested.h"
#include "output_manager.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "shell.h"
#include "snap.h"
#include "custom.h"
#include "super_numbers.h"
#include "test_input.h"
#include "touch.h"
#include "util.h"

#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/config.h>
#include <wlr/backend/wayland.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_shortcuts_inhibit_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <xkbcommon/xkbcommon.h>

#if WLR_HAS_LIBINPUT_BACKEND
#include <libinput.h>
#include <wlr/backend/libinput.h>
#include <wlr/types/wlr_switch.h>
#ifdef VELA_HAVE_UDEV
#include <libudev.h>
#endif
#ifdef VELA_HAVE_LOGIND
#include <systemd/sd-bus.h>
#endif
#endif

// How far to move for a gesture to count, in touchpad units or in
// displayed logical pixels on a touchscreen.
#define SWIPE_THRESHOLD 90.0
// "Switch app": one step per this much movement.
#define APP_STEP 140.0

// The pointer as chosen in Settings (or in KDE), from kcminputrc
// (cursor_config.h), kept in `chosen`. XCURSOR_* are the session's: Vela
// never changes them in its own environment, so they stay the fallbacks.
static struct wlr_xcursor_manager *configured_cursor_manager(struct vela_cursor_config *chosen)
{
    char **files = NULL;
    const int count = vela_kde_config_files(
        &files, "kcminputrc", getenv("XDG_CONFIG_HOME"), getenv("HOME"), getenv("XDG_CONFIG_DIRS"));
    vela_cursor_config_resolve(
        chosen, (const char *const *)files, count, getenv("XCURSOR_THEME"), getenv("XCURSOR_SIZE"));
    vela_kde_files_free(files, count);
    const char *theme = chosen->theme[0] ? chosen->theme : NULL;
    const uint32_t size = (uint32_t)chosen->size;
    wlr_log(WLR_INFO, "Cursor: %s at %u", theme ? theme : "default", size);
    return VELA_MUST(wlr_xcursor_manager_create(theme, size));
}

// A mouse or a touchpad.
struct vela_pointer {
    struct wl_list link; // vela_input.pointers
    struct vela_input *input;
    struct wlr_input_device *device;
    bool touchpad;
    struct wl_listener destroy;
};

// A live constraint: when it goes away it must not stay the active one.
struct vela_constraint {
    struct vela_input *input;
    struct wlr_pointer_constraint_v1 *wlr;
    struct wl_listener destroy;
};

// -------------------------------------------------------------- settings --

#if WLR_HAS_LIBINPUT_BACKEND
// Like the Windows pointer: 1-20, 10 in the middle; libinput goes from -1 to
// 1.
static double speed_setting(const struct vela_config *settings, const char *key)
{
    int value = vela_clamp(atoi(vela_config_get(settings, key, "10")), 1, 20);
    return (value - 10) / 10.0;
}

static bool mouse_present(const struct vela_input *input)
{
    const struct vela_pointer *pointer;
    wl_list_for_each (pointer, &input->pointers, link) {
        if (!pointer->touchpad && wlr_input_device_is_libinput(pointer->device)) {
            return true;
        }
    }
    return false;
}
#endif

static void configure_pointer(struct vela_pointer *pointer, const struct vela_config *settings)
{
#if WLR_HAS_LIBINPUT_BACKEND
    if (!wlr_input_device_is_libinput(pointer->device)) {
        return; // such as the nested backend: the pointer belongs to the host system
    }
    struct libinput_device *handle = wlr_libinput_get_device_handle(pointer->device);

    // The primary button (for the touchpad too, like Windows).
    if (libinput_device_config_left_handed_is_available(handle)) {
        libinput_device_config_left_handed_set(handle,
            strcmp(vela_config_get(settings, "mouse-primary-button", ""), "right") == 0);
    }
    if (!pointer->touchpad) {
        if (libinput_device_config_accel_is_available(handle)) {
            libinput_device_config_accel_set_speed(handle, speed_setting(settings, "mouse-speed"));
            libinput_device_config_accel_set_profile(handle, vela_config_flag(settings, "mouse-precision", true)
                    ? LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE
                    : LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT);
        }
        return;
    }

    // Touchpad: off, or off only while there is also a mouse.
    bool enabled = vela_config_flag(settings, "touchpad", true);
    bool with_mouse = vela_config_flag(settings, "touchpad-with-mouse", true);
    libinput_device_config_send_events_set_mode(handle,
        !enabled || (!with_mouse && mouse_present(pointer->input)) ? LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
                                                                   : LIBINPUT_CONFIG_SEND_EVENTS_ENABLED);
    if (libinput_device_config_accel_is_available(handle)) {
        libinput_device_config_accel_set_speed(handle, speed_setting(settings, "touchpad-speed"));
    }
    bool tap = vela_config_flag(settings, "touchpad-tap", true);
    libinput_device_config_tap_set_enabled(handle, tap ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
    libinput_device_config_tap_set_drag_enabled(handle,
        tap ? LIBINPUT_CONFIG_DRAG_ENABLED : LIBINPUT_CONFIG_DRAG_DISABLED);
    // Two fingers: right button, three: middle (like Windows).
    libinput_device_config_tap_set_button_map(handle, LIBINPUT_CONFIG_TAP_MAP_LRM);
    if (libinput_device_config_dwt_is_available(handle)) {
        libinput_device_config_dwt_set_enabled(handle, LIBINPUT_CONFIG_DWT_ENABLED);
    }
    if (libinput_device_config_scroll_has_natural_scroll(handle)) {
        // "Down motion scrolls up", like Windows.
        bool natural = vela_config_flag(settings, "touchpad-natural-scroll", true);
        const char *env = getenv("VELA_NATURAL_SCROLL");
        if (env && *env) {
            natural = strcmp(env, "0") != 0;
        }
        libinput_device_config_scroll_set_natural_scroll_enabled(handle, natural);
    }
    // Touchpad buttons: a two-finger click is the right button (clickfinger),
    // where the touchpad has no painted zones.
    if (libinput_device_config_click_get_methods(handle) & LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER) {
        libinput_device_config_click_set_method(handle, LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER);
    }
    wlr_log(WLR_INFO, "Touchpad configured: %s%s", libinput_device_get_name(handle),
        libinput_device_config_send_events_get_mode(handle) == LIBINPUT_CONFIG_SEND_EVENTS_DISABLED ? " (off)" : "");
#else
    (void)pointer;
    (void)settings;
#endif
}

// Mouse and touchpad from vela.conf, to all devices.
static void load_pointer_settings(struct vela_input *input)
{
    struct vela_config settings;
    vela_config_read(&settings);
    input->wheel_factor = vela_clamp(atoi(vela_config_get(&settings, "mouse-scroll-lines", "3")), 1, 20) / 3.0;
    input->three_fingers =
        vela_swipe_parse(vela_config_get(&settings, "touchpad-three-fingers", "app"), VELA_SWIPE_OTHER);
    input->four_fingers =
        vela_swipe_parse(vela_config_get(&settings, "touchpad-four-fingers", "desktop"), VELA_SWIPE_OTHER);
    struct vela_pointer *pointer;
    wl_list_for_each (pointer, &input->pointers, link) {
        configure_pointer(pointer, &settings);
    }
    vela_config_finish(&settings);
}

static void load_super_numbers(struct vela_input *input, const struct vela_config *settings)
{
    const char *mode = vela_config_get(settings, "super-number-keys", "apps");
    input->super_numbers = vela_super_numbers_parse(mode);
    vela_input_hide_super_hints(input);
}

// shortcuts.conf's combinations; a line that doesn't parse is skipped, with
// a warning (docs/keyboard.md §9.4). Without the file, or one that can't be
// opened (the shell couldn't read it either), there are none; a read that
// fails halfway keeps the ones loaded before.
static void load_custom_shortcuts(struct vela_input *input)
{
    char path[4096];
    bool missing = !vela_custom_path(path, sizeof(path));
    FILE *file = missing ? NULL : vela_config_open(path, &missing);
    if (!file) {
        if (!missing) {
            wlr_log(WLR_ERROR, "Custom shortcuts: %s can't be read", path);
        }
        free(input->custom);
        input->custom = NULL;
        input->custom_count = 0;
        input->custom_capacity = 0;
        return;
    }
    struct vela_custom_shortcut *custom = NULL;
    size_t count = 0;
    size_t capacity_items = 0;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length = 0;
    int number = 0;
    int read = 0;
    while ((read = vela_read_line(file, &line, &capacity, &length)) > 0) {
        ++number;
        while (length > 0 && line[length - 1] == '\n') {
            line[--length] = '\0';
        }
        if (length == 0 || line[0] == '#') {
            continue;
        }
        struct vela_custom_line parsed;
        struct vela_custom_shortcut shortcut;
        if (!vela_custom_line_parse(line, (size_t)length, &parsed)
            || !vela_combo_format(&parsed.combo, shortcut.text, sizeof(shortcut.text))) {
            wlr_log(WLR_ERROR, "Custom shortcuts: line %d of %s skipped", number, path);
            continue;
        }
        if (count >= VELA_CUSTOM_MAX) {
            wlr_log(WLR_ERROR, "Custom shortcuts: more than %d, the others are ignored", VELA_CUSTOM_MAX);
            break;
        }
        shortcut.combo = parsed.combo;
        custom = vela_grow(custom, &capacity_items, count + 1, sizeof(*custom));
        custom[count++] = shortcut;
    }
    free(line);
    fclose(file);
    if (read < 0) {
        wlr_log(WLR_ERROR, "Custom shortcuts: reading %s failed, the previous ones stay", path);
        free(custom);
        return;
    }
    free(input->custom);
    input->custom = custom;
    input->custom_count = count;
    input->custom_capacity = capacity_items;
}

// Num Lock at startup, the Caps Lock display and Win alone (docs/keyboard.md
// §7, §8.3, §10).
static void load_keyboard_choices(struct vela_input *input, const struct vela_config *settings)
{
    const enum vela_numlock mode = vela_numlock_parse(vela_config_get(settings, "numlock", "off"));
    if (input->numlock != mode) {
        input->numlock = mode;
        input->numlock_unsaved = mode == VELA_NUMLOCK_LAST && input->locks_known;
        vela_keyboard_save_numlock(input);
    }
    input->caps_lock_osd = vela_config_flag(settings, "caps-lock-osd", true);
    input->super_opens_start = vela_config_flag(settings, "super-opens-start", true);
}

void vela_input_hide_super_hints(struct vela_input *input)
{
    if (input->super_timer) {
        wl_event_source_timer_update(input->super_timer, 0);
    }
    if (input->super_hints_visible) {
        vela_shell_send(input->server, "super-hints-hidden");
        input->super_hints_visible = false;
    }
}

void vela_input_reload(struct vela_input *input)
{
    struct vela_config settings;
    vela_config_read(&settings);
    struct vela_keyboard *keyboard;
    wl_list_for_each (keyboard, &input->keyboards, link) {
        vela_keyboard_apply_settings(keyboard, &settings);
    }
    load_super_numbers(input, &settings);
    load_keyboard_choices(input, &settings);
    load_custom_shortcuts(input);
    vela_touch_reload(input->touch, &settings);
    vela_config_finish(&settings);
    load_pointer_settings(input);
}

bool vela_input_has_touchpad(const struct vela_input *input)
{
    const struct vela_pointer *pointer;
    wl_list_for_each (pointer, &input->pointers, link) {
        if (pointer->touchpad) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- devices --

static void pointer_destroy(struct vela_pointer *pointer)
{
    wl_list_remove(&pointer->link);
    wl_list_remove(&pointer->destroy.link);
    free(pointer);
}

static void finish_touchpad_swipe(struct vela_input *input, uint32_t time_msec, bool cancelled);

static void handle_pointer_destroy(struct wl_listener *listener, void *data)
{
    struct vela_pointer *pointer = wl_container_of(listener, pointer, destroy);
    struct vela_input *input = pointer->input;
    if (pointer->device == input->swipe_device) {
        finish_touchpad_swipe(input, (uint32_t)(vela_now_ns() / VELA_NS_PER_MS), true);
    }
    pointer_destroy(pointer);
    load_pointer_settings(input); // one mouse less: the touchpad may turn back on
}

static void add_pointer(struct vela_input *input, struct wlr_input_device *device)
{
    struct vela_pointer *pointer = VELA_NEW(struct vela_pointer);
    pointer->input = input;
    pointer->device = device;
#if WLR_HAS_LIBINPUT_BACKEND
    if (wlr_input_device_is_libinput(device)) {
        pointer->touchpad = libinput_device_config_tap_get_finger_count(wlr_libinput_get_device_handle(device)) > 0;
    }
#endif
    vela_listen(&device->events.destroy, &pointer->destroy, handle_pointer_destroy);
    wl_list_insert(input->pointers.prev, &pointer->link);
    load_pointer_settings(input);
}

#if WLR_HAS_LIBINPUT_BACKEND
struct vela_lid_switch {
    struct vela_server *server;
    struct wl_list link;
    struct wl_listener toggle, destroy;
};

static void lid_switch_destroy(struct vela_lid_switch *lid)
{
    wl_list_remove(&lid->toggle.link);
    wl_list_remove(&lid->destroy.link);
    wl_list_remove(&lid->link);
    free(lid);
}

static void handle_lid_switch_destroy(struct wl_listener *listener, void *data)
{
    struct vela_lid_switch *lid = wl_container_of(listener, lid, destroy);
    lid_switch_destroy(lid);
}

static void set_lid_closed(struct vela_server *server, bool closed)
{
    bool opened = server->lid_closed && !closed;
    server->lid_closed = closed;
    vela_power_sleep_changed(server);
    vela_output_manager_schedule_lid_update(server);
    if (opened) {
        vela_lock_note_activity(server->lock);
    }
}

static void lid_switch_toggle(struct wl_listener *listener, void *data)
{
    struct vela_lid_switch *lid = wl_container_of(listener, lid, toggle);
    const struct wlr_switch_toggle_event *event = data;
    if (event->switch_type == WLR_SWITCH_TYPE_LID) {
        // logind handles suspend and signals the shell to lock before sleeping.
        set_lid_closed(lid->server, event->switch_state == WLR_SWITCH_STATE_ON);
    }
}

static void add_lid_switch(struct vela_input *input, struct wlr_input_device *device)
{
    struct vela_server *server = input->server;
    if (!server->session || !wlr_input_device_is_libinput(device)
        || libinput_device_switch_has_switch(wlr_libinput_get_device_handle(device), LIBINPUT_SWITCH_LID) <= 0) {
        return;
    }
    struct vela_lid_switch *lid = VELA_NEW(struct vela_lid_switch);
    lid->server = server;
    wl_list_insert(&input->lid_switches, &lid->link);
    vela_listen(&wlr_switch_from_input_device(device)->events.toggle, &lid->toggle, lid_switch_toggle);
    vela_listen(&device->events.destroy, &lid->destroy, handle_lid_switch_destroy);

#ifdef VELA_HAVE_LOGIND
    // Read the current level at startup and when libinput reopens the seat.
    // Subsequent changes arrive as switch events, independently of logind.
    sd_bus *bus = NULL;
    if (sd_bus_open_system(&bus) >= 0) {
        int closed = 0;
        sd_bus_set_method_call_timeout(bus, 200000);
        if (sd_bus_get_property_trivial(bus, "org.freedesktop.login1", "/org/freedesktop/login1",
                "org.freedesktop.login1.Manager", "LidClosed", NULL, 'b', &closed)
            >= 0) {
            set_lid_closed(server, closed);
        }
        sd_bus_unref(bus);
    }
#endif
}
#endif

// udev marks the device as built in (docs/touch.md §5.2): systemd sets
// ID_INTEGRATION=internal for I²C, SPI and platform devices and for USB
// devices on a fixed port. The bus alone doesn't tell: many built-in
// touchscreens are USB.
static bool device_builtin(struct wlr_input_device *device)
{
#if WLR_HAS_LIBINPUT_BACKEND && defined(VELA_HAVE_UDEV)
    if (!wlr_input_device_is_libinput(device)) {
        return false;
    }
    struct udev_device *udev = libinput_device_get_udev_device(wlr_libinput_get_device_handle(device));
    if (!udev) {
        return false;
    }
    const char *integration = udev_device_get_property_value(udev, "ID_INTEGRATION");
    bool builtin = integration && strcmp(integration, "internal") == 0;
    udev_device_unref(udev);
    return builtin;
#else
    (void)device;
    return false;
#endif
}

void vela_input_update_capabilities(struct vela_input *input)
{
    // Keep the keyboard across unplug/replug (keyboard.c). Dropping this
    // capability on a touch hotplug would also dismiss the focused panel.
    struct wlr_seat *seat = input->server->seat;
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER | (seat->capabilities & WL_SEAT_CAPABILITY_KEYBOARD);
    if (vela_touch_has_touchscreen(input->touch)) {
        caps |= WL_SEAT_CAPABILITY_TOUCH;
        // Qt panels need wl_keyboard.leave when a tap moves focus. With
        // no keyboard object wlroots would skip the initial enter for
        // clients already focused when the touchscreen is plugged in.
        if (wl_list_empty(&input->keyboards) && !input->focus_keyboard) {
            static const struct wlr_keyboard_impl impl = { .name = "Vela focus" };
            input->focus_keyboard = VELA_NEW(struct wlr_keyboard);
            wlr_keyboard_init(input->focus_keyboard, &impl, impl.name);
        }
    }
    if (wl_list_empty(&input->keyboards) && input->focus_keyboard) {
        wlr_seat_set_keyboard(seat, input->focus_keyboard);
    }
    if (wlr_seat_get_keyboard(seat)) {
        caps |= WL_SEAT_CAPABILITY_KEYBOARD;
    }
    wlr_seat_set_capabilities(seat, caps);
}

static void add_device(struct vela_input *input, struct wlr_input_device *device)
{
    struct vela_server *server = input->server;
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD:
        vela_keyboard_create(input, wlr_keyboard_from_input_device(device));
        break;
    case WLR_INPUT_DEVICE_POINTER:
        add_pointer(input, device);
        wlr_cursor_attach_input_device(server->cursor, device);
        break;
    case WLR_INPUT_DEVICE_TOUCH:
    case WLR_INPUT_DEVICE_TABLET: vela_touch_add_device(input->touch, device, device_builtin(device)); break;
#if WLR_HAS_LIBINPUT_BACKEND
    case WLR_INPUT_DEVICE_SWITCH: add_lid_switch(input, device); break;
#endif
    default:
        break;
    }
    vela_input_update_capabilities(input);
}

void vela_input_add_test_device(struct vela_input *input, struct wlr_input_device *device, bool builtin)
{
    vela_touch_add_device(input->touch, device, builtin);
    vela_input_update_capabilities(input);
}

static void handle_new_input(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, new_input);
    add_device(input, data);
}

static void handle_new_virtual_pointer(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, new_virtual_pointer);
    struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
    add_device(input, &event->new_pointer->pointer.base);
}

static void handle_new_virtual_keyboard(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, new_virtual_keyboard);
    struct wlr_virtual_keyboard_v1 *keyboard = data;
    add_device(input, &keyboard->keyboard.base);
}

// --------------------------------------------------- pointer constraints --

static void apply_constraint_hint(struct vela_input *input, struct wlr_pointer_constraint_v1 *constraint)
{
    struct wlr_seat *seat = input->server->seat;
    struct wlr_cursor *cursor = input->server->cursor;
    if (constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED && constraint->current.cursor_hint.enabled
        && seat->pointer_state.focused_surface == constraint->surface) {
        double density = vela_surface_density(constraint->surface);
        double origin_x = cursor->x - seat->pointer_state.sx / density;
        double origin_y = cursor->y - seat->pointer_state.sy / density;
        wlr_cursor_warp(cursor, NULL, origin_x + constraint->current.cursor_hint.x / density,
            origin_y + constraint->current.cursor_hint.y / density);
    }
}

static void handle_constraint_destroy(struct wl_listener *listener, void *data)
{
    struct vela_constraint *constraint = wl_container_of(listener, constraint, destroy);
    if (constraint->input->active_constraint == constraint->wlr) {
        apply_constraint_hint(constraint->input, constraint->wlr);
        constraint->input->active_constraint = NULL;
        // The app let go of the pointer, maybe with a window opened over it
        // meanwhile: it goes to what is under it (vela_interact_rebase()).
        vela_scene_changed(constraint->input->server->scene);
    }
    wl_list_remove(&constraint->destroy.link);
    free(constraint);
}

static void handle_new_constraint(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, new_constraint);
    struct wlr_pointer_constraint_v1 *wlr = data;
    struct vela_constraint *constraint = VELA_NEW(struct vela_constraint);
    constraint->input = input;
    constraint->wlr = wlr;
    vela_listen(&wlr->events.destroy, &constraint->destroy, handle_constraint_destroy);
    // An implicit grab keeps focus for the release even after a desktop
    // change. Only activate a new constraint on an actual pointer target.
    // Otherwise the next normal enter can still activate it.
    struct vela_server *server = input->server;
    if (server->seat->pointer_state.focused_surface == wlr->surface
        && vela_scene_at(server->scene, server->cursor->x, server->cursor->y).surface == wlr->surface) {
        vela_input_constrain(input, wlr->surface);
    }
}

void vela_input_constrain(struct vela_input *input, struct wlr_surface *surface)
{
    struct wlr_seat *seat = input->server->seat;
    struct wlr_pointer_constraint_v1 *constraint
        = surface ? wlr_pointer_constraints_v1_constraint_for_surface(input->pointer_constraints, surface, seat) : NULL;
    if (constraint == input->active_constraint) {
        return;
    }
    struct wlr_pointer_constraint_v1 *previous = input->active_constraint;
    if (previous) {
        // Unlocked: the cursor shows again where the app says it left it.
        apply_constraint_hint(input, previous);
        input->active_constraint = NULL;
        wlr_pointer_constraint_v1_send_deactivated(previous); // can destroy it
    }
    if (constraint) {
        input->active_constraint = constraint;
        wlr_pointer_constraint_v1_send_activated(constraint);
    }
}

void vela_input_release_constraint(struct vela_input *input, struct wlr_surface *surface)
{
    struct wlr_pointer_constraint_v1 *constraint = input->active_constraint;
    if (constraint && surface && wlr_surface_get_root_surface(constraint->surface) == surface) {
        vela_input_constrain(input, NULL);
    }
}

// Relative mouse motion: false if the pointer is locked; if confined, the
// motion stops at the region's edge.
bool vela_input_constrain_motion(struct vela_input *input, double *dx, double *dy)
{
    struct wlr_seat *seat = input->server->seat;
    struct wlr_pointer_constraint_v1 *constraint = input->active_constraint;
    if (!constraint || input->server->cursor_mode != VELA_CURSOR_PASSTHROUGH
        || seat->pointer_state.focused_surface != constraint->surface) {
        return true;
    }
    if (constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
        return false;
    }
    // Surface coordinates.
    double density = vela_surface_density(constraint->surface);
    double sx = seat->pointer_state.sx;
    double sy = seat->pointer_state.sy;
    double x = sx + *dx * density;
    double y = sy + *dy * density;
    if (wlr_region_confine(&constraint->region, sx, sy, sx + *dx * density, sy + *dy * density, &x, &y)) {
        *dx = (x - sx) / density;
        *dy = (y - sy) / density;
    }
    return true;
}

static void handle_new_inhibitor(struct wl_listener *listener, void *data)
{
    // Always granted: apps the user runs fullscreen ask for it (virtual
    // machines, remote desktop). It applies only while they are focused.
    wlr_keyboard_shortcuts_inhibitor_v1_activate(data);
}

bool vela_input_shortcuts_inhibited(const struct vela_input *input)
{
    struct wlr_surface *focused = input->server->seat->keyboard_state.focused_surface;
    if (!focused || !input->shortcuts_inhibit) {
        return false;
    }
    struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
    wl_list_for_each (inhibitor, &input->shortcuts_inhibit->inhibitors, link) {
        if (inhibitor->surface == focused && inhibitor->active) {
            return true;
        }
    }
    return false;
}

// --------------------------------------------------------------- pointer --

static void handle_motion(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, motion);
    struct vela_server *server = input->server;
    struct wlr_pointer_motion_event *event = data;
    vela_lock_note_activity(server->lock);
    // A finger or the pen holds the pointer: their drag goes on (docs/touch.md
    // §5.3).
    if (!vela_touch_admit_mouse_motion(input->touch)) {
        return;
    }
    vela_input_show_cursor(input);
    // Raw motion goes to games even if the cursor doesn't move. The
    // accelerated motion is in the focused surface's coordinates, like
    // wl_pointer's: X11 pixels for an X11 window.
    struct wlr_surface *focused = server->seat->pointer_state.focused_surface;
    double density = focused ? vela_surface_density(focused) : 1.0;
    wlr_relative_pointer_manager_v1_send_relative_motion(input->relative_pointers, server->seat,
        (uint64_t)event->time_msec * 1000, event->delta_x * density, event->delta_y * density, event->unaccel_dx,
        event->unaccel_dy);
    double dx = event->delta_x;
    double dy = event->delta_y;
    if (!vela_input_constrain_motion(input, &dx, &dy)) {
        return; // pointer locked by the app
    }
    wlr_cursor_move(server->cursor, &event->pointer->base, dx, dy);
    vela_interact_motion(server, event->time_msec);
}

static void handle_motion_absolute(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, motion_absolute);
    struct vela_server *server = input->server;
    struct wlr_pointer_motion_absolute_event *event = data;
    vela_lock_note_activity(server->lock);
    if (!vela_touch_admit_mouse_motion(input->touch)) {
        return;
    }
    vela_input_show_cursor(input);
    double x = event->x;
    double y = event->y;
    // Nested: the backend divides by the buffer pixels, which with a host at a
    // fractional scale are more than the window's units.
    if (wlr_input_device_is_wl(&event->pointer->base)) {
        struct vela_output *out = vela_output_named(server, event->pointer->output_name);
        if (out && out->nested) {
            x *= vela_nested_pointer_scale_x(out->nested);
            y *= vela_nested_pointer_scale_y(out->nested);
        }
    }
    // Absolute motion too (tablets, nested Vela) respects a pointer locked or
    // confined by the app.
    double lx = 0.0;
    double ly = 0.0;
    wlr_cursor_absolute_to_layout_coords(server->cursor, &event->pointer->base, x, y, &lx, &ly);
    double dx = lx - server->cursor->x;
    double dy = ly - server->cursor->y;
    if (!vela_input_constrain_motion(input, &dx, &dy)) {
        return;
    }
    wlr_cursor_move(server->cursor, &event->pointer->base, dx, dy);
    vela_interact_motion(server, event->time_msec);
}

static void handle_button(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, button);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_button_event *event = data;
    // Merge buttons before deciding who owns a press. While another
    // device holds it, neither a press nor a release changes the seat's
    // state. wlroots releases held buttons before removing each device.
    const struct vela_pointer *other;
    wl_list_for_each(other, &input->pointers, link)
    {
        if (other->device == &event->pointer->base) {
            continue;
        }
        const struct wlr_pointer *pointer = wlr_pointer_from_input_device(other->device);
        for (size_t i = 0; i < pointer->button_count; ++i) {
            if (pointer->buttons[i] == event->button) {
                return;
            }
        }
    }
    // The pointer's owner (docs/touch.md, invariant 3): a button pressed
    // while a finger or the pen holds the pointer is ignored, and so is its
    // release.
    if (!vela_touch_admit_mouse_button(input->touch, event->button, event->state == WL_POINTER_BUTTON_STATE_PRESSED)) {
        return;
    }
    vela_interact_button(input->server, event);
}

static void handle_axis(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, axis);
    struct wlr_pointer_axis_event *event = data;
    vela_lock_note_activity(input->server->lock);
    // The mouse wheel: how many lines per notch (Settings > Mouse).
    double lines = event->source == WL_POINTER_AXIS_SOURCE_WHEEL ? input->wheel_factor : 1.0;
    wlr_seat_pointer_notify_axis(input->server->seat, event->time_msec, event->orientation, event->delta * lines,
        (int32_t)lround(event->delta_discrete * lines), event->source, event->relative_direction);
}

static void handle_frame(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, frame);
    wlr_seat_pointer_notify_frame(input->server->seat);
}

// --------------------------------------------------------------- gestures --

static void handle_swipe_begin(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, swipe_begin);
    struct vela_server *server = input->server;
    struct wlr_pointer_swipe_begin_event *event = data;
    vela_lock_note_activity(server->lock);
    if (input->swipe_device && input->swipe_device != &event->pointer->base) {
        return;
    }
    if (input->swipe_device) {
        finish_touchpad_swipe(input, event->time_msec, true);
    }
    input->swipe_device = &event->pointer->base;
    memset(&input->swipe, 0, sizeof(input->swipe));
    input->swipe.action = event->fingers == 3 ? input->three_fingers
        : event->fingers == 4                 ? input->four_fingers
                                              : VELA_SWIPE_NONE;
    input->swipe.ours = input->swipe.action != VELA_SWIPE_NONE && !server->locked && !vela_focus_is_modal(server)
        && !vela_input_shortcuts_inhibited(input) && !vela_touch_swiping(input->touch);
    if (!input->swipe.ours) {
        wlr_pointer_gestures_v1_send_swipe_begin(input->gestures, server->seat, event->time_msec, event->fingers);
    }
}

static void handle_swipe_update(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, swipe_update);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_swipe_update_event *event = data;
    if (input->swipe_device != &event->pointer->base) {
        return;
    }
    if (!input->swipe.ours) {
        wlr_pointer_gestures_v1_send_swipe_update(input->gestures, input->server->seat, event->time_msec, event->dx,
            event->dy);
        return;
    }
    input->swipe.dx += event->dx;
    input->swipe.dy += event->dy;
    vela_input_swipe_update(input, &input->swipe, NULL);
}

void vela_input_swipe_update(struct vela_input *input, struct vela_swipe *swipe, struct vela_output *output)
{
    struct vela_server *server = input->server;
    const struct vela_switcher *switcher = server->switcher;
    if (server->locked || (switcher->active ? switcher->generation != swipe->switcher : swipe->switcher != 0)) {
        return; // Alt+Tab or another swipe owns it, or this swipe was dismissed
    }
    // "Switch app": the Alt+Tab panel follows the fingers.
    if (swipe->action == VELA_SWIPE_APP && fabs(swipe->dx) > fabs(swipe->dy)) {
        int steps = (int)(swipe->dx / APP_STEP);
        while (swipe->steps != steps) {
            int direction = steps > swipe->steps ? 1 : -1;
            vela_switcher_swipe(server, direction, output);
            swipe->steps += direction;
            if (switcher->active) {
                swipe->switcher = switcher->generation;
            }
        }
    }
}

static void finish_touchpad_swipe(struct vela_input *input, uint32_t time_msec, bool cancelled)
{
    input->swipe_device = NULL;
    if (!input->swipe.ours) {
        wlr_pointer_gestures_v1_send_swipe_end(input->gestures, input->server->seat, time_msec, cancelled);
        return;
    }
    input->swipe.ours = false;
    vela_input_swipe_finish(input, &input->swipe, NULL, cancelled);
}

static void handle_swipe_end(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, swipe_end);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_swipe_end_event *event = data;
    if (input->swipe_device == &event->pointer->base) {
        finish_touchpad_swipe(input, event->time_msec, event->cancelled);
    }
}

void vela_input_swipe_finish(
    struct vela_input *input, const struct vela_swipe *swipe, struct vela_output *output, bool cancelled)
{
    struct vela_server *server = input->server;
    if (swipe->switcher) {
        if (swipe->switcher == server->switcher->generation) {
            vela_switcher_finish(server, !cancelled && !server->locked);
        }
        return;
    }
    if (cancelled || server->locked || vela_switcher_active(server)) {
        return;
    }
    double dx = swipe->dx;
    double dy = swipe->dy;
    bool vertical = fabs(dy) > fabs(dx);
    if (vertical && dy < -SWIPE_THRESHOLD) {
        vela_shell_send_to(server, output, "task-view"); // up
    } else if (vertical && dy > SWIPE_THRESHOLD) {
        vela_shell_send_to(server, output, "show-desktop"); // down
    } else if (!vertical && swipe->action == VELA_SWIPE_DESKTOP && fabs(dx) > SWIPE_THRESHOLD) {
        // Fingers moving left bring the desktop on the right, like Windows.
        vela_workspaces_switch_on(server, server->workspaces->current + (dx < 0 ? 1 : -1), true, output);
    }
}

// Pinch (zoom in apps) and hold: always to the apps.
static void handle_pinch_begin(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, pinch_begin);
    struct wlr_pointer_pinch_begin_event *event = data;
    vela_lock_note_activity(input->server->lock);
    wlr_pointer_gestures_v1_send_pinch_begin(input->gestures, input->server->seat, event->time_msec, event->fingers);
}

static void handle_pinch_update(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, pinch_update);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_pinch_update_event *event = data;
    wlr_pointer_gestures_v1_send_pinch_update(input->gestures, input->server->seat, event->time_msec, event->dx,
        event->dy, event->scale, event->rotation);
}

static void handle_pinch_end(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, pinch_end);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_pinch_end_event *event = data;
    wlr_pointer_gestures_v1_send_pinch_end(input->gestures, input->server->seat, event->time_msec, event->cancelled);
}

static void handle_hold_begin(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, hold_begin);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_hold_begin_event *event = data;
    wlr_pointer_gestures_v1_send_hold_begin(input->gestures, input->server->seat, event->time_msec, event->fingers);
}

static void handle_hold_end(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, hold_end);
    vela_lock_note_activity(input->server->lock);
    struct wlr_pointer_hold_end_event *event = data;
    wlr_pointer_gestures_v1_send_hold_end(input->gestures, input->server->seat, event->time_msec, event->cancelled);
}

// ------------------------------------------------ seat: cursor, clipboard --

static void handle_request_set_cursor(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, request_set_cursor);
    struct wlr_seat_pointer_request_set_cursor_event *event = data;
    if (input->server->seat->pointer_state.focused_client == event->seat_client) {
        // No surface: the app hides the pointer.
        vela_input_set_cursor_surface(input->server, event->surface, event->hotspot_x, event->hotspot_y);
    }
}

// Recent Qt/GTK apps ask for the cursor shape by name instead of drawing it
// themselves: faster and consistent with the theme.
static void handle_request_set_shape(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, request_set_shape);
    struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
    struct vela_server *server = input->server;
    if (event->seat_client == server->seat->pointer_state.focused_client) {
        vela_input_set_cursor_name(server, wlr_cursor_shape_v1_name(event->shape));
    }
}

static void handle_request_set_selection(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, request_set_selection);
    struct wlr_seat_request_set_selection_event *event = data;
    wlr_seat_set_selection(input->server->seat, event->source, event->serial);
}

static void handle_request_set_primary_selection(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, request_set_primary_selection);
    struct wlr_seat_request_set_primary_selection_event *event = data;
    wlr_seat_set_primary_selection(input->server->seat, event->source, event->serial);
}

// A point survives minimizing its window (the client still gets the up).
// It must no longer let that client start a new grab. Check the ancestors
// too: a popup or subsurface can remain mapped on a hidden desktop.
static const struct vela_owner *touch_origin(struct vela_server *server, struct wlr_surface *surface)
{
    struct wlr_surface *root = surface && surface->mapped ? wlr_surface_get_root_surface(surface) : NULL;
    const struct vela_node *node = root ? vela_scene_surface_node(server->scene, root) : NULL;
    const struct vela_owner *owner = NULL;
    while (node) {
        if (!node->enabled || node->ignores_input) {
            return NULL;
        }
        if (!owner && node->data) {
            owner = node->data;
        }
        node = node->parent ? &node->parent->node : NULL;
    }
    if (owner && owner->kind == VELA_OWNER_VIEW) {
        const struct vela_view *view = (const struct vela_view *)owner;
        if (!view->mapped || view->minimized || !vela_view_on_current_workspace(view)) {
            return NULL;
        }
    }
    return owner;
}

// Dragging between apps: accepted only from whoever really holds the button,
// or the finger, on its own surface (the press's serial).
static void handle_request_start_drag(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, request_start_drag);
    struct wlr_seat_request_start_drag_event *event = data;
    struct wlr_seat *seat = input->server->seat;
    // Reject delayed client requests once the session is locked, even if
    // their pre-lock pointer serial is still considered valid by wlroots.
    struct wlr_touch_point *point = NULL;
    if (input->server->locked) {
        // Refused below.
    } else if (wlr_seat_validate_pointer_grab_serial(seat, event->origin, event->serial)) {
        wlr_seat_start_pointer_drag(seat, event->drag, event->serial);
        return;
    } else if ((point = vela_touch_serial_point(seat, event->drag->seat_client, event->serial))
        && point->surface == event->origin && touch_origin(input->server, point->surface)) {
        // Started by a finger on a wl_touch app (docs/touch.md §5.3).
        wlr_seat_start_touch_drag(seat, event->drag, event->serial, point);
        return;
    }
    if (event->drag->source) {
        wlr_data_source_destroy(event->drag->source);
    }
}

static void drag_icon_destroy(struct vela_drag_icon *icon)
{
    if (!icon) {
        return;
    }
    wl_list_remove(&icon->commit.link);
    wl_list_remove(&icon->destroy.link);
    if (icon->node) {
        vela_node_destroy(&icon->node->node);
    }
    vela_node_destroy(&icon->tree->node);
    icon->input->drag_icon = NULL;
    free(icon);
}

static struct wl_client *active_popup_grab_client(struct vela_server *server)
{
    if (!server->xdg_shell) {
        return NULL;
    }
    struct wlr_seat *seat = server->seat;
    struct wlr_xdg_popup_grab *grab;
    wl_list_for_each(grab, &server->xdg_shell->popup_grabs, link)
    {
        if (grab->seat == seat
            && (seat->pointer_state.grab == &grab->pointer_grab || seat->keyboard_state.grab == &grab->keyboard_grab
                || seat->touch_state.grab == &grab->touch_grab)) {
            return grab->client;
        }
    }
    return NULL;
}

void vela_input_cancel_drag(struct vela_input *input)
{
    struct wlr_seat *seat = input->server->seat;
    struct wlr_drag *drag = seat->drag;
    if (!drag || drag->cancelling) {
        return;
    }
    // Ending the grab alone leaves the source waiting until some other
    // drag starts. Cancelling its source also ends the grabs and destroys
    // the drag. A completed drop, though, can still be transferring data.
    if (drag->source && !drag->dropped) {
        wlr_data_source_destroy(drag->source);
        return;
    }
    switch (drag->grab_type) {
    case WLR_DRAG_GRAB_KEYBOARD_POINTER: wlr_seat_pointer_end_grab(seat); break;
    case WLR_DRAG_GRAB_KEYBOARD_TOUCH: wlr_seat_touch_end_grab(seat); break;
    case WLR_DRAG_GRAB_KEYBOARD: wlr_seat_keyboard_end_grab(seat); break;
    }
}

void vela_input_end_grabs(struct vela_input *input, bool include_drag)
{
    struct wlr_seat *seat = input->server->seat;
    if (input->cancel_grab_idle) {
        wl_event_source_remove(input->cancel_grab_idle);
        input->cancel_grab_idle = NULL;
    }
    if (seat->drag) {
        if (!include_drag) {
            return;
        }
        // Callers passing include_drag=true (lock, privileged focus) manage
        // focus themselves; suppress handle_drag_destroy's refocus callback.
        input->drag_refocus = false;
        input->drop_surface = NULL;
        vela_input_cancel_drag(input);
    }
    if (!seat->drag) {
        if (wlr_seat_pointer_has_grab(seat)) {
            wlr_seat_pointer_end_grab(seat);
        }
        if (wlr_seat_keyboard_has_grab(seat)) {
            wlr_seat_keyboard_end_grab(seat);
        }
        if (wlr_seat_touch_has_grab(seat)) {
            wlr_seat_touch_end_grab(seat);
        }
    }
}

void vela_input_cancel_swipe(struct vela_input *input)
{
    if (input->swipe_device) {
        finish_touchpad_swipe(input, (uint32_t)(vela_now_ns() / VELA_NS_PER_MS), true);
    }
    vela_touch_cancel_gestures(input->touch);
}

static bool popup_grab_authorized(struct vela_server *server, struct wl_client *grab_client)
{
    if (!grab_client || server->locked) {
        return false;
    }
    struct vela_layer_surface *modal = vela_focus_modal_layer(server);
    if (modal) {
        return modal->wlr->surface->resource && wl_resource_get_client(modal->wlr->surface->resource) == grab_client;
    }
    if (vela_focus_modal_held(server)) {
        return false;
    }
    struct vela_view *prompt = vela_views_system_prompt(server);
    if (prompt) {
        struct wlr_surface *ps = vela_view_surface(prompt);
        return ps && ps->resource && wl_resource_get_client(ps->resource) == grab_client;
    }
    struct wlr_seat *seat = server->seat;
    struct wlr_surface *kb = seat->keyboard_state.focused_surface;
    struct wlr_surface *ptr = seat->pointer_state.focused_surface;
    if (kb && kb->resource && wl_resource_get_client(kb->resource) == grab_client) {
        return true;
    }
    if (ptr && ptr->resource && wl_resource_get_client(ptr->resource) == grab_client) {
        return true;
    }
    // A layer surface need not take keyboard focus to open a menu from
    // a touch. Only a live point on the requesting client counts.
    struct wlr_touch_point *point;
    wl_list_for_each(point, &seat->touch_state.touch_points, link)
    {
        if (point->client && point->client->client == grab_client) {
            const struct vela_owner *owner = touch_origin(server, point->surface);
            if (owner && owner->kind == VELA_OWNER_LAYER) {
                return true;
            }
        }
    }
    return false;
}

static void cancel_unauthorized_grab(void *data)
{
    struct vela_input *input = data;
    input->cancel_grab_idle = NULL;
    struct vela_server *server = input->server;
    if (server->seat->drag) {
        return;
    }
    struct wl_client *grab_client = active_popup_grab_client(server);
    if (grab_client && !popup_grab_authorized(server, grab_client)) {
        vela_input_end_grabs(input, false);
    }
}

static void check_grab_begin(struct vela_input *input)
{
    struct vela_server *server = input->server;
    if (server->seat->drag) {
        return;
    }
    struct wl_client *grab_client = active_popup_grab_client(server);
    if (grab_client && !popup_grab_authorized(server, grab_client) && !input->cancel_grab_idle) {
        // Defer until after xdg_popup_handle_grab finishes starting all three
        // (pointer, keyboard, touch) grabs so no trailing touch grab survives.
        input->cancel_grab_idle = wl_event_loop_add_idle(server->loop, cancel_unauthorized_grab, input);
    }
}

static void handle_pointer_grab_begin(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, pointer_grab_begin);
    check_grab_begin(input);
}

static void handle_keyboard_grab_begin(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, keyboard_grab_begin);
    check_grab_begin(input);
}

static void handle_touch_grab_begin(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, touch_grab_begin);
    struct vela_server *server = input->server;
    if (server->seat->drag) {
        return;
    }
    // wlroots xdg_popup_handle_grab starts pointer -> keyboard -> touch in
    // order, so by touch_grab_begin all three grabs are in place and an
    // unauthorized popup grab can be cancelled synchronously with zero window
    // for input events in the same epoll batch.
    struct wl_client *grab_client = active_popup_grab_client(server);
    if (grab_client && !popup_grab_authorized(server, grab_client)) {
        vela_input_end_grabs(input, false);
        return;
    }
    check_grab_begin(input);
}

static bool surface_is_privileged_focus(struct vela_server *server, struct wlr_surface *surface)
{
    if (!surface) {
        return false;
    }
    if (server->locked && wlr_session_lock_surface_v1_try_from_wlr_surface(surface)) {
        return true;
    }
    struct vela_layer_surface *modal = vela_focus_modal_layer(server);
    if (modal && modal->wlr->surface == surface) {
        return true;
    }
    struct vela_view *prompt = vela_views_system_prompt(server);
    if (prompt && vela_view_surface(prompt) == surface) {
        return true;
    }
    return false;
}

void vela_input_release_constraint_if_other(struct vela_input *input, struct wlr_surface *target)
{
    if (!input || !input->active_constraint) {
        return;
    }
    struct wlr_surface *constrained = input->active_constraint->surface;
    if (target && wlr_surface_get_root_surface(constrained) == wlr_surface_get_root_surface(target)) {
        return;
    }
    struct vela_server *server = input->server;
    struct wlr_seat *seat = server->seat;
    vela_input_constrain(input, NULL);
    if (seat->pointer_state.focused_surface == constrained) {
        wlr_seat_pointer_clear_focus(seat);
        vela_scene_changed(server->scene);
    }
}

void vela_input_keyboard_enter(struct vela_input *input, struct wlr_surface *surface)
{
    struct vela_server *server = input->server;
    struct wlr_seat *seat = server->seat;
    // Defense in depth: while locked, only a session-lock surface may hold
    // keyboard focus.
    if (server->locked) {
        if (!surface || !wlr_session_lock_surface_v1_try_from_wlr_surface(surface)) {
            return;
        }
    } else if (vela_focus_modal_held(server)) {
        return; // the polkit dialog is changing output: nobody in the meantime
    }

    const bool privileged = surface_is_privileged_focus(server, surface);
    struct wl_client *target_client = (surface && surface->resource) ? wl_resource_get_client(surface->resource) : NULL;
    if (seat->drag) {
        if (privileged) {
            vela_input_end_grabs(input, true);
        } else {
            // Drag keyboard grabs ignore enter; re-apply focus once the drag ends.
            input->drag_refocus = true;
        }
    } else if (wlr_seat_keyboard_has_grab(seat) || wlr_seat_pointer_has_grab(seat) || wlr_seat_touch_has_grab(seat)) {
        struct wl_client *grab_client = active_popup_grab_client(server);
        if (privileged || !grab_client || grab_client != target_client) {
            vela_input_end_grabs(input, false);
        }
    }

    // Privileged focus (lock screen, polkit, system prompt) always releases an
    // active pointer constraint held by another client.
    if (privileged) {
        vela_input_release_constraint_if_other(input, surface);
    }

    struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
    if (keyboard) {
        // A shortcut's release stays with the compositor (keyboard.c).
        // Don't tell a newly focused client that the key is held.
        const uint32_t *handled = NULL;
        size_t handled_count = 0;
        struct vela_keyboard *own;
        wl_list_for_each(own, &input->keyboards, link)
        {
            if (own->wlr == keyboard) {
                handled = own->handled;
                handled_count = own->handled_count;
                break;
            }
        }
        uint32_t keycodes[WLR_KEYBOARD_KEYS_CAP];
        const size_t count =
            vela_filter_keys(keyboard->keycodes, keyboard->num_keycodes, handled, handled_count, keycodes);
        wlr_seat_keyboard_notify_enter(seat, surface, keycodes, count, &keyboard->modifiers);
    } else {
        wlr_seat_keyboard_notify_enter(seat, surface, NULL, 0, NULL);
    }
}

// Where the icon is: the cursor's place, or the finger's for a touch drag.
static void drag_icon_place(struct vela_drag_icon *icon)
{
    if (!icon->touch) {
        icon->x = icon->input->server->cursor->x;
        icon->y = icon->input->server->cursor->y;
    }
    vela_node_set_position(&icon->tree->node, icon->x + icon->dx, icon->y + icon->dy);
}

void vela_input_update_drag_icon(struct vela_input *input)
{
    if (input->drag_icon) {
        drag_icon_place(input->drag_icon);
    }
}

void vela_input_update_drag_icon_at(struct vela_input *input, double lx, double ly)
{
    struct vela_drag_icon *icon = input->drag_icon;
    if (icon) {
        icon->x = lx;
        icon->y = ly;
        drag_icon_place(icon);
    }
}

static void handle_drag_icon_commit(struct wl_listener *listener, void *data)
{
    struct vela_drag_icon *icon = wl_container_of(listener, icon, commit);
    icon->dx += icon->surface->current.dx;
    icon->dy += icon->surface->current.dy;
    drag_icon_place(icon);
}

static void handle_drag_icon_destroy(struct wl_listener *listener, void *data)
{
    struct vela_drag_icon *icon = wl_container_of(listener, icon, destroy);
    drag_icon_destroy(icon);
}

// A drop acts on the window under it like a click there: what the user types
// next (Enter, to send the file) is for that window, not for the drag's source.
// Panels and the desktop keep the keyboard where it was.
static void handle_drag_drop(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, drag_drop);
    struct wlr_drag_drop_event *event = data;
    struct wlr_surface *surface = event->drag->focus;
    while (surface) {
        surface = wlr_surface_get_root_surface(surface);
        // A drop on a menu is for the window that opened it.
        struct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);
        if (!popup) {
            break;
        }
        surface = popup->parent;
    }
    // The drag still holds the keyboard: handle_drag_destroy moves it.
    input->drop_surface = surface;
}

static struct vela_view *take_drop_view(struct vela_input *input)
{
    const struct wlr_surface *surface = input->drop_surface;
    input->drop_surface = NULL;
    struct vela_view *view;
    wl_list_for_each(view, &input->server->views, link)
    {
        if (surface && vela_view_surface(view) == surface) {
            return view;
        }
    }
    return NULL;
}

static void handle_drag_destroy(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, drag_destroy);
    vela_unlisten(&input->drag_destroy);
    vela_unlisten(&input->drag_drop);
    vela_unlisten(&input->drag_point_destroy);
    struct vela_server *server = input->server;
    struct vela_view *target = take_drop_view(input);
    if (target) {
        vela_focus_view(server, target);
        // Refused by a panel that holds the keyboard: any focus change from
        // during the drag is still due below, also when the target already
        // had the seat's keyboard. Success leaves no focused panel.
        if (!server->focused_layer && server->seat->keyboard_state.focused_surface == vela_view_surface(target)) {
            input->drag_refocus = false;
        }
    }
    if (input->drag_refocus) {
        input->drag_refocus = false;
        if (server->focused_layer && server->focused_layer->wlr->surface->mapped
            && vela_layer_surface_wants_keyboard(server->focused_layer)) {
            vela_focus_layer(server, server->focused_layer);
        } else {
            vela_focus_refocus(server);
        }
    }
}

static void handle_drag_point_destroy(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, drag_point_destroy);
    vela_unlisten(&input->drag_point_destroy);
    // A client leaving mid-drag can take its point with it. With an
    // app-local drag there is no data source to end the grab for us.
    vela_input_cancel_drag(input);
}

static void handle_start_drag(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, start_drag);
    struct wlr_drag *drag = data;
    // A native touch drag leaves a simultaneous mouse press with its app.
    if (drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER) {
        memset(&input->implicit_grab, 0, sizeof(input->implicit_grab));
    }
    input->drag_refocus = false;
    vela_unlisten(&input->drag_destroy);
    vela_listen(&drag->events.destroy, &input->drag_destroy, handle_drag_destroy);
    input->drop_surface = NULL;
    vela_unlisten(&input->drag_drop);
    vela_listen(&drag->events.drop, &input->drag_drop, handle_drag_drop);
    if (drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_TOUCH) {
        struct wlr_touch_point *point = wlr_seat_touch_get_point(input->server->seat, drag->grab_touch_id);
        if (point) {
            vela_listen(&point->events.destroy, &input->drag_point_destroy, handle_drag_point_destroy);
        }
    }
    if (!drag->icon) {
        return;
    }
    drag_icon_destroy(input->drag_icon); // one drag at a time
    struct wlr_surface *surface = drag->icon->surface;
    struct vela_drag_icon *icon = VELA_NEW(struct vela_drag_icon);
    icon->input = input;
    icon->surface = surface;
    icon->tree = vela_tree_create(input->server->layers.drag);
    icon->node = vela_surface_node_create(icon->tree, surface);
    // A finger's drag starts where the finger is; the cursor may be
    // elsewhere (docs/touch.md §5.3).
    icon->touch = drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_TOUCH
        && vela_touch_point_at(input->touch, drag->touch_id, &icon->x, &icon->y);
    vela_listen(&surface->events.commit, &icon->commit, handle_drag_icon_commit);
    vela_listen(&drag->icon->events.destroy, &icon->destroy, handle_drag_icon_destroy);
    input->drag_icon = icon;
    drag_icon_place(icon);
}

// --------------------------------------------------------------- pasting --

// The key that types "v" in the active or any layout (0: none).
static xkb_keycode_t key_for_v(struct xkb_keymap *keymap, xkb_layout_index_t active_layout)
{
    xkb_layout_index_t layouts = xkb_keymap_num_layouts(keymap);
    for (xkb_layout_index_t pass = 0; pass < layouts; ++pass) {
        xkb_layout_index_t layout = (active_layout + pass) % layouts;
        for (xkb_keycode_t code = xkb_keymap_min_keycode(keymap); code <= xkb_keymap_max_keycode(keymap); ++code) {
            const xkb_keysym_t *syms = NULL;
            int n = xkb_keymap_key_get_syms_by_level(keymap, code, layout, 0, &syms);
            for (int i = 0; i < n; ++i) {
                if (syms[i] == XKB_KEY_v) {
                    return code;
                }
            }
        }
    }
    return 0;
}

// Terminals paste with Ctrl+Shift+V.
static bool is_terminal(const char *app)
{
    const char *names[] = { "konsole", "terminal", "kitty", "alacritty", "foot", "wezterm", "ghostty" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strstr(app, names[i])) {
            return true;
        }
    }
    return false;
}

static int handle_paste_timer(void *data)
{
    struct vela_input *input = data;
    struct vela_server *server = input->server;
    struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
    if (!keyboard && !wl_list_empty(&input->keyboards)) {
        struct vela_keyboard *first = wl_container_of(input->keyboards.next, first, link);
        keyboard = first->wlr;
        wlr_seat_set_keyboard(server->seat, keyboard);
    }
    // The active window's app ("" if it has no app id: there is one, but it's
    // not a terminal).
    struct vela_view *focused = vela_views_focused(server);
    const char *app = focused ? vela_view_app_id(focused) : NULL;
    if (!keyboard || !keyboard->keymap || !app || server->locked) {
        return 0;
    }
    struct xkb_keymap *keymap = keyboard->keymap;
    xkb_layout_index_t layout = keyboard->modifiers.group;
    xkb_keycode_t v = key_for_v(keymap, layout);
    if (!v) {
        return 0;
    }
    uint32_t mods = 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
    if (is_terminal(app)) {
        mods |= 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
    }
    uint32_t ms = (uint32_t)(vela_now_ns() / VELA_NS_PER_MS);
    struct wlr_keyboard_modifiers pressed = keyboard->modifiers;
    pressed.depressed |= mods;
    wlr_seat_keyboard_notify_modifiers(server->seat, &pressed);
    wlr_seat_keyboard_notify_key(server->seat, ms, v - 8, WL_KEYBOARD_KEY_STATE_PRESSED);
    wlr_seat_keyboard_notify_key(server->seat, ms, v - 8, WL_KEYBOARD_KEY_STATE_RELEASED);
    wlr_seat_keyboard_notify_modifiers(server->seat, &keyboard->modifiers);
    return 0;
}

void vela_input_paste(struct vela_input *input)
{
    // A moment later: the shell panel closes and the keyboard goes back to the
    // app, then Ctrl+V.
    if (!input->paste_timer) {
        input->paste_timer = wl_event_loop_add_timer(input->server->loop, handle_paste_timer, input);
        if (!input->paste_timer) {
            wlr_log_errno(WLR_ERROR, "Paste: no timer, the text stays on the clipboard");
            return;
        }
    }
    wl_event_source_timer_update(input->paste_timer, 120);
}

// -------------------------------------------------------------- creation --

struct vela_input *vela_input_create(struct vela_server *server)
{
    struct vela_input *input = VELA_NEW(struct vela_input);
    input->server = server;
    wl_list_init(&input->pointers);
    wl_list_init(&input->lid_switches);
    wl_list_init(&input->keyboards);
    input->wheel_factor = 1.0;
    wl_list_init(&input->app_cursor_destroy.link);
    input->touch = vela_touch_create(server);
    input->three_fingers = VELA_SWIPE_APP;
    input->four_fingers = VELA_SWIPE_DESKTOP;
    struct wl_display *display = server->display;

    server->cursor = VELA_MUST(wlr_cursor_create());
    wlr_cursor_attach_output_layout(server->cursor, server->output_layout);
    server->cursor_manager = configured_cursor_manager(&input->cursor);

    // Games and apps that want the mouse to themselves.
    input->relative_pointers = VELA_MUST(wlr_relative_pointer_manager_v1_create(display));
    input->pointer_constraints = VELA_MUST(wlr_pointer_constraints_v1_create(display));
    vela_listen(&input->pointer_constraints->events.new_constraint, &input->new_constraint, handle_new_constraint);
    input->shortcuts_inhibit = VELA_MUST(wlr_keyboard_shortcuts_inhibit_v1_create(display));
    vela_listen(&input->shortcuts_inhibit->events.new_inhibitor, &input->new_inhibitor, handle_new_inhibitor);

    struct wlr_cursor *cursor = server->cursor;
    vela_listen(&cursor->events.motion, &input->motion, handle_motion);
    vela_listen(&cursor->events.motion_absolute, &input->motion_absolute, handle_motion_absolute);
    vela_listen(&cursor->events.button, &input->button, handle_button);
    vela_listen(&cursor->events.axis, &input->axis, handle_axis);
    input->gestures = VELA_MUST(wlr_pointer_gestures_v1_create(display));
    vela_listen(&cursor->events.swipe_begin, &input->swipe_begin, handle_swipe_begin);
    vela_listen(&cursor->events.swipe_update, &input->swipe_update, handle_swipe_update);
    vela_listen(&cursor->events.swipe_end, &input->swipe_end, handle_swipe_end);
    vela_listen(&cursor->events.pinch_begin, &input->pinch_begin, handle_pinch_begin);
    vela_listen(&cursor->events.pinch_update, &input->pinch_update, handle_pinch_update);
    vela_listen(&cursor->events.pinch_end, &input->pinch_end, handle_pinch_end);
    vela_listen(&cursor->events.hold_begin, &input->hold_begin, handle_hold_begin);
    vela_listen(&cursor->events.hold_end, &input->hold_end, handle_hold_end);
    vela_listen(&cursor->events.frame, &input->frame, handle_frame);

    vela_listen(&server->backend->events.new_input, &input->new_input, handle_new_input);
    struct wlr_seat *seat = VELA_MUST(wlr_seat_create(display, "seat0"));
    server->seat = seat;
    // The cursor is always there, so the seat has a pointer from the start,
    // as add_device keeps it: a client that binds wl_pointer only when the
    // first device appears can miss that device's first button press.
    wlr_seat_set_capabilities(seat, WL_SEAT_CAPABILITY_POINTER);
    vela_listen(&seat->events.request_set_cursor, &input->request_set_cursor, handle_request_set_cursor);
    vela_listen(&seat->events.request_set_selection, &input->request_set_selection, handle_request_set_selection);
    vela_listen(&seat->events.request_set_primary_selection, &input->request_set_primary_selection,
        handle_request_set_primary_selection);
    vela_listen(&seat->events.request_start_drag, &input->request_start_drag, handle_request_start_drag);
    vela_listen(&seat->events.start_drag, &input->start_drag, handle_start_drag);
    wl_list_init(&input->drag_destroy.link);
    wl_list_init(&input->drag_drop.link);
    wl_list_init(&input->drag_point_destroy.link);
    vela_listen(&seat->events.pointer_grab_begin, &input->pointer_grab_begin, handle_pointer_grab_begin);
    vela_listen(&seat->events.keyboard_grab_begin, &input->keyboard_grab_begin, handle_keyboard_grab_begin);
    vela_listen(&seat->events.touch_grab_begin, &input->touch_grab_begin, handle_touch_grab_begin);
    struct wlr_cursor_shape_manager_v1 *shapes = VELA_MUST(wlr_cursor_shape_manager_v1_create(display, 1));
    vela_listen(&shapes->events.request_set_shape, &input->request_set_shape, handle_request_set_shape);

    wl_list_init(&input->new_virtual_pointer.link);
    wl_list_init(&input->new_virtual_keyboard.link);
    if (vela_env_int("VELA_DEBUG_INPUT", 0) != 0) {
        wlr_log(WLR_INFO, "VELA_DEBUG_INPUT: virtual pointer and keyboard enabled");
        struct wlr_virtual_pointer_manager_v1 *pointers = VELA_MUST(wlr_virtual_pointer_manager_v1_create(display));
        vela_listen(&pointers->events.new_virtual_pointer, &input->new_virtual_pointer, handle_new_virtual_pointer);
        struct wlr_virtual_keyboard_manager_v1 *keyboards = VELA_MUST(wlr_virtual_keyboard_manager_v1_create(display));
        vela_listen(&keyboards->events.new_virtual_keyboard, &input->new_virtual_keyboard, handle_new_virtual_keyboard);
    }
    struct vela_config settings;
    vela_config_read(&settings);
    load_super_numbers(input, &settings);
    load_keyboard_choices(input, &settings);
    load_custom_shortcuts(input);
    vela_config_finish(&settings);
    return input;
}

void vela_input_destroy(struct vela_input *input)
{
    if (!input) {
        return;
    }
    vela_unlisten(&input->app_cursor_destroy);
    free(input->custom);
    input->custom = NULL;
    input->custom_count = 0;
    // wlroots checks that no listener stays attached to the objects it
    // destroys: keyboards, mice, touchscreens and pens are detached here,
    // before the backend.
    // Touch first: the test devices then go without reaching it, as the
    // interaction it would call is already gone.
    vela_touch_destroy(input->touch);
    input->touch = NULL;
    vela_test_input_destroy(input->server);
    struct vela_keyboard *keyboard, *next_keyboard;
    wl_list_for_each_safe (keyboard, next_keyboard, &input->keyboards, link) {
        vela_keyboard_destroy(keyboard);
    }
    if (input->focus_keyboard) {
        wlr_keyboard_finish(input->focus_keyboard);
        free(input->focus_keyboard);
    }
    struct vela_pointer *pointer, *next_pointer;
    wl_list_for_each_safe (pointer, next_pointer, &input->pointers, link) {
        pointer_destroy(pointer);
    }
#if WLR_HAS_LIBINPUT_BACKEND
    struct wl_list *switches = &input->lid_switches;
    struct wl_list *next;
    for (struct wl_list *link = switches->next; link != switches; link = next) {
        next = link->next;
        struct vela_lid_switch *lid = wl_container_of(link, lid, link);
        lid_switch_destroy(lid);
    }
#endif
    drag_icon_destroy(input->drag_icon);
    vela_unlisten(&input->drag_destroy);
    vela_unlisten(&input->drag_drop);
    vela_unlisten(&input->drag_point_destroy);
    if (input->cancel_grab_idle) {
        wl_event_source_remove(input->cancel_grab_idle);
        input->cancel_grab_idle = NULL;
    }
    if (input->keymap) {
        xkb_keymap_unref(input->keymap);
        input->keymap = NULL;
    }
    if (input->super_timer) {
        wl_event_source_remove(input->super_timer);
    }
    if (input->paste_timer) {
        wl_event_source_remove(input->paste_timer);
    }
    // A Num Lock change still waiting to be kept: kept now (logout,
    // Alt+Shift+Esc, SIGTERM).
    vela_keyboard_save_numlock(input);
    if (input->numlock_timer) {
        wl_event_source_remove(input->numlock_timer);
    }
    struct wl_listener *listeners[] = {
        &input->new_input,
        &input->new_virtual_pointer,
        &input->new_virtual_keyboard,
        &input->new_constraint,
        &input->new_inhibitor,
        &input->request_set_shape,
        &input->request_set_cursor,
        &input->request_set_selection,
        &input->request_set_primary_selection,
        &input->request_start_drag,
        &input->start_drag,
        &input->pointer_grab_begin,
        &input->keyboard_grab_begin,
        &input->touch_grab_begin,
        &input->motion,
        &input->motion_absolute,
        &input->button,
        &input->axis,
        &input->frame,
        &input->swipe_begin,
        &input->swipe_update,
        &input->swipe_end,
        &input->pinch_begin,
        &input->pinch_update,
        &input->pinch_end,
        &input->hold_begin,
        &input->hold_end,
    };
    for (size_t i = 0; i < sizeof(listeners) / sizeof(listeners[0]); ++i) {
        wl_list_remove(&listeners[i]->link);
    }
    free(input);
}

void vela_input_set_cursor_name(struct vela_server *server, const char *name)
{
    server->input->cursor_name = name;
    if (!server->input->cursor_hidden) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_manager, name);
    }
}

static void handle_app_cursor_destroy(struct wl_listener *listener, void *data)
{
    struct vela_input *input = wl_container_of(listener, input, app_cursor_destroy);
    (void)data;
    vela_unlisten(&input->app_cursor_destroy);
    input->app_cursor = NULL;
}

void vela_input_set_cursor_surface(struct vela_server *server, struct wlr_surface *surface, int32_t x, int32_t y)
{
    struct vela_input *input = server->input;
    input->cursor_name = NULL;
    // Kept even while hidden: vela_input_show_cursor() shows it again.
    vela_unlisten(&input->app_cursor_destroy);
    input->app_cursor = surface;
    input->app_cursor_x = x;
    input->app_cursor_y = y;
    if (surface) {
        vela_listen(&surface->events.destroy, &input->app_cursor_destroy, handle_app_cursor_destroy);
    }
    if (!server->input->cursor_hidden) {
        wlr_cursor_set_surface(server->cursor, surface, x, y);
    }
}

void vela_input_hide_cursor(struct vela_input *input)
{
    if (!input->cursor_hidden) {
        input->cursor_hidden = true;
        vela_snap_hover_maximize(input->server, NULL);
        wlr_cursor_unset_image(input->server->cursor);
    }
}

void vela_input_show_cursor(struct vela_input *input)
{
    if (!input->cursor_hidden) {
        return;
    }
    input->cursor_hidden = false;
    struct vela_server *server = input->server;
    if (input->cursor_name) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_manager, input->cursor_name);
        return;
    }
    // An app's image: the last one it set, at once, also with a button held
    // (no enter comes then). A pointer at rest is also sent in again, so
    // that the app under it now sets its own.
    wlr_cursor_set_surface(server->cursor, input->app_cursor, input->app_cursor_x, input->app_cursor_y);
    if (server->seat->pointer_state.button_count == 0 && !server->seat->drag && !input->active_constraint) {
        wlr_seat_pointer_clear_focus(server->seat);
        vela_interact_motion(server, (uint32_t)(vela_now_ns() / VELA_NS_PER_MS));
        wlr_seat_pointer_notify_frame(server->seat);
    }
}

void vela_input_reload_cursor(struct vela_input *input)
{
    struct vela_server *server = input->server;
    struct wlr_xcursor_manager *old = server->cursor_manager;
    server->cursor_manager = configured_cursor_manager(&input->cursor);
    // wlr_cursor holds a manager (and its images, an animated cursor's timer)
    // only while it shows one of its cursors: that cursor again, from the new
    // theme, before the old one goes. An app's surface, or a hidden pointer,
    // holds none and stays as it is.
    if (input->cursor_name && !input->cursor_hidden) {
        wlr_cursor_set_xcursor(server->cursor, server->cursor_manager, input->cursor_name);
    }
    vela_xwayland_reload_cursor(server); // X11 windows' default cursor, X11 apps' theme and size
    wlr_xcursor_manager_destroy(old);
}

const struct vela_cursor_config *vela_input_cursor(const struct vela_input *input)
{
    return &input->cursor;
}

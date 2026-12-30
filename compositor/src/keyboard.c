// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "keyboard.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "switcher.h"
#include "lock.h"
#include "layer.h"
#include "output.h"
#include "scene/scene.h"
#include "view.h"
#include "workspace.h"
#include "interact.h"
#include "bindings.h"
#include "brightness.h"
#include "a11y.h"
#include "config.h"
#include "focus.h"
#include "input.h"
#include "keymap_options.h"
#include "lock_keys.h"
#include "server.h"
#include "shell.h"
#include "super_numbers.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

// The XKB names of a layout; empty: not chosen.
struct keymap_names {
    char rules[64];
    char model[64];
    char layout[256];
    char variant[256];
    char options[512];
};

static void copy(char *out, size_t size, const char *value)
{
    snprintf(out, size, "%s", value);
}

// From systemd-localed: Option "XkbLayout" "us". VELA_LOCALED_KEYBOARD names
// another file: the functional tests' missing one, so no session of theirs
// types with the layout of the machine running them.
static void localed_keymap(struct keymap_names *names)
{
    const char *path = getenv("VELA_LOCALED_KEYBOARD");
    FILE *file = fopen(path && *path ? path : "/etc/X11/xorg.conf.d/00-keyboard.conf", "re");
    if (!file) {
        return;
    }
    char line[1024];
    while (fgets(line, sizeof(line), file)) {
        // The first word is "Option", then two quoted strings.
        char *word = line + strspn(line, " \t");
        if (strncmp(word, "Option", 6) != 0 || !strchr(" \t", word[6]) || word[6] == '\0') {
            continue;
        }
        char *q1 = strchr(word + 6, '"');
        char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
        char *q3 = q2 ? strchr(q2 + 1, '"') : NULL;
        char *q4 = q3 ? strchr(q3 + 1, '"') : NULL;
        if (!q4) {
            continue;
        }
        *q2 = '\0';
        *q4 = '\0';
        const char *key = q1 + 1;
        const char *value = q3 + 1;
        if (strcmp(key, "XkbLayout") == 0) {
            copy(names->layout, sizeof(names->layout), value);
        } else if (strcmp(key, "XkbVariant") == 0) {
            copy(names->variant, sizeof(names->variant), value);
        } else if (strcmp(key, "XkbModel") == 0) {
            copy(names->model, sizeof(names->model), value);
        } else if (strcmp(key, "XkbOptions") == 0) {
            copy(names->options, sizeof(names->options), value);
        }
    }
    fclose(file);
}

static void keymap_from_settings(struct keymap_names *names, const struct vela_config *settings)
{
    copy(names->layout, sizeof(names->layout), vela_config_get(settings, "keyboard-layout", ""));
    copy(names->variant, sizeof(names->variant), vela_config_get(settings, "keyboard-variant", ""));
}

// The environment variable, if set; otherwise the chosen name (NULL if empty).
static const char *pick(const char *env, const char *fallback)
{
    const char *value = getenv(env);
    if (value && *value) {
        return value;
    }
    return *fallback ? fallback : NULL;
}

static struct xkb_keymap *system_keymap(struct vela_input *input, struct xkb_context *context,
    const struct vela_config *settings)
{
    struct keymap_names names = { 0 };
    keymap_from_settings(&names, settings);
    struct keymap_names system = { 0 };
    localed_keymap(&system);
    const char *origin = "Vela settings";
    if (!names.layout[0]) {
        names = system;
        origin = "localectl";
    }
    // The options are Settings' whenever vela.conf has the key, whichever
    // layout is in use (docs/keyboard.md §6).
    if (!vela_keymap_options(names.layout, system.options, vela_config_get(settings, "keyboard-options", NULL),
            names.options, sizeof(names.options))) {
        wlr_log(WLR_ERROR, "Keyboard: the XKB options are too long, none used");
    }
    const struct xkb_rule_names rules = {
        .rules = pick("XKB_DEFAULT_RULES", names.rules),
        .model = pick("XKB_DEFAULT_MODEL", names.model),
        .layout = pick("XKB_DEFAULT_LAYOUT", names.layout),
        .variant = pick("XKB_DEFAULT_VARIANT", names.variant),
        .options = pick("XKB_DEFAULT_OPTIONS", names.options),
    };
    // Logged only when it changes (a line per keyboard would be noise).
    char *logged = input->keymap_logged;
    char description[1024];
    snprintf(description, sizeof(description), "%s/%s/%s", rules.layout ? rules.layout : "",
        rules.variant ? rules.variant : "", rules.options ? rules.options : "");
    if (strcmp(description, logged) != 0) {
        copy(logged, sizeof(input->keymap_logged), description);
        wlr_log(WLR_INFO, "Keyboard: layout %s, variant %s%s%s (from %s)", rules.layout ? rules.layout : "us",
            rules.variant ? rules.variant : "-", rules.options ? ", options " : "", rules.options ? rules.options : "",
            getenv("XKB_DEFAULT_LAYOUT") ? "XKB_DEFAULT_*" : !names.layout[0] ? "default" : origin);
    }
    char full_key[sizeof(input->keymap_key)];
    snprintf(full_key, sizeof(full_key), "%s|%s|%s|%s|%s", rules.rules ? rules.rules : "",
        rules.model ? rules.model : "", rules.layout ? rules.layout : "", rules.variant ? rules.variant : "",
        rules.options ? rules.options : "");
    if (input->keymap && strcmp(full_key, input->keymap_key) == 0) {
        return xkb_keymap_ref(input->keymap);
    }
    struct xkb_keymap *compiled = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (compiled) {
        if (input->keymap) {
            xkb_keymap_unref(input->keymap);
        }
        input->keymap = xkb_keymap_ref(compiled);
        copy(input->keymap_key, sizeof(input->keymap_key), full_key);
    }
    return compiled;
}

// ------------------------------------------------------------ lock keys --

// The keyboard's Caps Lock and Num Lock set to the seat's, its other locked
// modifiers, pressed keys and layout kept (docs/keyboard.md §8.1).
static void set_locks(struct vela_keyboard *keyboard)
{
    struct vela_input *input = keyboard->input;
    struct wlr_keyboard *wlr = keyboard->wlr;
    if (keyboard->is_virtual || !input->locks_known || !wlr->keymap) {
        return;
    }
    const struct wlr_keyboard_modifiers m = wlr->modifiers;
    const uint32_t locked = vela_locks_apply(wlr->keymap, m.locked, input->caps_locked, input->num_locked);
    if (locked == m.locked) {
        return;
    }
    // wlroots takes its group as the locked layout: pass the locked one, not
    // the effective one, or a layout switch held on this keyboard would
    // stay after its release. (A held switch pauses until released.)
    const xkb_layout_index_t group =
        wlr->xkb_state ? xkb_state_serialize_layout(wlr->xkb_state, XKB_STATE_LAYOUT_LOCKED) : m.group;
    keyboard->syncing = true;
    wlr_keyboard_notify_modifiers(wlr, m.depressed, m.latched, locked, group); // calls handle_modifiers
    keyboard->syncing = false;
}

void vela_keyboard_save_numlock(struct vela_input *input)
{
    if (!input->numlock_unsaved) {
        return;
    }
    char path[4096];
    if (!vela_numlock_path(path, sizeof(path)) || !vela_numlock_save(path, input->num_locked)) {
        wlr_log(WLR_ERROR, "Keyboard: Num Lock's state could not be kept");
    } else {
        input->numlock_unsaved = false;
    }
}

static int save_numlock(void *data)
{
    vela_keyboard_save_numlock(data);
    return 0;
}

// Num Lock changed: kept a second after the last change (numlock=last).
static void schedule_numlock_save(struct vela_input *input)
{
    if (input->numlock != VELA_NUMLOCK_LAST) {
        return;
    }
    input->numlock_unsaved = true;
    if (!input->numlock_timer) {
        input->numlock_timer = wl_event_loop_add_timer(input->server->loop, save_numlock, input);
    }
    if (input->numlock_timer) {
        wl_event_source_timer_update(input->numlock_timer, 1000);
    } else {
        vela_keyboard_save_numlock(input);
    }
}

// Caps Lock turned on or off by a key: the shell shows it for a moment
// (docs/keyboard.md §8.3). Not while the screen is locked: the shell's
// layers are hidden then, and vela-lock shows it itself.
static void show_caps_lock(struct vela_input *input, bool on)
{
    if (input->caps_lock_osd && !input->server->locked) {
        vela_shell_send(input->server, on ? "caps-lock on" : "caps-lock off");
    }
}

// A physical keyboard's locks changed (a key, or its own LED request): they
// become the seat's, and every other physical keyboard takes them.
static void share_locks(struct vela_keyboard *keyboard)
{
    struct vela_input *input = keyboard->input;
    struct wlr_keyboard *wlr = keyboard->wlr;
    if (keyboard->is_virtual || !input->locks_known) {
        return;
    }
    bool caps = false;
    bool num = false;
    vela_locks_read(wlr->keymap, wlr->modifiers.locked, &caps, &num);
    if (caps == input->caps_locked && num == input->num_locked) {
        return;
    }
    const bool num_changed = num != input->num_locked;
    const bool caps_changed = caps != input->caps_locked;
    input->caps_locked = caps;
    input->num_locked = num;
    struct vela_keyboard *other;
    wl_list_for_each(other, &input->keyboards, link)
    {
        if (other != keyboard) {
            set_locks(other);
        }
    }
    if (num_changed) {
        schedule_numlock_save(input);
    }
    if (caps_changed) {
        show_caps_lock(input, caps);
    }
}

// A virtual keyboard's own Caps Lock (an on-screen keyboard, a remote
// desktop, vela-input): not the seat's, but shown when it changes too.
static void show_virtual_caps_lock(struct vela_keyboard *keyboard)
{
    struct wlr_keyboard *wlr = keyboard->wlr;
    if (!keyboard->is_virtual || !wlr->keymap) {
        return;
    }
    bool caps = false;
    bool num = false;
    vela_locks_read(wlr->keymap, wlr->modifiers.locked, &caps, &num);
    if (caps != keyboard->virtual_caps) {
        keyboard->virtual_caps = caps;
        show_caps_lock(keyboard->input, caps);
    }
}

void vela_keyboard_apply_settings(struct vela_keyboard *keyboard, const struct vela_config *settings)
{
    // A virtual keyboard (automated tests) brings its own layout.
    if (wlr_input_device_get_virtual_keyboard(&keyboard->wlr->base)) {
        return;
    }
    struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *keymap = context ? system_keymap(keyboard->input, context, settings) : NULL;
    if (!keymap) {
        wlr_log(WLR_ERROR, "Invalid XKB layout, using the default one");
        struct xkb_context *clean = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
        if (clean) {
            const struct xkb_rule_names fallback = { .layout = "us" };
            keymap = xkb_keymap_new_from_names(clean, &fallback, XKB_KEYMAP_COMPILE_NO_FLAGS);
            xkb_context_unref(clean);
        }
    }
    if (keymap) {
        if (keyboard->wlr->keymap != keymap) {
            wlr_keyboard_set_keymap(keyboard->wlr, keymap);
        }
        xkb_keymap_unref(keymap);
    } else {
        wlr_log(WLR_ERROR, "Keyboard: failed to compile fallback XKB keymap, keeping current");
    }
    if (context) {
        xkb_context_unref(context);
    }
    // A new keymap starts unlocked: the seat's locks are put back.
    set_locks(keyboard);

    // Key repeat: 400 ms delay and 30 characters/s by default (close to
    // Windows').
    int delay = atoi(vela_config_get(settings, "keyboard-repeat-delay", "400"));
    int rate = atoi(vela_config_get(settings, "keyboard-repeat-rate", "30"));
    wlr_keyboard_set_repeat_info(keyboard->wlr, vela_clamp(rate, 1, 100), vela_clamp(delay, 100, 2000));
}

// ------------------------------------------------------------------- keys --

static bool is_super(xkb_keysym_t sym)
{
    return sym == XKB_KEY_Super_L || sym == XKB_KEY_Super_R;
}

static bool is_alt(xkb_keysym_t sym)
{
    return sym == XKB_KEY_Alt_L || sym == XKB_KEY_Alt_R || sym == XKB_KEY_Meta_L || sym == XKB_KEY_Meta_R;
}

static void handle_modifiers(struct wl_listener *listener, void *data)
{
    struct vela_keyboard *keyboard = wl_container_of(listener, keyboard, modifiers);
    struct vela_server *server = keyboard->input->server;
    struct vela_a11y *a11y = server->a11y;
    struct wlr_keyboard *wlr = keyboard->wlr;
    // The seat's locks being put on this keyboard (set_locks): the apps hear
    // of it only if it is the keyboard they get.
    if (keyboard->syncing) {
        if (server->seat->keyboard_state.keyboard == wlr) {
            wlr_seat_keyboard_notify_modifiers(server->seat, &wlr->modifiers);
        }
        return;
    }
    // Sticky keys: whoever sends modifiers itself (virtual keyboards) doesn't
    // know about the latched ones: they are put back.
    const struct wlr_keyboard_modifiers *m = &wlr->modifiers;
    uint32_t latched = m->latched | a11y->latched;
    uint32_t locked = m->locked | a11y->locked;
    if (a11y->sticky_keys && !keyboard->restoring && (latched != m->latched || locked != m->locked)) {
        keyboard->restoring = true;
        wlr_keyboard_notify_modifiers(wlr, m->depressed, latched, locked, m->group); // calls back here
        keyboard->restoring = false;
        return;
    }
    wlr_seat_set_keyboard(server->seat, wlr);
    wlr_seat_keyboard_notify_modifiers(server->seat, &wlr->modifiers);
    share_locks(keyboard);
    show_virtual_caps_lock(keyboard);
}

static void stop_repeat(struct vela_keyboard *keyboard)
{
    if (keyboard->repeat) {
        wl_event_source_timer_update(keyboard->repeat, 0);
    }
    keyboard->repeat_keycode = 0;
    keyboard->brightness_press = 0;
}

static int repeat_binding(void *data)
{
    struct vela_keyboard *keyboard = data;
    int rate = keyboard->wlr->repeat_info.rate;
    if (!keyboard->repeat_keycode || rate <= 0) {
        return 0;
    }
    if (keyboard->brightness_press) {
        if (!vela_brightness_repeat(keyboard)) {
            stop_repeat(keyboard);
            return 0;
        }
    } else {
        bool repeats = false;
        vela_bindings_handle(keyboard, &keyboard->repeat_press, &repeats);
    }
    wl_event_source_timer_update(keyboard->repeat, vela_max(1, 1000 / rate));
    return 0;
}

static void start_repeat(struct vela_keyboard *keyboard, uint32_t keycode, const struct vela_press *press)
{
    if (keyboard->wlr->repeat_info.rate <= 0) {
        return;
    }
    if (!keyboard->repeat) {
        struct wl_event_loop *loop = wl_display_get_event_loop(keyboard->input->server->display);
        keyboard->repeat = wl_event_loop_add_timer(loop, repeat_binding, keyboard);
        if (!keyboard->repeat) {
            wlr_log_errno(WLR_ERROR, "Keyboard: no repeat timer, the binding runs once");
            return;
        }
    }
    keyboard->repeat_keycode = keycode;
    keyboard->repeat_press = *press;
    wl_event_source_timer_update(keyboard->repeat, keyboard->wlr->repeat_info.delay);
}

static int show_super_hints(void *data)
{
    struct vela_input *input = data;
    struct vela_server *server = input->server;
    struct vela_view *active = vela_views_focused(server);
    if (input->super_tap && !server->locked && !vela_focus_is_modal(server) && !vela_input_shortcuts_inhibited(input)
        && (!active || !active->fullscreen || !vela_view_covers_panels(active))) {
        input->super_hints_visible = vela_shell_send(server, "super-held");
    }
    return 0;
}

// `mods`: VELA_MOD_*, the effective ones, so a modifier Sticky Keys
// locked counts as it does for the binding table.
static bool handle_super_number(struct vela_input *input, unsigned index, uint8_t mods)
{
    struct vela_server *server = input->server;
    const struct vela_super_modifiers held = {
        .logo = mods & VELA_MOD_SUPER,
        .ctrl = mods & VELA_MOD_CTRL,
        .alt = mods & VELA_MOD_ALT,
        .shift = mods & VELA_MOD_SHIFT,
    };
    const enum vela_super_number_action action = vela_super_number_action(input->super_numbers, held);
    struct vela_view *active = vela_views_focused(server);
    switch (action) {
    case VELA_SUPER_NUMBER_NONE: return false;
    case VELA_SUPER_NUMBER_MOVE:
        if ((int)index < server->workspaces->count && active) {
            vela_workspaces_move_view(server, active, (int)index);
        }
        return true;
    case VELA_SUPER_NUMBER_SWITCH:
        if ((int)index < server->workspaces->count) {
            vela_workspaces_switch(server, (int)index, true);
        }
        return true;
    default: break;
    }

    struct vela_output *output = active ? vela_view_output(active) : NULL;
    struct vela_layer_surface *layer = server->focused_layer;
    if (!output && layer && strcmp(layer->wlr->namespace, "vela-taskbar-preview") == 0) {
        output = vela_layer_surface_output(layer);
    }
    if (!output) {
        output = vela_output_under_cursor(server);
    }
    char line[256];
    if (vela_format(line, sizeof(line), "taskbar-app %u %s %s", index + 1, vela_super_number_verb(action),
            output ? output->wlr->name : "")) {
        vela_shell_send(server, line);
    }
    return true;
}

static bool release_handled(struct vela_keyboard *keyboard, uint32_t code)
{
    for (size_t i = 0; i < keyboard->handled_count; ++i) {
        if (keyboard->handled[i] == code) {
            keyboard->handled[i] = keyboard->handled[--keyboard->handled_count];
            return true;
        }
    }
    return false;
}

static void handle_key(struct wl_listener *listener, void *data)
{
    struct vela_keyboard *keyboard = wl_container_of(listener, keyboard, key);
    struct vela_input *input = keyboard->input;
    struct vela_server *server = input->server;
    struct wlr_keyboard_key_event *event = data;
    vela_lock_note_activity(server->lock);
    uint32_t keycode = event->keycode + 8; // libinput -> xkb
    const xkb_keysym_t *syms = NULL;
    int count = keyboard->wlr->xkb_state ? xkb_state_key_get_syms(keyboard->wlr->xkb_state, keycode, &syms) : 0;
    // The modifiers here are those held BEFORE this key.
    uint32_t mods = wlr_keyboard_get_modifiers(keyboard->wlr);
    bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
    // Like the apps' repeat: another key pressed, or that one released, stops
    // it.
    if (pressed || event->keycode == keyboard->repeat_keycode) {
        stop_repeat(keyboard);
    }

    // A binding can focus another surface synchronously. Keep this key
    // out of its enter until we know the press belongs to the client.
    bool handled = release_handled(keyboard, event->keycode);
    if (pressed) {
        // wlroots still delivers key events beyond its keycodes array.
        if (keyboard->handled_count == keyboard->handled_capacity) {
            keyboard->handled = vela_grow(keyboard->handled, &keyboard->handled_capacity, keyboard->handled_count + 1,
                sizeof(*keyboard->handled));
        }
        keyboard->handled[keyboard->handled_count++] = event->keycode;
        handled = false;
    }

    // Sticky Keys must see even the presses Move/Size consumes. Otherwise
    // releasing Ctrl while an arrow is still down counts as a Ctrl tap.
    const bool sticky = vela_a11y_sticky_key(server->a11y, keyboard->wlr, syms, count, pressed);

    // Move/Size owns new presses, except high-priority bindings (Win+L, VT
    // switch, media keys) which always remain reachable.
    if (pressed && server->interaction->keyboard.view && keyboard->wlr->xkb_state) {
        struct vela_press press;
        vela_press_from_state(keyboard->wlr->xkb_state, keycode, &press);
        bool repeats = false;
        if (vela_bindings_handle_priority(keyboard, &press, &repeats)) {
            input->super_tap = false;
            vela_input_hide_super_hints(input);
            if (repeats) {
                start_repeat(keyboard, event->keycode, &press);
            }
            return;
        }
    }
    if (vela_interact_keyboard(server, syms, count, mods, pressed) && pressed) {
        input->super_tap = false;
        vela_input_hide_super_hints(input);
        return;
    }

    // A focused app that keeps the shortcuts (virtual machine, remote desktop)
    // also gets the Super key alone.
    // The polkit dialog turns them off too (vela_focus_is_modal).
    bool inhibited = vela_input_shortcuts_inhibited(input) || server->locked || vela_focus_is_modal(server);
    if (sticky) {
        input->super_tap = false;
        vela_input_hide_super_hints(input);
    }
    bool super = false;
    for (int i = 0; i < count; ++i) {
        super = super || is_super(syms[i]);
    }
    if (pressed && !super) {
        vela_input_hide_super_hints(input);
    }
    if (super && !pressed) {
        vela_input_hide_super_hints(input);
        if (input->super_keyboard == keyboard) {
            input->super_keyboard = NULL;
            if (!inhibited) {
                vela_shell_send(server, "super-released");
            }
        }
    }
    // A pressed key that isn't Super goes to the binding table once,
    // whatever its symbols, even none (F13 in a keymap that leaves it
    // empty): the table matches the key (common/shortcuts/table.c).
    bool try_bindings = pressed && count <= 0;
    if (try_bindings) {
        input->super_tap = false;
    }
    const int number = vela_super_number_index(event->keycode);
    if (number >= 0 && pressed && !inhibited) {
        const uint8_t held = keyboard->wlr->xkb_state ? vela_shortcut_mods(keyboard->wlr->xkb_state) : 0;
        handled = handle_super_number(input, (unsigned)number, held);
    }
    for (int i = 0; i < count; ++i) {
        if (pressed) {
            if (is_super(syms[i]) && !inhibited) {
                input->super_tap = !sticky && (mods & ~WLR_MODIFIER_LOGO) == 0;
                if (input->super_numbers == VELA_SUPER_NUMBERS_APPS) {
                    input->super_keyboard = keyboard;
                    if (input->super_tap) {
                        if (!input->super_timer) {
                            input->super_timer = wl_event_loop_add_timer(server->loop, show_super_hints, input);
                        }
                        if (input->super_timer) {
                            wl_event_source_timer_update(input->super_timer, 500);
                        }
                    }
                }
                continue;
            }
            input->super_tap = false;
            try_bindings = true;
            continue;
        }
        if (is_super(syms[i]) && input->super_tap) {
            input->super_tap = false;
            // The shell may need a full Qt/Wayland map round-trip. Show the
            // taskbar in the current compositor tick after a successful send,
            // without altering the game's fullscreen protocol state.
            if (input->super_opens_start && !inhibited && !vela_shell_retry(server)
                && vela_shell_send(server, "toggle-start")) {
                vela_fullscreen_preview_start(server);
            }
        }
        // Alt released during Alt+Tab: switch to the chosen window.
        if (is_alt(syms[i]) && vela_switcher_active(server) && !server->switcher->gesture) {
            vela_switcher_finish(server, true);
        }
    }
    if (try_bindings && !handled && keyboard->wlr->xkb_state) {
        struct vela_press press;
        vela_press_from_state(keyboard->wlr->xkb_state, keycode, &press);
        bool repeats = false;
        handled = vela_bindings_handle(keyboard, &press, &repeats);
        if (handled && repeats) {
            start_repeat(keyboard, event->keycode, &press);
        }
    }
    // Keep a discarded press in handled until release, even if the next
    // client gets keyboard focus while the key is still down.
    if (pressed && !server->locked && vela_focus_modal_held(server)) {
        return;
    }
    if (!handled) {
        if (pressed) {
            release_handled(keyboard, event->keycode);
        }
        wlr_seat_set_keyboard(server->seat, keyboard->wlr);
        wlr_seat_keyboard_notify_key(server->seat, event->time_msec, event->keycode, event->state);
        if (pressed && server->seat->keyboard_state.focused_client) {
            server->interaction->last_key_serial = wl_display_get_serial(server->display);
            server->interaction->last_key_client = server->seat->keyboard_state.focused_client;
        }
    }
}

static void handle_destroy(struct wl_listener *listener, void *data)
{
    struct vela_keyboard *keyboard = wl_container_of(listener, keyboard, destroy);
    vela_keyboard_destroy(keyboard);
}

struct vela_keyboard *vela_keyboard_create(struct vela_input *input, struct wlr_keyboard *wlr)
{
    struct vela_keyboard *keyboard = VELA_NEW(struct vela_keyboard);
    keyboard->handled_capacity = WLR_KEYBOARD_KEYS_CAP;
    keyboard->handled = VELA_NEW_N(uint32_t, keyboard->handled_capacity);
    keyboard->input = input;
    keyboard->wlr = wlr;
    keyboard->is_virtual = wlr_input_device_get_virtual_keyboard(&wlr->base) != NULL;
    // The first physical keyboard: Num Lock as numlock= says (§7). Later
    // ones take the seat's locks, so plugging one in changes nothing.
    if (!keyboard->is_virtual && !input->locks_known) {
        char path[4096];
        const bool have_path = vela_numlock_path(path, sizeof(path));
        input->num_locked = vela_numlock_initial(input->numlock, have_path ? path : NULL);
        input->caps_locked = false;
        input->locks_known = true;
    }
    struct vela_config settings;
    vela_config_read(&settings);
    vela_keyboard_apply_settings(keyboard, &settings);
    vela_config_finish(&settings);

    vela_listen(&wlr->events.modifiers, &keyboard->modifiers, handle_modifiers);
    vela_listen(&wlr->events.key, &keyboard->key, handle_key);
    vela_listen(&wlr->base.events.destroy, &keyboard->destroy, handle_destroy);

    wlr_seat_set_keyboard(input->server->seat, wlr);
    wl_list_insert(input->keyboards.prev, &keyboard->link);
    return keyboard;
}

void vela_keyboard_destroy(struct vela_keyboard *keyboard)
{
    struct vela_input *input = keyboard->input;
    if (input->super_keyboard == keyboard) {
        input->super_keyboard = NULL;
        input->super_tap = false;
        vela_input_hide_super_hints(input);
    }
    vela_brightness_keyboard_removed(keyboard);
    wl_list_remove(&keyboard->modifiers.link);
    wl_list_remove(&keyboard->key.link);
    wl_list_remove(&keyboard->destroy.link);
    wl_list_remove(&keyboard->link);
    if (keyboard->repeat) {
        wl_event_source_remove(keyboard->repeat);
    }
    struct wlr_seat *seat = input->server->seat;
    // After the last keyboard the seat keeps its capability. Dropping it here
    // would make the focused window inactive: panels would close, and the next
    // keyboard's first key could be lost. No key repeats meanwhile, because
    // wlroots releases the held ones first (wlr_keyboard_finish).
    if (seat && (seat->keyboard_state.keyboard == keyboard->wlr || !seat->keyboard_state.keyboard)
        && !wl_list_empty(&input->keyboards)) {
        struct vela_keyboard *next = wl_container_of(input->keyboards.next, next, link);
        wlr_seat_set_keyboard(seat, next->wlr);
    } else if (seat && input->touch && wl_list_empty(&input->keyboards)) {
        // A touch-only seat keeps sending focus to newly bound clients.
        vela_input_update_capabilities(input);
    }
    free(keyboard->handled);
    free(keyboard);
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_CONFIG_H
#define VELA_CONFIG_H

// Vela's settings that don't concern outputs, in ~/.config/vela/vela.conf:
// key=value lines (# for comments). The Settings app writes them, then sends
// "reload-config" to the compositor.
//
//   screen-off=10            minutes of inactivity (0: never)
//   lock-on-idle=yes         lock before turning off
//   keyboard-layout=it,us    XKB layouts (Win+Space switches to the next)
//   keyboard-variant=,
//   keyboard-options=
//   keyboard-repeat-delay=400  ms before a held key repeats
//   keyboard-repeat-rate=30  repeats per second
//   night-light=no           night light on (quick settings and the schedule
//                            change it too)
//   night-light-temperature=4200  kelvin, 1700-6500 (night-light-strength=0-100
//                            before it, still read without it)
//   night-light-nvidia-fix=no  experiment: render Night light in Vulkan instead of DRM gamma
//   night-light-schedule=no|sunset|hours
//   night-light-from=21:00, night-light-to=07:00
//   color-filters=no         color filter on
//   color-filter=grayscale   grayscale, deuteranopia, protanopia, tritanopia
//   color-filters-shortcut=no  Win+Ctrl+C turns it on and off
//   magnifier-step=100       how much Win+plus zooms in (percent)
//   sticky-keys=no           Shift, Ctrl, Alt and Win stay pressed
//   animation-effects=yes    windows move as they open, close, minimize...
//                            (no: they only fade, briefly)
//   animation-duration=100   50-300: percent of Vela's animation durations
//   tearing=yes              for fullscreen games that ask for it
//   direct-scanout=auto      auto, yes (the same) or no: never put a fullscreen
//                            app's buffer straight on screen (black screen or
//                            glitches in a game); VELA_SCANOUT=0 wins
//   variable-refresh=games   VRR: no, games (fullscreen apps), always
//   mouse-speed=10           1-20, like the Windows pointer
//   mouse-precision=yes      pointer acceleration
//   mouse-primary-button=left|right
//   mouse-scroll-lines=3     lines per wheel notch
//   touchpad=yes, touchpad-with-mouse=yes (stays on with a mouse too)
//   touchpad-speed=10, touchpad-tap=yes, touchpad-natural-scroll=yes
//   touchpad-three-fingers=app  gestures: app, desktop, no
//   touchpad-four-fingers=desktop
//   touchscreen=yes          touchscreens and pens (docs/touch.md §5.10)
//   touchscreen-output=      connector for those not built in, with 2+ outputs
//   touch-hold=yes           press and hold = right click (emulated apps)
//   touch-hold-time=500      300-2000 ms
//   touch-double-tap-time=500  200-1500 ms
//   touch-tolerance=8        4-32 logical px a tap or hold may move
//   touch-indicator=no       show each contact except on the lock screen
//   touchscreen-edge-right=notifications
//   touchscreen-edge-left=task-view
//   touchscreen-edge-bottom=start
//   touchscreen-edge-top=no
//   touchscreen-edge-fullscreen=tab  tab, yes or no
//   touchscreen-three-fingers=app    app, desktop or no
//   touchscreen-four-fingers=desktop
//   language=                catalog code or empty (like the system)
//   polkit-agent=yes         start Vela's polkit agent (docs/polkit-agent.md)
//   brightness=yes           drive the monitors' brightness (docs/brightness.md)
//   update-check=yes         check for updates in the background (docs/updates.md)
//   update-check-interval=24  automatic check frequency in hours (6, 12, 24, 48, 168)
//
// The old Italian names are still read (legacy_names.h).

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

// The file as read: one entry per key (for repeated keys the last line wins).
// Each entry is a single allocation, "key\0value".
struct vela_config_entry {
    char *key;
    const char *value; // inside the same allocation as key
};

struct vela_config {
    struct vela_config_entry *entries;
    int count;
    int capacity;
};

// Reads vela.conf (a missing or unreadable file, or a read error partway
// through, gives an empty list: the defaults). Free with vela_config_finish.
void vela_config_read(struct vela_config *config);
void vela_config_finish(struct vela_config *config);

// The key's value, or `fallback` if it's missing.
const char *vela_config_get(const struct vela_config *config, const char *key, const char *fallback);
// "yes"/"1"/"true"; `fallback` if missing or empty.
bool vela_config_flag(const struct vela_config *config, const char *key, bool fallback);

// Changes one key in the file and leaves the rest as it is (comments too): for
// what is also turned on outside Settings (quick settings, shortcuts).
void vela_config_write(const char *key, const char *value);
// Checked variant for callers that must report persistence failures. Fails,
// and leaves the file as it is, when the file exists but cannot be read.
bool vela_config_write_checked(const char *key, const char *value);

// Rewrites vela.conf with the English names of keys and values if it still has
// the old Italian ones. At startup.
void vela_config_migrate(void);

// Reading a file that Vela may later rewrite (docs/memory-allocation-policy.md,
// "getline"). Only a missing file is an empty one: a file that exists but
// cannot be opened or read to the end must never be rewritten from what was
// read, or the user's settings are lost.
//
// Opens a regular file through checked path components (path_security.h).
// Symlink aliases are supported; parent traversal, control characters and
// special files are rejected. NULL with *missing true means ENOENT; all
// other failures leave *missing false. The descriptor is close-on-exec.
FILE *vela_config_open(const char *path, bool *missing);
// One line, as getline: 1 with *length set, 0 at a clean end of the file,
// -1 on a read error (I/O). No memory for the line aborts (vela_oom).
int vela_read_line(FILE *file, char **line, size_t *capacity, ssize_t *length);

// A streaming reader owns its file and line buffer. Only call next and
// finish when file is non-NULL. Discard partial results if finish fails.
// A missing file is distinct from an error.
struct vela_reader {
    FILE *file;
    bool missing;
    char *line;
    size_t capacity;
    ssize_t length;
    int status;
    const char *value;
};

struct vela_reader vela_reader_open(const char *path);
// Strip the final LF. The line remains valid until the next step.
bool vela_reader_next(struct vela_reader *reader);
bool vela_reader_finish(struct vela_reader *reader);
// For .ini files, also strip CRLF. Each step returns a section line
// (including brackets, value NULL) or a key and its full value.
bool vela_ini_next(struct vela_reader *reader);

// The values of some keys in a [section] of an .ini or .desktop file (for
// repeated keys the last line wins); values[i] stays empty if the key is
// missing. false when the file cannot be opened or read to the end, with
// every value empty rather than a mix.
bool vela_ini_read(const char *path, const char *section, const char *const *keys, char (*values)[256], int count);

// $XDG_CONFIG_HOME/vela/<name> (or ~/.config/vela/<name>); name NULL: the
// directory. false if the directory is unknown or the path doesn't fit in
// `size`.
bool vela_config_path(const char *name, char *out, size_t size);

#endif

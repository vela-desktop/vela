// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Persistent, root-controlled uinput instrument. The private stdin pipe
// accepts fixed F24/desktop actions and quit; no paths or shell commands.
#include <libevdev/libevdev.h>
#include <libevdev/libevdev-uinput.h>
#include <linux/input.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static unsigned long long now(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time)) exit(1);
    return (unsigned long long)time.tv_sec * 1000000000ull + time.tv_nsec;
}
static int key(struct libevdev_uinput *input, unsigned code, int value)
{
    int result = libevdev_uinput_write_event(input, EV_KEY, code, value);
    if (result != 0) return result;
    return libevdev_uinput_write_event(input, EV_SYN, SYN_REPORT, 0);
}
static int pulse(struct libevdev_uinput *input, unsigned code)
{
    int press = key(input, code, 1);
    int release = key(input, code, 0);
    return press ? press : release;
}
static int point(const char *command, unsigned coordinates[2])
{
    if (strncmp(command, "point ", 6)) return 0;
    const unsigned char *p = (const unsigned char *)command + 6;
    for (unsigned axis = 0; axis < 2; ++axis) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!isdigit(*p)) return 0;
        unsigned value = 0;
        while (isdigit(*p)) {
            unsigned digit = *p++ - '0';
            if (value > 6553 || (value == 6553 && digit > 5)) return 0;
            value = value * 10 + digit;
        }
        coordinates[axis] = value;
        if (axis == 0 && *p != ' ' && *p != '\t') return 0;
    }
    while (isspace(*p)) ++p;
    return *p == '\0';
}
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        puts("Usage: vela-bench-input [--desktop]\n"
             "Private stdin, one command per line; no paths or shell commands.\n"
             "Calibration (linux-uinput-f24-v1): pulse quit\n"
             "Desktop (linux-uinput-fixed-desktop-v1) adds: launcher escape enter search close desktop "
             "snap-left snap-right maximize restore maximize-toggle alt-tab-begin alt-tab-end window-menu "
             "window-menu-plasma workspace-next workspace-previous workspace-first-plasma "
             "workspace-second-plasma down up point X Y (0..65535)\n"
             "Pointer capability: repeatable-parking at 0 32768");
        return 0;
    }
    int desktop = argc == 2 && !strcmp(argv[1], "--desktop");
    if ((argc != 1 && !desktop) || getuid() || geteuid()) {
        fputs("vela-bench-input: explicit root instrument invocation required\n", stderr);
        return 1;
    }
    struct libevdev *device = libevdev_new();
    struct libevdev_uinput *input = NULL;
    if (!device) return 1;
    libevdev_set_name(device, desktop ? "Vela benchmark desktop input" : "Vela benchmark calibration keyboard");
    libevdev_set_id_bustype(device, BUS_VIRTUAL);
    int setup = libevdev_enable_event_type(device, EV_KEY);
    // Advertise a normal keyboard so udev/libinput classifies it correctly;
    // Calibration emits only F24; desktop mode adds fixed shortcut actions.
    for (int key = KEY_ESC; key <= KEY_SPACE; ++key) setup |= libevdev_enable_event_code(device, EV_KEY, key, NULL);
    if (desktop) {
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_LEFTMETA, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_LEFTALT, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_F1, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_F2, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_F3, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_F4, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_LEFT, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_RIGHT, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_UP, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_DOWN, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, KEY_PAGEUP, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, BTN_LEFT, NULL);
        setup |= libevdev_enable_event_code(device, EV_KEY, BTN_RIGHT, NULL);
        setup |= libevdev_enable_event_type(device, EV_ABS);
        const struct input_absinfo axis = { .minimum = 0, .maximum = 65535, .resolution = 100 };
        setup |= libevdev_enable_event_code(device, EV_ABS, ABS_X, &axis);
        setup |= libevdev_enable_event_code(device, EV_ABS, ABS_Y, &axis);
        // Dedicated absolute pointer: no relative axes and no touchpad/tool
        // capabilities. Coordinates cover the controlled primary-only output.
        setup |= libevdev_enable_property(device, INPUT_PROP_DIRECT);
    }
    if (setup || libevdev_enable_event_code(device, EV_KEY, KEY_F24, NULL)
        || libevdev_uinput_create_from_device(device, LIBEVDEV_UINPUT_OPEN_MANAGED, &input)) {
        fputs("vela-bench-input: cannot create uinput instrument\n", stderr);
        libevdev_free(device);
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *syspath = libevdev_uinput_get_syspath(input);
    if (!syspath) {
        libevdev_uinput_destroy(input);
        libevdev_free(device);
        return 1;
    }
    printf("{\"event\":\"uinput-ready\",\"method\":\"%s\",\"clock\":\"CLOCK_MONOTONIC\",\"sysfs\":\"%s\"}\n",
        desktop ? "linux-uinput-fixed-desktop-v1" : "linux-uinput-f24-v1", syspath);
    char command[80];
    unsigned count = 0;
    int failed = 0;
    while (fgets(command, sizeof(command), stdin)) {
        if (!strcmp(command, "quit\n")) break;
        if (++count > 1000) {
            failed = 1;
            break;
        }
        unsigned long long before = now();
        int result = 0;
        if (!strcmp(command, "pulse\n"))
            result = pulse(input, KEY_F24);
        else if (desktop && !strcmp(command, "launcher\n"))
            result = pulse(input, KEY_LEFTMETA);
        else if (desktop && !strcmp(command, "alt-tab-begin\n")) {
            result = key(input, KEY_LEFTALT, 1);
            result |= pulse(input, KEY_TAB);
        } else if (desktop && !strcmp(command, "alt-tab-end\n"))
            result = key(input, KEY_LEFTALT, 0);
        else if (desktop && (!strcmp(command, "window-menu\n") || !strcmp(command, "window-menu-plasma\n"))) {
            result = key(input, KEY_LEFTALT, 1);
            result |= pulse(input, !strcmp(command, "window-menu\n") ? KEY_SPACE : KEY_F3);
            result |= key(input, KEY_LEFTALT, 0);
        } else if (desktop && (!strcmp(command, "workspace-next\n") || !strcmp(command, "workspace-previous\n"))) {
            result = key(input, KEY_LEFTMETA, 1);
            result |= key(input, KEY_LEFTCTRL, 1);
            result |= pulse(input, !strcmp(command, "workspace-next\n") ? KEY_RIGHT : KEY_LEFT);
            result |= key(input, KEY_LEFTCTRL, 0);
            result |= key(input, KEY_LEFTMETA, 0);
        } else if (desktop
            && (!strcmp(command, "workspace-first-plasma\n") || !strcmp(command, "workspace-second-plasma\n"))) {
            result = key(input, KEY_LEFTCTRL, 1);
            result |= pulse(input, !strcmp(command, "workspace-first-plasma\n") ? KEY_F1 : KEY_F2);
            result |= key(input, KEY_LEFTCTRL, 0);
        } else if (desktop && !strcmp(command, "escape\n"))
            result = pulse(input, KEY_ESC);
        else if (desktop && !strcmp(command, "enter\n"))
            result = pulse(input, KEY_ENTER);
        else if (desktop && !strcmp(command, "down\n"))
            result = key(input, BTN_LEFT, 1);
        else if (desktop && !strcmp(command, "up\n"))
            result = key(input, BTN_LEFT, 0);
        else if (desktop
            && (!strcmp(command, "snap-left\n") || !strcmp(command, "snap-right\n") || !strcmp(command, "maximize\n")
                || !strcmp(command, "restore\n") || !strcmp(command, "maximize-toggle\n"))) {
            // Vela uses Up/Down; Plasma's default maximize action toggles
            // with PageUp. PageDown minimizes rather than restoring there.
            unsigned code = !strcmp(command, "snap-left\n") ? KEY_LEFT
                : !strcmp(command, "snap-right\n")          ? KEY_RIGHT
                : !strcmp(command, "maximize\n")            ? KEY_UP
                : !strcmp(command, "restore\n")             ? KEY_DOWN
                                                            : KEY_PAGEUP;
            result = key(input, KEY_LEFTMETA, 1);
            result |= pulse(input, code);
            result |= key(input, KEY_LEFTMETA, 0);
        } else if (desktop && !strcmp(command, "desktop\n")) {
            result = key(input, KEY_LEFTMETA, 1);
            result |= pulse(input, KEY_D);
            result |= key(input, KEY_LEFTMETA, 0);
        } else if (desktop && !strcmp(command, "close\n")) {
            result = key(input, KEY_LEFTALT, 1);
            result |= pulse(input, KEY_F4);
            result |= key(input, KEY_LEFTALT, 0);
        } else if (desktop && !strcmp(command, "search\n")) {
            // Unique fixture search token, fixed US physical keys. Sessions
            // with another effective layout must fail launch verification.
            const unsigned codes[] = { KEY_V, KEY_E, KEY_L, KEY_A, KEY_B, KEY_E, KEY_N, KEY_C, KEY_H, KEY_S, KEY_C,
                KEY_E, KEY_N, KEY_E };
            for (unsigned i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i) result |= pulse(input, codes[i]);
        } else if (desktop) {
            unsigned coordinates[2];
            if (!point(command, coordinates)) {
                failed = 1;
                break;
            }
            // Linux drops unchanged absolute axes. A scale change can move
            // the cursor without changing the last coordinates on this device.
            if (coordinates[0] == 0 && coordinates[1] == 32768) {
                result = libevdev_uinput_write_event(input, EV_ABS, ABS_X, 0);
                result |= libevdev_uinput_write_event(input, EV_ABS, ABS_Y, 32767);
                result |= libevdev_uinput_write_event(input, EV_SYN, SYN_REPORT, 0);
            }
            result |= libevdev_uinput_write_event(input, EV_ABS, ABS_X, coordinates[0]);
            result |= libevdev_uinput_write_event(input, EV_ABS, ABS_Y, coordinates[1]);
            result |= libevdev_uinput_write_event(input, EV_SYN, SYN_REPORT, 0);
        } else {
            failed = 1;
            break;
        }
        unsigned long long after = now();
        if (result) {
            failed = 1;
            break;
        }
        printf("{\"event\":\"injected\",\"action_id\":%u,\"before_monotonic_ns\":%llu,\"after_monotonic_ns\":%llu}\n",
            count, before, after);
    }
    if (ferror(stdin)) failed = 1;
    if (desktop) {
        key(input, BTN_LEFT, 0);
        key(input, KEY_LEFTMETA, 0);
        key(input, KEY_LEFTALT, 0);
        key(input, KEY_LEFTCTRL, 0);
    }
    libevdev_uinput_destroy(input);
    libevdev_free(device);
    return failed;
}

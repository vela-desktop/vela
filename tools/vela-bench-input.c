// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Persistent, root-controlled uinput instrument. The private stdin pipe
// accepts only an F24 pulse and quit.
#include <libevdev/libevdev.h>
#include <libevdev/libevdev-uinput.h>
#include <linux/input.h>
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
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        puts("Usage: vela-bench-input\nPrivate stdin accepts pulse (F24) or quit.");
        return 0;
    }
    if (argc != 1 || getuid() || geteuid()) {
        fputs("vela-bench-input: explicit root instrument invocation required\n", stderr);
        return 1;
    }
    struct libevdev *device = libevdev_new();
    struct libevdev_uinput *input = NULL;
    if (!device) return 1;
    libevdev_set_name(device, "Vela benchmark calibration keyboard");
    libevdev_set_id_bustype(device, BUS_VIRTUAL);
    int setup = libevdev_enable_event_type(device, EV_KEY);
    // Advertise a normal keyboard so udev/libinput classifies it correctly;
    // The stdin protocol emits only F24.
    for (int key = KEY_ESC; key <= KEY_SPACE; ++key) setup |= libevdev_enable_event_code(device, EV_KEY, key, NULL);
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
    printf("{\"event\":\"uinput-ready\",\"method\":\"linux-uinput-f24-v1\",\"clock\":\"CLOCK_MONOTONIC\",\"sysfs\":\"%"
           "s\"}\n",
        syspath);
    char command[80];
    unsigned count = 0;
    int failed = 0;
    while (fgets(command, sizeof(command), stdin)) {
        if (!strcmp(command, "quit\n")) break;
        if (++count > 1000) {
            failed = 1;
            break;
        }
        if (strcmp(command, "pulse\n")) {
            failed = 1;
            break;
        }
        unsigned long long before = now();
        int result = pulse(input, KEY_F24);
        unsigned long long after = now();
        if (result) {
            failed = 1;
            break;
        }
        printf("{\"event\":\"injected\",\"action_id\":%u,\"before_monotonic_ns\":%llu,\"after_monotonic_ns\":%llu}\n",
            count, before, after);
    }
    if (ferror(stdin)) failed = 1;
    libevdev_uinput_destroy(input);
    libevdev_free(device);
    return failed;
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <errno.h>
#include <pipewire/pipewire.h>
#include <string.h>
#include <unistd.h>

struct command_input {
    struct pw_main_loop* loop;
    void (*command)(void*, const char*);
    void* data;
    char input[256];
    size_t input_length;
};

static void on_stdin(void* data, int fd, uint32_t mask)
{
    struct command_input* in = data;
    if (mask & (SPA_IO_ERR | SPA_IO_HUP) && !(mask & SPA_IO_IN)) {
        pw_main_loop_quit(in->loop);
        return;
    }
    const ssize_t n = read(fd, in->input + in->input_length, sizeof(in->input) - 1 - in->input_length);
    if (n <= 0) {
        if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
            pw_main_loop_quit(in->loop);
        }
        return;
    }
    in->input_length += (size_t)n;
    in->input[in->input_length] = '\0';
    char* start = in->input;
    for (char* end; (end = strchr(start, '\n'));) {
        *end = '\0';
        in->command(in->data, start);
        start = end + 1;
    }
    in->input_length = strlen(start);
    memmove(in->input, start, in->input_length + 1);
    if (in->input_length == sizeof(in->input) - 1) {
        in->input_length = 0; // a line that long is no command
    }
}

static void on_signal(void* data, int signal)
{
    (void)signal;
    pw_main_loop_quit(data);
}

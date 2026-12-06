// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "test_input.h"

#include "alloc/alloc.h"
#include "buffer.h"
#include "command_parse.h"
#include "input.h"
#include "server.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/interfaces/wlr_tablet_tool.h>
#include <wlr/interfaces/wlr_touch.h>
#include <wlr/util/log.h>

struct test_device {
    struct wl_list link; // vela_test_input_devices.devices
    char name[VELA_TEST_INPUT_NAME];
    bool pen;
    struct wlr_touch touch;
    struct wlr_tablet tablet;
    struct wlr_tablet_tool tool;
    uint64_t fingers; // the ids down, one bit each
    bool proximity;
    double x, y; // the pen's position, 0-1
};

struct vela_test_input_devices {
    struct wl_list devices; // test_device.link
};

static const struct wlr_touch_impl touch_impl = { .name = "vela-test-touch" };
static const struct wlr_tablet_impl tablet_impl = { .name = "vela-test-pen" };

static uint32_t now_msec(void)
{
    return (uint32_t)(vela_now_ns() / VELA_NS_PER_MS);
}

static struct test_device *find(struct vela_test_input_devices *devices, const char *name)
{
    struct test_device *device;
    wl_list_for_each(device, &devices->devices, link)
    {
        if (strcmp(device->name, name) == 0) {
            return device;
        }
    }
    return NULL;
}

static void device_remove(struct test_device *device)
{
    wl_list_remove(&device->link);
    if (device->pen) {
        wl_signal_emit_mutable(&device->tool.events.destroy, &device->tool);
        wlr_tablet_finish(&device->tablet); // its destroy signal: touch.c lets go of it
    } else {
        wlr_touch_finish(&device->touch);
    }
    free(device);
}

static void touch_frame(struct test_device *device)
{
    wl_signal_emit_mutable(&device->touch.events.frame, NULL);
}

static const char *touch_command(struct test_device *device, const struct vela_test_input *command)
{
    const uint64_t bit = UINT64_C(1) << command->id;
    switch (command->verb) {
    case VELA_TEST_INPUT_DOWN: {
        if (device->fingers & bit) {
            return "that finger is already down";
        }
        device->fingers |= bit;
        struct wlr_touch_down_event event = {
            .touch = &device->touch,
            .time_msec = now_msec(),
            .touch_id = command->id,
            .x = command->x,
            .y = command->y,
        };
        wl_signal_emit_mutable(&device->touch.events.down, &event);
        touch_frame(device);
        return NULL;
    }
    case VELA_TEST_INPUT_MOVE: {
        if (!(device->fingers & bit)) {
            return "that finger is not down";
        }
        struct wlr_touch_motion_event event = {
            .touch = &device->touch,
            .time_msec = now_msec(),
            .touch_id = command->id,
            .x = command->x,
            .y = command->y,
        };
        wl_signal_emit_mutable(&device->touch.events.motion, &event);
        touch_frame(device);
        return NULL;
    }
    case VELA_TEST_INPUT_UP: {
        if (!(device->fingers & bit)) {
            return "that finger is not down";
        }
        device->fingers &= ~bit;
        struct wlr_touch_up_event event = { .touch = &device->touch, .time_msec = now_msec(), .touch_id = command->id };
        wl_signal_emit_mutable(&device->touch.events.up, &event);
        touch_frame(device);
        return NULL;
    }
    case VELA_TEST_INPUT_CANCEL:
        // Every finger down, as palm rejection does.
        for (int id = 0; id < 64; ++id) {
            if (device->fingers & (UINT64_C(1) << id)) {
                struct wlr_touch_cancel_event event = {
                    .touch = &device->touch, .time_msec = now_msec(), .touch_id = id
                };
                wl_signal_emit_mutable(&device->touch.events.cancel, &event);
            }
        }
        device->fingers = 0;
        touch_frame(device);
        return NULL;
    default: return "not a touchscreen command";
    }
}

static void pen_axis(struct test_device *device, uint32_t axes, const struct vela_test_input *command)
{
    struct wlr_tablet_tool_axis_event event = {
        .tablet = &device->tablet,
        .tool = &device->tool,
        .time_msec = now_msec(),
        .updated_axes = axes,
        .x = device->x,
        .y = device->y,
        .pressure = command->value,
        .distance = command->value,
        .rotation = command->value,
        .tilt_x = command->x,
        .tilt_y = command->y,
    };
    wl_signal_emit_mutable(&device->tablet.events.axis, &event);
}

static void pen_proximity(struct test_device *device, bool in)
{
    device->proximity = in;
    struct wlr_tablet_tool_proximity_event event = {
        .tablet = &device->tablet,
        .tool = &device->tool,
        .time_msec = now_msec(),
        .x = device->x,
        .y = device->y,
        .state = in ? WLR_TABLET_TOOL_PROXIMITY_IN : WLR_TABLET_TOOL_PROXIMITY_OUT,
    };
    wl_signal_emit_mutable(&device->tablet.events.proximity, &event);
}

static const char *pen_command(struct test_device *device, const struct vela_test_input *command)
{
    if (command->verb != VELA_TEST_INPUT_IN && command->verb != VELA_TEST_INPUT_TOOL && !device->proximity) {
        return "the pen is not in proximity";
    }
    switch (command->verb) {
    case VELA_TEST_INPUT_IN:
        device->x = command->x;
        device->y = command->y;
        pen_proximity(device, true);
        return NULL;
    case VELA_TEST_INPUT_OUT: pen_proximity(device, false); return NULL;
    case VELA_TEST_INPUT_MOVE: {
        struct vela_test_input none = { 0 };
        device->x = command->x;
        device->y = command->y;
        pen_axis(device, WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y, &none);
        return NULL;
    }
    case VELA_TEST_INPUT_TIP:
    case VELA_TEST_INPUT_UP: {
        struct wlr_tablet_tool_tip_event event = {
            .tablet = &device->tablet,
            .tool = &device->tool,
            .time_msec = now_msec(),
            .x = device->x,
            .y = device->y,
            .state = command->verb == VELA_TEST_INPUT_TIP ? WLR_TABLET_TOOL_TIP_DOWN : WLR_TABLET_TOOL_TIP_UP,
        };
        wl_signal_emit_mutable(&device->tablet.events.tip, &event);
        return NULL;
    }
    case VELA_TEST_INPUT_BUTTON: {
        struct wlr_tablet_tool_button_event event = {
            .tablet = &device->tablet,
            .tool = &device->tool,
            .time_msec = now_msec(),
            .button = command->button,
            .state = command->pressed ? WLR_BUTTON_PRESSED : WLR_BUTTON_RELEASED,
        };
        wl_signal_emit_mutable(&device->tablet.events.button, &event);
        return NULL;
    }
    case VELA_TEST_INPUT_TOOL: {
        // A different end of the pen: out of proximity and back, as hardware
        // reports it.
        bool in = device->proximity;
        if (in) {
            pen_proximity(device, false);
        }
        device->tool.type = command->eraser ? WLR_TABLET_TOOL_TYPE_ERASER : WLR_TABLET_TOOL_TYPE_PEN;
        if (in) {
            pen_proximity(device, true);
        }
        return NULL;
    }
    case VELA_TEST_INPUT_PRESSURE: pen_axis(device, WLR_TABLET_TOOL_AXIS_PRESSURE, command); return NULL;
    case VELA_TEST_INPUT_DISTANCE: pen_axis(device, WLR_TABLET_TOOL_AXIS_DISTANCE, command); return NULL;
    case VELA_TEST_INPUT_ROTATION: pen_axis(device, WLR_TABLET_TOOL_AXIS_ROTATION, command); return NULL;
    case VELA_TEST_INPUT_TILT:
        pen_axis(device, WLR_TABLET_TOOL_AXIS_TILT_X | WLR_TABLET_TOOL_AXIS_TILT_Y, command);
        return NULL;
    default: return "not a pen command";
    }
}

static const char *add(
    struct vela_server *server, struct vela_test_input_devices *devices, const struct vela_test_input *command)
{
    if (find(devices, command->name)) {
        return "a test device with that name exists";
    }
    struct test_device *device = VELA_NEW(struct test_device);
    snprintf(device->name, sizeof(device->name), "%s", command->name);
    device->pen = command->pen;
    wl_list_insert(devices->devices.prev, &device->link);
    struct wlr_input_device *base = NULL;
    if (device->pen) {
        wlr_tablet_init(&device->tablet, &tablet_impl, device->name);
        device->tool.type = WLR_TABLET_TOOL_TYPE_PEN;
        device->tool.pressure = device->tool.tilt = device->tool.distance = device->tool.rotation = true;
        wl_signal_init(&device->tool.events.destroy);
        base = &device->tablet.base;
    } else {
        wlr_touch_init(&device->touch, &touch_impl, device->name);
        base = &device->touch.base;
    }
    vela_input_add_test_device(server->input, base, command->internal);
    return NULL;
}

void vela_test_input_command(
    struct vela_server *server, const struct vela_test_input *command, struct vela_buffer *reply)
{
    if (!server->test_input) {
        server->test_input = VELA_NEW(struct vela_test_input_devices);
        wl_list_init(&server->test_input->devices);
    }
    struct vela_test_input_devices *devices = server->test_input;
    const char *error = NULL;
    if (command->verb == VELA_TEST_INPUT_ADD) {
        error = add(server, devices, command);
    } else {
        struct test_device *device = find(devices, command->name);
        if (!device || device->pen != command->pen) {
            error = command->pen ? "no test pen with that name" : "no test touchscreen with that name";
        } else if (command->verb == VELA_TEST_INPUT_REMOVE) {
            device_remove(device);
        } else {
            error = device->pen ? pen_command(device, command) : touch_command(device, command);
        }
    }
    if (error) {
        wlr_log(WLR_ERROR, "%s %s: %s", command->pen ? "test-pen" : "test-touch", command->name, error);
        vela_buffer_appendf(reply, "{\"ok\":false,\"error\":\"%s\"}", error);
    } else {
        vela_buffer_append(reply, "{\"ok\":true}");
    }
}

void vela_test_input_destroy(struct vela_server *server)
{
    struct vela_test_input_devices *devices = server->test_input;
    if (!devices) {
        return;
    }
    struct test_device *device, *next;
    wl_list_for_each_safe(device, next, &devices->devices, link)
    {
        device_remove(device);
    }
    free(devices);
    server->test_input = NULL;
}

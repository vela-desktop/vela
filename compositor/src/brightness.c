// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "brightness.h"

#include "../../brightness/src/tuning.h"
#include "alloc/alloc.h"
#include "backlight_choice.h"
#include "brightness_model.h"
#include "buffer.h"
#include "command.h"
#include "config.h"
#include "input.h"
#include "keyboard.h"
#include "listen.h"
#include "output.h"
#include "process.h"
#include "server.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/drm.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>

#define WATCHDOG_MS 5000 // a transaction busy this long is a hung transfer (§6)
#define STOP_KILL_MS 5000 // a helper told to go and still there is killed
#define QUICK_CRASH_S 5.0 // an exit this soon after starting is a quick crash
#define QUICK_CRASHES 3 // ... and after this many in a row it isn't relaunched
#define HELPER_LINE_MAX 128 // the helper's VELA_LINE_MAX

// One vela-brightness process. It outlives its output when the output goes
// away: until it has exited, no other one starts for its target.
struct helper {
    struct wl_list link; // vela_brightness.helpers
    struct vela_brightness *brightness;
    struct vela_brightness_output *owner; // NULL: its output is gone, waiting for it to exit
    char target[96]; // DRM connector (DDC) or backlight device
    struct vela_child child;
    int fd; // our end of the socketpair; -1 once closed
    struct wl_event_source *source;
    struct wl_event_source *timer; // the watchdog while busy; after a stop, the SIGKILL
    char line[HELPER_LINE_MAX + 1];
    size_t length;
    bool overlong;
    bool hung; // killed by the watchdog
    // What it was told (the helper starts powered, active, without live sync).
    bool power, session, live;
};

// Only while waiting for a one-shot read. Bound the queue even for
// synthetic input faster than the keyboard's maximum repeat rate (100 Hz).
#define SAMPLE_MS 1500
#define MAX_STEPS ((SAMPLE_MS + VELA_WAKE_MS) / 10 + 1)

struct key_step {
    const struct vela_keyboard *keyboard;
    int direction;
};

struct vela_brightness_output {
    struct wl_list link; // vela_brightness.outputs
    struct vela_brightness *brightness;
    struct vela_output *output;
    char connector[96]; // the DRM connector, "card1-DP-3", or the output's name
    const char *mechanism; // "ddc" or "backlight" (§5.1)
    char target[96]; // what the helper drives: the connector, or the backlight device
    struct vela_brightness_model model;
    struct helper *helper; // NULL: none running
    uint64_t instance; // changes on replacement, session loss and sleep
    uint64_t sample;
    int64_t deadline_ns;
    bool waking;
    struct wl_event_source *timeout;
    struct key_step steps[MAX_STEPS];
    size_t count;
    uint32_t baseline;
    const struct vela_keyboard *writer; // only while a key's set is pending
    // Not started again (watchdog, crash loop) until the output is plugged in
    // again, wakes up, the session becomes active again, or Settings probes.
    bool held;
    int quick_crashes;
    bool was_powered;
    struct wl_listener commit;
};

struct vela_brightness {
    struct vela_server *server;
    bool enabled;
    bool fake;
    // Where backlights are looked for: /sys, the tests' tree with fake
    // monitors (VELA_BRIGHTNESS_SYSFS), or nowhere with fake monitors alone.
    char sysfs[PATH_MAX];
    char command[PATH_MAX + 2];
    struct wl_list outputs; // vela_brightness_output.link
    struct wl_list helpers; // helper.link
    bool live;
    bool session_active;
    bool firmware_keys;
    uint64_t serial;
    uint64_t osd_serial;
    struct vela_brightness_output *osd;
    struct wl_listener session_active_changed;
    struct wl_event_source *sync;
    char *published; // the last JSON line sent to watchers
};

static void schedule_sync(struct vela_brightness *brightness);
static void cancel_keys(struct vela_brightness_output *output);
static void sampled(struct vela_brightness_output *output, const char *line);

// Two percentage points, rounded to the nearest native step. The helper
// still applies the panel minimum and OLED rules before a write.
static uint32_t step(uint32_t value, uint32_t max, int direction)
{
    uint32_t delta = (uint32_t)(((uint64_t)max + 25) / 50);
    if (!delta) {
        delta = 1;
    }
    if (direction > 0) {
        return max - value < delta ? max : value + delta;
    }
    return value < delta ? 0 : value - delta;
}

static uint32_t stepped(const struct vela_brightness_output *output, uint32_t value, size_t start)
{
    for (size_t i = start; i < output->count; ++i) {
        value = step(value, output->model.max, output->steps[i].direction);
    }
    return value;
}

// --------------------------------------------------------------- publish --

void vela_brightness_json(struct vela_server *server, struct vela_buffer *json)
{
    vela_buffer_append(json, "{\"outputs\":[");
    bool first = true;
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        if (!output->brightness || !server->brightness->enabled) {
            continue;
        }
        if (!first) {
            vela_buffer_append(json, ",");
        }
        const struct vela_brightness_output *entry = output->brightness;
        vela_brightness_model_json(&entry->model, output->wlr->name, output->wlr->description, entry->mechanism, json);
        first = false;
    }
    vela_buffer_append(json, "]");
    const struct vela_brightness *brightness = server->brightness;
    const struct vela_brightness_output *osd = brightness ? brightness->osd : NULL;
    if (osd && brightness->enabled && !server->locked) {
        const struct vela_brightness_model *model = &osd->model;
        vela_buffer_append(json, ",\"osd\":{\"name\":");
        vela_buffer_append_json(json, osd->output->wlr->name);
        vela_buffer_appendf(json, ",\"serial\":%" PRIu64 ",\"value\":", brightness->osd_serial);
        if (vela_brightness_model_ready(model)) {
            uint32_t raw = model->target;
            if (osd->sample && !brightness->firmware_keys) {
                raw = stepped(osd, osd->baseline < model->max ? osd->baseline : model->max, 0);
            }
            vela_buffer_appendf(json, "%.9g", (double)raw / model->max);
        } else {
            vela_buffer_append(json, "null");
        }
        vela_buffer_appendf(json, ",\"pending\":%s}", osd->sample || model->pending ? "true" : "false");
    }
    vela_buffer_append(json, "}");
}

// Watchers get the whole state again when what they would see changed.
static void publish(struct vela_brightness *brightness)
{
    struct vela_buffer json = { 0 };
    vela_brightness_json(brightness->server, &json);
    const char *text = vela_buffer_text(&json);
    if (!brightness->published || strcmp(brightness->published, text) != 0) {
        free(brightness->published);
        brightness->published = vela_strdup(text);
        vela_commands_notify(brightness->server, "brightness");
    }
    vela_buffer_finish(&json);
}

// ---------------------------------------------------------------- helpers --

static void close_socket(struct helper *helper)
{
    if (helper->source) {
        wl_event_source_remove(helper->source);
        helper->source = NULL;
    }
    if (helper->fd >= 0) {
        close(helper->fd);
        helper->fd = -1;
    }
}

static void helper_free(struct helper *helper)
{
    close_socket(helper);
    if (helper->timer) {
        wl_event_source_remove(helper->timer);
    }
    wl_list_remove(&helper->link);
    free(helper);
}

static void fail(struct vela_brightness_output *output)
{
    vela_brightness_model_fail(&output->model);
    cancel_keys(output);
    publish(output->brightness);
}

static void kill_helper(struct helper *helper, int signal)
{
    if (helper->child.pid > 0) {
        kill(helper->child.pid, signal);
    }
}

// The helper goes away with its output; no line of its is read any more.
static void stop_helper(struct vela_brightness_output *output)
{
    struct helper *helper = output->helper;
    if (!helper) {
        return;
    }
    output->helper = NULL;
    helper->owner = NULL;
    close_socket(helper);
    kill_helper(helper, SIGTERM);
    wl_event_source_timer_update(helper->timer, STOP_KILL_MS);
}

static void send_line(struct helper *helper, const char *line)
{
    if (helper->fd < 0 || !*line) {
        return;
    }
    size_t length = strlen(line);
    ssize_t done = send(helper->fd, line, length, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (done == (ssize_t)length) {
        return;
    }
    // Lines are a few bytes: a socket that can't take one belongs to a helper
    // that stopped reading long ago.
    wlr_log(WLR_ERROR, "Brightness %s: the helper doesn't read its lines: stopping it", helper->target);
    helper->hung = true;
    close_socket(helper);
    kill_helper(helper, SIGKILL);
    if (helper->owner) {
        fail(helper->owner);
    }
}

static void log_state(struct vela_brightness_output *output, const char *before)
{
    const char *now = vela_brightness_model_state_name(&output->model);
    if (strcmp(before, now) == 0) {
        return;
    }
    if (output->model.known) {
        wlr_log(WLR_INFO, "Brightness %s: %s (%u/%u)", output->output->wlr->name, now, output->model.confirmed,
            output->model.max);
    } else {
        wlr_log(WLR_INFO, "Brightness %s: %s", output->output->wlr->name, now);
    }
}

static void helper_line(struct helper *helper, const char *line)
{
    struct vela_brightness_output *output = helper->owner;
    if (!output) {
        return;
    }
    if (strncmp(line, "sampled ", 8) == 0 || strncmp(line, "waking ", 7) == 0) {
        sampled(output, line);
        return;
    }
    const char *before = vela_brightness_model_state_name(&output->model);
    switch (vela_brightness_model_line(&output->model, line)) {
    case VELA_BRIGHTNESS_LINE_INVALID:
        wlr_log(WLR_ERROR, "Brightness %s: unknown line \"%s\"", helper->target, line);
        break;
    case VELA_BRIGHTNESS_LINE_BUSY:
        wl_event_source_timer_update(helper->timer, WATCHDOG_MS);
        break;
    case VELA_BRIGHTNESS_LINE_IDLE:
        wl_event_source_timer_update(helper->timer, 0);
        break;
    case VELA_BRIGHTNESS_LINE_UNCHANGED:
        break;
    case VELA_BRIGHTNESS_LINE_CHANGED:
        if (!output->model.pending) {
            output->writer = NULL;
        }
        if (!vela_brightness_model_ready(&output->model)) {
            cancel_keys(output);
        }
        log_state(output, before);
        publish(output->brightness);
        break;
    }
}

static int handle_readable(int fd, uint32_t mask, void *data)
{
    struct helper *helper = data;
    char bytes[512];
    ssize_t n;
    while (helper->fd >= 0 && (n = read(helper->fd, bytes, sizeof(bytes))) > 0) {
        for (ssize_t i = 0; i < n && helper->fd >= 0; ++i) {
            char c = bytes[i];
            if (c == '\n') {
                if (!helper->overlong) {
                    helper->line[helper->length] = '\0';
                    helper_line(helper, helper->line);
                }
                helper->length = 0;
                helper->overlong = false;
            } else if (helper->length == HELPER_LINE_MAX) {
                helper->overlong = true;
            } else if (!helper->overlong) {
                helper->line[helper->length++] = c;
            }
        }
    }
    if (helper->fd >= 0 && (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR))) {
        close_socket(helper); // it is going: its exit comes through the pidfd
    }
    return 0;
}

static int handle_timer(void *data)
{
    struct helper *helper = data;
    if (!helper->owner) {
        wlr_log(WLR_ERROR, "Brightness %s: the helper didn't go away: killing it", helper->target);
        kill_helper(helper, SIGKILL);
        return 0;
    }
    // A transfer that hangs (§6): this output only; the others don't notice.
    wlr_log(WLR_ERROR, "Brightness %s: a transaction took more than %d s: killing the helper", helper->target,
        WATCHDOG_MS / 1000);
    helper->hung = true;
    close_socket(helper);
    kill_helper(helper, SIGKILL);
    fail(helper->owner);
    return 0;
}

static void helper_exited(struct vela_child *child, int status)
{
    struct helper *helper = wl_container_of(child, helper, child);
    struct vela_brightness_output *output = helper->owner;
    double uptime = (vela_now_ns() - child->started_ns) / 1e9;
    bool hung = helper->hung;
    struct vela_brightness *brightness = helper->brightness;
    helper_free(helper);
    // A new output on the same target may be waiting for this one to go.
    schedule_sync(brightness);
    if (!output) {
        return;
    }
    output->helper = NULL;
    cancel_keys(output);
    char reason[64];
    if (WIFSIGNALED(status)) {
        snprintf(reason, sizeof(reason), "signal %s", strsignal(WTERMSIG(status)));
    } else {
        snprintf(reason, sizeof(reason), "code %d", WEXITSTATUS(status));
    }
    output->quick_crashes = uptime < QUICK_CRASH_S ? output->quick_crashes + 1 : 0;
    if (hung) {
        output->held = true;
    } else if (output->quick_crashes >= QUICK_CRASHES) {
        wlr_log(WLR_ERROR, "Brightness %s: vela-brightness keeps exiting (%s): not restarting it", output->connector,
            reason);
        output->held = true;
        fail(output);
    } else {
        wlr_log(WLR_ERROR, "Brightness %s: vela-brightness exited (%s): restarting it", output->connector, reason);
    }
}

static bool connector_in_use(struct vela_brightness *brightness, const char *target)
{
    struct helper *helper;
    wl_list_for_each (helper, &brightness->helpers, link) {
        if (strcmp(helper->target, target) == 0) {
            return true;
        }
    }
    return false;
}

static void start_helper(struct vela_brightness_output *output)
{
    struct vela_brightness *brightness = output->brightness;
    struct vela_server *server = brightness->server;
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) {
        wlr_log_errno(WLR_ERROR, "Brightness %s: socketpair", output->connector);
        output->held = true;
        fail(output);
        return;
    }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    struct helper *helper = VELA_NEW(struct helper);
    helper->brightness = brightness;
    helper->fd = fds[0];
    helper->power = helper->session = true;
    snprintf(helper->target, sizeof(helper->target), "%s", output->target);
    wl_list_insert(brightness->helpers.prev, &helper->link);
    helper->timer = wl_event_loop_add_timer(server->loop, handle_timer, helper);
    vela_child_init(&helper->child, "vela-brightness", SIGTERM, -1);
    helper->child.keep_fd = fds[1];
    helper->child.exited = helper_exited;

    char command[sizeof(brightness->command) + 192];
    // Without its timer the helper has no watchdog: don't start it.
    bool ok = helper->timer
        && vela_format(command, sizeof(command), "VELA_BRIGHTNESS_FD=%d exec %s %s '%s'", fds[1],
            brightness->command, output->mechanism, output->target)
        && vela_child_start(&helper->child, server->loop, command);
    close(fds[1]);
    if (ok) {
        helper->source = wl_event_loop_add_fd(server->loop, helper->fd, WL_EVENT_READABLE, handle_readable, helper);
        if (!helper->source) {
            // Started but unreadable: end and reap it before its watch goes.
            wlr_log_errno(WLR_ERROR, "Brightness %s: can't watch the helper", output->connector);
            kill(helper->child.pid, SIGKILL);
            waitpid(helper->child.pid, NULL, 0);
            vela_child_stop(&helper->child);
            ok = false;
        }
    }
    if (!ok) {
        // Not started, or started and not watched: without our end it exits.
        vela_child_stop(&helper->child);
        helper_free(helper);
        output->held = true;
        fail(output);
        return;
    }
    helper->owner = output;
    output->helper = helper;
    vela_brightness_model_restart(&output->model);
    publish(brightness);
}

// ------------------------------------------------------------------- sync --

// What each output's helper should be doing, after anything changed: started
// or stopped, and told about power, the session and live sync.
static void sync_output(struct vela_brightness_output *output)
{
    struct vela_brightness *brightness = output->brightness;
    struct vela_output *out = output->output;
    bool powered = out->powered;
    if (powered && !output->was_powered) {
        output->held = false; // a wake-up
        output->quick_crashes = 0;
    }
    output->was_powered = powered;
    // Off for idle, the helper stays (and stays quiet); disabled in Settings,
    // it goes.
    output->model.off = !out->wlr->enabled || !powered;
    bool wanted = brightness->enabled && (out->wlr->enabled || !powered);
    if (!wanted) {
        if (output->helper) {
            stop_helper(output);
            vela_brightness_model_restart(&output->model);
        }
        return;
    }
    if (!output->helper && !output->held && !connector_in_use(brightness, output->target)) {
        start_helper(output);
    }
    struct helper *helper = output->helper;
    if (!helper) {
        return;
    }
    if (helper->power != powered) {
        helper->power = powered;
        send_line(helper, powered ? "power on\n" : "power off\n");
    }
    if (helper->fd >= 0 && helper->session != brightness->session_active) {
        helper->session = brightness->session_active;
        send_line(helper, helper->session ? "session active\n" : "session inactive\n");
    }
    if (helper->fd >= 0 && helper->live != brightness->live) {
        helper->live = brightness->live;
        send_line(helper, helper->live ? "live on\n" : "live off\n");
    }
}

static void sync_all(void *data)
{
    struct vela_brightness *brightness = data;
    brightness->sync = NULL;
    struct vela_brightness_output *output;
    wl_list_for_each (output, &brightness->outputs, link) {
        sync_output(output);
    }
    publish(brightness);
}

static void schedule_sync(struct vela_brightness *brightness)
{
    if (!brightness->sync) {
        brightness->sync = VELA_MUST(wl_event_loop_add_idle(brightness->server->loop, sync_all, brightness));
    }
}

static void handle_commit(struct wl_listener *listener, void *data)
{
    struct vela_brightness_output *output = wl_container_of(listener, output, commit);
    const struct wlr_output_event_commit *event = data;
    if (event->state->committed & WLR_OUTPUT_STATE_ENABLED) {
        if (!event->state->enabled) {
            cancel_keys(output);
        } else {
            // Back on (a wake-up, or Settings): worth another helper, even if
            // it was off for less than a turn of the loop.
            output->held = false;
            output->quick_crashes = 0;
        }
        schedule_sync(output->brightness); // after vela_output_set_powered has noted why
    }
}

static void handle_session_active(struct wl_listener *listener, void *data)
{
    struct vela_brightness *brightness = wl_container_of(listener, brightness, session_active_changed);
    bool active = brightness->server->session->active;
    if (active && !brightness->session_active) {
        struct vela_brightness_output *output;
        wl_list_for_each (output, &brightness->outputs, link) {
            output->held = false;
            output->quick_crashes = 0;
        }
    }
    brightness->session_active = active;
    if (!active) {
        vela_brightness_cancel_keys(brightness->server);
    }
    schedule_sync(brightness);
}

// --------------------------------------------------------------- outputs --

// The DRM connector, as sysfs names it: "card1-DP-3".
static bool drm_connector(struct wlr_output *wlr, char *out, size_t size)
{
    int fd = wlr_backend_get_drm_fd(wlr->backend);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) != 0 || !S_ISCHR(info.st_mode)) {
        return false;
    }
    char link[64];
    char target[PATH_MAX];
    snprintf(link, sizeof(link), "/sys/dev/char/%u:%u", major(info.st_rdev), minor(info.st_rdev));
    ssize_t length = readlink(link, target, sizeof(target) - 1);
    if (length <= 0) {
        return false;
    }
    target[length] = '\0';
    const char *card = strrchr(target, '/');
    card = card ? card + 1 : target;
    return strncmp(card, "card", 4) == 0 && vela_format(out, size, "%s-%s", card, wlr->name);
}

void vela_brightness_output_added(struct vela_output *output)
{
    struct vela_brightness *brightness = output->server->brightness;
    if (!brightness || output->brightness) {
        return;
    }
    struct wlr_output *wlr = output->wlr;
    bool drm = wlr_output_is_drm(wlr);
    if (!drm && !brightness->fake) {
        return; // nested or headless: no monitor of ours behind it
    }
    struct vela_brightness_output *entry = VELA_NEW(struct vela_brightness_output);
    entry->brightness = brightness;
    entry->instance = ++brightness->serial;
    entry->output = output;
    entry->was_powered = output->powered;
    if (!drm || !drm_connector(wlr, entry->connector, sizeof(entry->connector))) {
        if (drm) {
            wlr_log(WLR_ERROR, "Brightness %s: can't find its DRM card", wlr->name);
        }
        snprintf(entry->connector, sizeof(entry->connector), "%s", wlr->name);
    }
    // A built-in screen's backlight, otherwise DDC/CI (§5.1).
    entry->mechanism = "ddc";
    snprintf(entry->target, sizeof(entry->target), "%s", entry->connector);
    char device[96];
    if (brightness->sysfs[0] && vela_backlight_choose(brightness->sysfs, entry->connector, device, sizeof(device))) {
        entry->mechanism = "backlight";
        snprintf(entry->target, sizeof(entry->target), "%s", device);
        wlr_log(WLR_INFO, "Brightness %s: backlight %s", wlr->name, device);
    }
    vela_brightness_model_init(&entry->model);
    vela_listen(&wlr->events.commit, &entry->commit, handle_commit);
    wl_list_insert(brightness->outputs.prev, &entry->link);
    output->brightness = entry;
    schedule_sync(brightness);
}

void vela_brightness_output_removed(struct vela_output *output)
{
    struct vela_brightness_output *entry = output->brightness;
    if (!entry) {
        return;
    }
    if (entry->brightness->osd == entry) {
        entry->brightness->osd = NULL;
    }
    if (entry->timeout) {
        wl_event_source_remove(entry->timeout);
    }
    stop_helper(entry);
    wl_list_remove(&entry->commit.link);
    wl_list_remove(&entry->link);
    output->brightness = NULL;
    struct vela_brightness *brightness = entry->brightness;
    free(entry);
    publish(brightness);
}

static struct vela_brightness_output *find_output(struct vela_server *server, const char *name)
{
    struct vela_output *output = vela_output_named(server, name);
    return output ? output->brightness : NULL;
}

// ------------------------------------------------------- brightness keys --

static void drop_sample(struct vela_brightness_output *output)
{
    output->sample = 0;
    output->waking = false;
    output->count = 0;
    if (output->timeout) {
        wl_event_source_timer_update(output->timeout, 0);
    }
}

static int sample_timeout(void *data)
{
    struct vela_brightness_output *output = data;
    drop_sample(output);
    // Stop repeating too. A later tap must start from a fresh read.
    output->instance = ++output->brightness->serial;
    publish(output->brightness);
    return 0;
}

static void cancel_write(struct vela_brightness_output *output)
{
    if (!output->writer) {
        return;
    }
    output->writer = NULL;
    if (output->model.pending) {
        output->model.pending = false;
        output->model.target = output->model.confirmed;
        if (output->helper) {
            char line[64];
            snprintf(line, sizeof(line), "cancel %" PRIu64 "\n", output->model.seq);
            send_line(output->helper, line);
        }
    }
}

static void cancel_keys(struct vela_brightness_output *output)
{
    output->instance = ++output->brightness->serial;
    drop_sample(output);
    cancel_write(output);
}

void vela_brightness_cancel_keys(struct vela_server *server)
{
    struct vela_brightness *brightness = server->brightness;
    if (brightness) {
        struct vela_brightness_output *output;
        wl_list_for_each(output, &brightness->outputs, link)
        {
            cancel_keys(output);
        }
        brightness->osd = NULL;
        publish(brightness);
    }
}

void vela_brightness_keyboard_removed(struct vela_keyboard *keyboard)
{
    struct vela_brightness *brightness = keyboard->input->server->brightness;
    if (!brightness) {
        return;
    }
    bool changed = false;
    struct vela_brightness_output *output;
    wl_list_for_each(output, &brightness->outputs, link)
    {
        size_t kept = 0;
        for (size_t i = 0; i < output->count; ++i) {
            if (output->steps[i].keyboard != keyboard) {
                output->steps[kept++] = output->steps[i];
            }
        }
        if (kept != output->count) {
            changed = true;
            output->count = kept;
            if (!kept) {
                drop_sample(output);
            }
        }
        if (output->writer == keyboard) {
            changed = true;
            cancel_write(output);
        }
    }
    if (changed) {
        publish(brightness);
    }
}

// Both the wheel and the keys end here. An absolute slider request
// supersedes any relative steps still awaiting their baseline.
static bool set_target(struct vela_brightness_output *output, double value, const struct vela_keyboard *writer)
{
    char line[64];
    if (!vela_brightness_model_set(&output->model, value, line, sizeof(line))) {
        return false;
    }
    output->writer = writer;
    if (output->helper) {
        send_line(output->helper, line);
    }
    return true;
}

static bool can_step(const struct vela_brightness_output *output)
{
    return output->brightness->enabled && output->brightness->session_active && output->output->powered
        && output->output->wlr->enabled && output->helper && output->helper->fd >= 0
        && vela_brightness_model_ready(&output->model);
}

static void sampled(struct vela_brightness_output *output, const char *line)
{
    bool waking = line[0] == 'w';
    char expected[64];
    snprintf(expected, sizeof(expected), "%s %" PRIu64, waking ? "waking" : "sampled", output->sample);
    if (!output->sample || strcmp(expected, line) != 0) {
        return;
    }
    int64_t now = vela_now_ns();
    if (now >= output->deadline_ns) {
        sample_timeout(output);
        return;
    }
    if (waking) {
        // Allow the helper's mandatory quiet period once. Repeats and
        // retries must never extend the original read budget further.
        if (!output->waking) {
            output->waking = true;
            output->deadline_ns += VELA_WAKE_MS * VELA_NS_PER_MS;
            int ms = (int)((output->deadline_ns - now + VELA_NS_PER_MS - 1) / VELA_NS_PER_MS);
            if (wl_event_source_timer_update(output->timeout, ms) < 0) {
                sample_timeout(output);
            }
        }
        return;
    }
    if (can_step(output) && !output->brightness->firmware_keys) {
        const struct vela_brightness_model *model = &output->model;
        // A built-in panel may already have applied this exact step in
        // firmware. Other changes supply a new baseline, never a new press.
        bool applied = strcmp(output->mechanism, "backlight") == 0 && output->baseline <= model->max
            && step(output->baseline, model->max, output->steps[0].direction) == model->confirmed;
        uint32_t raw = stepped(output, model->confirmed, applied ? 1 : 0);
        const struct vela_keyboard *writer = output->steps[output->count - 1].keyboard;
        drop_sample(output);
        set_target(output, (double)raw / model->max, writer);
    } else {
        drop_sample(output);
    }
    publish(output->brightness);
}

// No round trip through the shell or lookup by connector name. The token
// dies with the helper, display, seat or sleep epoch. An outstanding read
// is owned by that same instance and gets discarded on every such change.
static bool request_step(struct vela_keyboard *keyboard, bool repeat)
{
    struct vela_brightness *brightness = keyboard->input->server->brightness;
    if (!brightness || !brightness->enabled || !brightness->session_active) {
        return false;
    }
    struct vela_brightness_output *output;
    wl_list_for_each(output, &brightness->outputs, link)
    {
        if (output->instance != keyboard->brightness_instance) {
            continue;
        }
        brightness->osd = brightness->server->locked ? NULL : output;
        brightness->osd_serial = ++brightness->serial;
        // This press may itself have woken the display. Notify the existing
        // helper before sampling, ahead of the scheduled idle callback.
        if (output->model.off && output->helper && output->output->powered && output->output->wlr->enabled) {
            sync_output(output);
        }
        if (!can_step(output)) {
            publish(brightness);
            return false;
        }
        int direction = keyboard->brightness_direction;
        if (!output->sample && !brightness->firmware_keys && (repeat || output->model.pending)) {
            uint32_t raw = step(output->model.target, output->model.max, direction);
            set_target(output, (double)raw / output->model.max, keyboard);
        } else {
            if (!output->sample) {
                if (!output->timeout) {
                    output->timeout = wl_event_loop_add_timer(brightness->server->loop, sample_timeout, output);
                }
                if (!output->timeout || wl_event_source_timer_update(output->timeout, SAMPLE_MS) < 0) {
                    publish(brightness);
                    return false;
                }
                output->deadline_ns = vela_now_ns() + SAMPLE_MS * VELA_NS_PER_MS;
                output->sample = keyboard->brightness_press;
                output->baseline = output->model.confirmed;
                char line[64];
                snprintf(line, sizeof(line), "sample %" PRIu64 "\n", output->sample);
                send_line(output->helper, line);
            }
            if (output->sample && output->count < MAX_STEPS) {
                output->steps[output->count++] = (struct key_step) { keyboard, direction };
            }
        }
        publish(brightness);
        return true;
    }
    return false;
}

void vela_brightness_press(struct vela_keyboard *keyboard, int direction)
{
    struct vela_server *server = keyboard->input->server;
    struct vela_output *target = vela_output_at(server, server->cursor->x, server->cursor->y);
    // Even an unavailable target must consume repeats, never retarget them.
    keyboard->brightness_press = server->brightness ? ++server->brightness->serial : 1;
    keyboard->brightness_instance = target && target->brightness ? target->brightness->instance : 0;
    keyboard->brightness_direction = direction;
    if (!request_step(keyboard, false)) {
        keyboard->brightness_instance = 0;
    }
}

bool vela_brightness_repeat(struct vela_keyboard *keyboard)
{
    return request_step(keyboard, true);
}

// ------------------------------------------------------------- commands --

bool vela_brightness_set(struct vela_server *server, const char *name, double value)
{
    struct vela_brightness_output *output = server->brightness ? find_output(server, name) : NULL;
    if (!output) {
        return false;
    }
    if (output->sample && value >= 0 && value <= 1) {
        drop_sample(output);
        publish(output->brightness);
    }
    if (!set_target(output, value, NULL)) {
        return false;
    }
    publish(output->brightness);
    return true;
}

void vela_brightness_probe(struct vela_server *server, const char *name)
{
    struct vela_brightness_output *output = server->brightness ? find_output(server, name) : NULL;
    if (!output) {
        return;
    }
    if (output->held) {
        // Settings is showing this output: worth another helper.
        output->held = false;
        output->quick_crashes = 0;
        schedule_sync(output->brightness);
    }
    if (output->helper) {
        send_line(output->helper, "probe\n");
    }
}

void vela_brightness_live(struct vela_server *server, bool on)
{
    struct vela_brightness *brightness = server->brightness;
    if (brightness && brightness->live != on) {
        brightness->live = on;
        schedule_sync(brightness);
    }
}

// ------------------------------------------------------------- lifetime --

void vela_brightness_load_settings(struct vela_server *server)
{
    struct vela_brightness *brightness = server->brightness;
    if (!brightness) {
        return;
    }
    bool was = brightness->enabled;
    struct vela_config settings;
    vela_config_read(&settings);
    bool firmware = strcmp(vela_config_get(&settings, "brightness-keys", "vela"), "firmware") == 0;
    bool on = vela_config_flag(&settings, "brightness", true);
    vela_config_finish(&settings);
    if (brightness->firmware_keys != firmware || !on) {
        vela_brightness_cancel_keys(server);
    }
    brightness->firmware_keys = firmware;
    brightness->enabled = false;
    const char *fake = getenv("VELA_BRIGHTNESS_FAKE");
    brightness->fake = fake && *fake;
    // With fake monitors, never a real backlight: only the tests' tree.
    const char *tree = getenv("VELA_BRIGHTNESS_SYSFS");
    snprintf(brightness->sysfs, sizeof(brightness->sysfs), "%s",
        !brightness->fake ? "/sys" : tree && *tree ? tree : "");
    const char *custom = getenv("VELA_BRIGHTNESS");
    if (custom && *custom) {
        if (strcmp(custom, "0") != 0) {
            brightness->enabled = vela_format(brightness->command, sizeof(brightness->command), "%s", custom);
        }
    } else if (server->session || brightness->fake) {
        if (!on) {
            wlr_log(WLR_INFO, "Brightness disabled in vela.conf");
        } else if (vela_find_program(
                       "vela-brightness", "brightness", brightness->command, sizeof(brightness->command))) {
            brightness->enabled = true;
        }
    }
    if (brightness->enabled != was) {
        wlr_log(WLR_INFO, "Brightness: %s", brightness->enabled ? brightness->command : "off");
    }
    schedule_sync(brightness);
}

void vela_brightness_start(struct vela_server *server)
{
    struct vela_brightness *brightness = VELA_NEW(struct vela_brightness);
    brightness->server = server;
    brightness->session_active = !server->session || server->session->active;
    wl_list_init(&brightness->outputs);
    wl_list_init(&brightness->helpers);
    wl_list_init(&brightness->session_active_changed.link);
    if (server->session) {
        vela_listen(&server->session->events.active, &brightness->session_active_changed, handle_session_active);
    }
    server->brightness = brightness;
    vela_brightness_load_settings(server);
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        vela_brightness_output_added(output);
    }
}

void vela_brightness_destroy(struct vela_server *server)
{
    struct vela_brightness *brightness = server->brightness;
    if (!brightness) {
        return;
    }
    // Without telling the watchers: the session is ending.
    struct vela_brightness_output *output, *next_output;
    wl_list_for_each_safe (output, next_output, &brightness->outputs, link) {
        if (output->timeout) {
            wl_event_source_remove(output->timeout);
        }
        stop_helper(output);
        wl_list_remove(&output->commit.link);
        wl_list_remove(&output->link);
        output->output->brightness = NULL;
        free(output);
    }
    struct helper *helper, *next;
    wl_list_for_each_safe (helper, next, &brightness->helpers, link) {
        kill_helper(helper, SIGTERM);
        vela_child_stop(&helper->child);
        helper_free(helper);
    }
    wl_list_remove(&brightness->session_active_changed.link);
    if (brightness->sync) {
        wl_event_source_remove(brightness->sync);
    }
    free(brightness->published);
    free(brightness);
    server->brightness = NULL;
}

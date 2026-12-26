// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Linked only into vela-compositor-region-fail. Wrap the native region
// operations to identify the caller and fail an actual growth request in
// that operation. The region implementation handles the failure itself.
// The test build keeps one rectangle inline so a small window move exercises
// the same slow paths as a highly fragmented scene.

#include "alloc/alloc.h"
#include "output.h"
#include "region_wlr.h"
#include "render/renderer.h"
#include "scene/frame.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The test passes a directory descriptor. Its fixed file "region-fail"
// contains "<pid> <operation> <skip> <id>". Skip counts allocating calls of
// that operation in this process. A new id starts the count over.
static bool should_fail(const char *operation)
{
    const char *value = getenv("VELA_TEST_REGION_FAIL_DIR");
    char *end = NULL;
    long directory = value && *value ? strtol(value, &end, 10) : -1;
    if (!end || *end || directory < 0 || directory > INT_MAX) {
        return false;
    }
    int fd = openat((int)directory, "region-fail", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char text[96];
    ssize_t length = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (length <= 0) {
        return false;
    }
    text[length] = '\0';
    long pid;
    char name[32];
    unsigned long skip, id;
    if (sscanf(text, "%ld %31s %lu %lu", &pid, name, &skip, &id) != 4 || pid != (long)getpid()
        || strcmp(name, operation) != 0) {
        return false;
    }
    static unsigned long trigger_id, skipped;
    if (id != trigger_id) {
        trigger_id = id;
        skipped = 0;
    }
    if (skipped < skip) {
        ++skipped;
        return false;
    }
    if (unlinkat((int)directory, "region-fail", 0) < 0) {
        return false;
    }
    fprintf(stderr, "region-fail: injected %s failure (case %lu)\n", operation, id);
    return true;
}

static _Thread_local const char *current_operation;

void *__real_vela_try_realloc(void *ptr, size_t count, size_t size);

void *__wrap_vela_try_realloc(void *ptr, size_t count, size_t size)
{
    if (current_operation) {
        // A single call can grow its destination more than once.
        const char *operation = current_operation;
        current_operation = NULL;
        int saved = errno;
        if (should_fail(operation)) {
            errno = ENOMEM;
            return NULL;
        }
        errno = saved;
    }
    return __real_vela_try_realloc(ptr, count, size);
}

#define INJECT(operation, call)                                                                                        \
    do {                                                                                                               \
        const char *previous = current_operation;                                                                      \
        current_operation = operation;                                                                                 \
        bool ok = call;                                                                                                \
        current_operation = previous;                                                                                  \
        return ok;                                                                                                     \
    } while (0)

bool __real_vela_region_union(struct vela_region *, const struct vela_region *, const struct vela_region *);
bool __real_vela_region_intersect(struct vela_region *, const struct vela_region *, const struct vela_region *);
bool __real_vela_region_subtract(struct vela_region *, const struct vela_region *, const struct vela_region *);
bool __real_vela_region_union_rect(struct vela_region *, const struct vela_region *, int, int, unsigned, unsigned);
bool __real_vela_region_from_wlr(struct vela_region *, const pixman_region32_t *);

bool __wrap_vela_region_union(struct vela_region *dest, const struct vela_region *a, const struct vela_region *b)
{
    INJECT("union", __real_vela_region_union(dest, a, b));
}

bool __wrap_vela_region_intersect(struct vela_region *dest, const struct vela_region *a, const struct vela_region *b)
{
    INJECT("intersect", __real_vela_region_intersect(dest, a, b));
}

bool __wrap_vela_region_subtract(struct vela_region *dest, const struct vela_region *a, const struct vela_region *b)
{
    INJECT("subtract", __real_vela_region_subtract(dest, a, b));
}

bool __wrap_vela_region_union_rect(
    struct vela_region *dest, const struct vela_region *source, int x, int y, unsigned width, unsigned height)
{
    INJECT("union_rect", __real_vela_region_union_rect(dest, source, x, y, width, height));
}

bool __wrap_vela_region_from_wlr(struct vela_region *dest, const pixman_region32_t *source)
{
    INJECT("from_wlr", __real_vela_region_from_wlr(dest, source));
}

// The black lock backdrop is a single rectangle and never needs to grow.
// Inject the other possible failure here, an invalid result from wlroots
// after rotating the ring, without changing its buffer history.
bool __real_vela_region_rotate_buffer(struct vela_region *, struct wlr_damage_ring *, struct wlr_buffer *);

bool __wrap_vela_region_rotate_buffer(struct vela_region *dest, struct wlr_damage_ring *ring, struct wlr_buffer *buffer)
{
    bool ok = __real_vela_region_rotate_buffer(dest, ring, buffer);
    if (ok && should_fail("rotate")) {
        vela_region_set_size(dest, -1);
        return false;
    }
    return ok;
}

// A late failure is only found after the pass has been drawn. The lock
// must wait for the next safe frame, even when this submission succeeds.
bool __real_vela_pass_submit(struct vela_pass *, struct vela_pass_result *);
void __real_vela_server_output_rendered(struct vela_server *, struct vela_output *);

bool __wrap_vela_pass_submit(struct vela_pass *pass, struct vela_pass_result *result)
{
    bool ok = __real_vela_pass_submit(pass, result);
    if (ok && should_fail("draw")) {
        vela_region_ok(false);
    }
    return ok;
}

void __wrap_vela_server_output_rendered(struct vela_server *server, struct vela_output *output)
{
    if (output->wlr->enabled && output->frame->damage_unknown) {
        fprintf(stderr, "region-fail: unsafe frame reported to the lock\n");
    }
    __real_vela_server_output_rendered(server, output);
}

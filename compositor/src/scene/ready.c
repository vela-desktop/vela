// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "scene/ready.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "util.h"

#include <linux/dma-buf.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <wlr/render/dmabuf.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>
#include <xf86drm.h>

// Bound held commits per surface and per client so a client with never-signaled
// fences cannot exhaust file descriptors or starve other clients.
#define VELA_READY_MAX_PER_SURFACE 8
#define VELA_READY_MAX_PER_CLIENT 32
#define VELA_READY_MAX_TOTAL 256
#define VELA_READY_MAX_SUBSURFACE_VISITS 512

struct gate;
struct held;

// Dependency of a parent's held commit on a synchronized child's held commit.
struct child_wait {
    struct wl_list parent_link; // parent->deps
    struct wl_list child_link; // child->dependents
    struct held *parent;
    struct held *child;
};

// Implicit: one sync_file per dmabuf, in the event loop.
struct held_file {
    struct held *owner;
    int fd;
    struct wl_event_source *source;
};

// A held commit: applied when all its fences (and synchronized children) have
// signaled.
struct held {
    struct wl_list link; // gate.held, in commit order
    struct gate *gate;
    uint32_t seq;
    bool locked;
    int remaining; // fences + synchronized child commits not signaled yet
    // Explicit: the acquire point on the app's timeline.
    struct wlr_drm_syncobj_timeline_waiter waiter;
    bool waiting;
    struct held_file files[WLR_DMABUF_MAX_PLANES];
    int file_count;
    struct wl_list deps; // child_wait.parent_link
    struct wl_list dependents; // child_wait.child_link
};

// The per-surface state, hung as an addon on the wlr_surface.
struct gate {
    struct wlr_addon addon;
    struct wl_list link; // ready->gates
    struct vela_ready *ready;
    struct wlr_surface *surface;
    struct wl_client *client;
    struct wl_listener client_commit;
    struct wl_list held; // struct held.link
    int held_count;
    bool role_checked;
    bool xdg;
    uint64_t visited_gen;
};

static void disarm(struct held_file *file)
{
    if (file->source) {
        wl_event_source_remove(file->source);
        file->source = NULL;
    }
    if (file->fd >= 0) {
        close(file->fd);
        file->fd = -1;
    }
}

static void signaled(struct held *held);

// Pops the first node from `head`, updating `head->next` directly and leaving
// the popped link self-referential so wl_list_remove() on it is a safe no-op.
static inline struct wl_list *list_pop_front(struct wl_list *head)
{
    struct wl_list *first = head->next;
    if (first == head) {
        return NULL;
    }
    struct wl_list *second = first->next;
    head->next = second;
    second->prev = head;
    first->next = first;
    first->prev = first;
    return first;
}

// Detaches `held`, frees its own resources, and moves its dependents onto
// `notify` WITHOUT unlinking `wait->parent_link`. Keeping `wait` linked in
// `parent->deps` makes draining `notify` safe even if an earlier parent
// notification destroys another pending parent.
static void held_detach(struct held *held, struct wl_list *notify)
{
    if (held->waiting) {
        wlr_drm_syncobj_timeline_waiter_finish(&held->waiter);
    }
    for (int i = 0; i < held->file_count; ++i) {
        disarm(&held->files[i]);
    }
    struct child_wait *wait, *tmp;
    wl_list_for_each_safe(wait, tmp, &held->deps, parent_link)
    {
        wl_list_remove(&wait->parent_link);
        wl_list_remove(&wait->child_link);
        free(wait);
    }
    wl_list_for_each_safe(wait, tmp, &held->dependents, child_link)
    {
        wl_list_remove(&wait->child_link);
        wl_list_insert(notify->prev, &wait->child_link);
    }
    if (held->locked) {
        --held->gate->ready->held_now;
        --held->gate->held_count;
    }
    wl_list_remove(&held->link);
    free(held);
}

static void drain_notify(struct wl_list *notify)
{
    struct wl_list *link;
    while ((link = list_pop_front(notify)) != NULL) {
        struct child_wait *wait = wl_container_of(link, wait, child_link);
        struct held *parent = wait->parent;
        wl_list_remove(&wait->parent_link);
        free(wait);
        signaled(parent);
    }
}

// The surface dies with its states queued: stop waiting without unlocking them
// (wlroots throws them away), then notify waiting parent commits.
static void handle_surface_destroy(struct wlr_addon *addon)
{
    struct gate *gate = wl_container_of(addon, gate, addon);
    struct wl_list *link;
    while ((link = list_pop_front(&gate->held)) != NULL) {
        struct held *held = wl_container_of(link, held, link);
        struct wl_list notify;
        wl_list_init(&notify);
        held_detach(held, &notify);
        drain_notify(&notify);
    }
    wl_list_remove(&gate->link);
    wl_list_remove(&gate->client_commit.link);
    wlr_addon_finish(addon);
    free(gate);
}

static const struct wlr_addon_interface gate_addon = {
    .name = "vela-ready-commits",
    .destroy = handle_surface_destroy,
};

// One fence less; at the last one the commit applies. Unlock this surface
// BEFORE notifying waiting parents so that when a parent's commit unlocks its
// synchronized subsurface (subsurface_handle_parent_commit), the child's cached
// lock count reaches 0 and applies atomically with the parent.
static void signaled(struct held *held)
{
    if (--held->remaining > 0) {
        return;
    }
    struct wlr_surface *surface = held->gate->surface;
    uint32_t seq = held->seq;
    struct wl_list notify;
    wl_list_init(&notify);
    held_detach(held, &notify);
    wlr_surface_unlock_cached(surface, seq);
    drain_notify(&notify);
}

static void handle_syncobj_ready(struct wlr_drm_syncobj_timeline_waiter *waiter)
{
    struct held *held = wl_container_of(waiter, held, waiter);
    wlr_drm_syncobj_timeline_waiter_finish(waiter); // wlroots allows it in its callback
    held->waiting = false;
    signaled(held);
}

static int handle_file_ready(int fd, uint32_t mask, void *data)
{
    struct held_file *file = data;
    struct held *held = file->owner;
    // A signaled sync_file stays readable: it must be detached at once, or the
    // event loop would count it again.
    disarm(file);
    signaled(held);
    return 0;
}

// The linux-drm-syncobj-v1 state of the incoming commit. wlroots exposes only
// the current one (wlr_linux_drm_syncobj_v1_get_surface_state); the incoming
// one is the state of the same synced object for surface->pending. The object
// is recognized because its current state is the one wlroots returns. The list
// of synced objects is private in wlroots 0.20: if it changes, compilation
// stops here.
static struct wlr_linux_drm_syncobj_surface_v1_state *pending_syncobj(struct wlr_surface *surface)
{
    struct wlr_linux_drm_syncobj_surface_v1_state *current = wlr_linux_drm_syncobj_v1_get_surface_state(surface);
    if (!current) {
        return NULL;
    }
    struct wlr_surface_synced *synced;
    wl_list_for_each (synced, &surface->WLR_PRIVATE.synced, link) {
        if (wlr_surface_synced_get_state(synced, &surface->current) == current) {
            return wlr_surface_synced_get_state(synced, &surface->pending);
        }
    }
    return NULL;
}

// Explicit: wait for the point to be signaled (wlroots only waits for it to
// materialize). false if it's already ready or can't be waited for.
static bool wait_syncobj(struct held *held, struct wlr_linux_drm_syncobj_surface_v1_state *sync,
    struct wl_event_loop *loop)
{
    bool ready = false;
    if (!wlr_drm_syncobj_timeline_check(sync->acquire_timeline, sync->acquire_point,
            DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, &ready)
        || ready) {
        return false;
    }
    if (!wlr_drm_syncobj_timeline_waiter_init(&held->waiter, sync->acquire_timeline, sync->acquire_point, 0, loop,
            handle_syncobj_ready)) {
        return false; // the frame will wait for the GPU, as before
    }
    held->waiting = true;
    held->remaining = 1;
    return true;
}

// Implicit: the dmabuf write fences, those readers must wait for, one per
// distinct descriptor.
static void wait_dmabuf(struct held *held, struct wlr_buffer *buffer, struct wl_event_loop *loop)
{
    struct wlr_dmabuf_attributes dmabuf;
    if (!wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
        return; // shared memory: already ready
    }
    for (int i = 0; i < dmabuf.n_planes; ++i) {
        int fd = dmabuf.fd[i];
        bool seen = false;
        for (int j = 0; j < i && !seen; ++j) {
            seen = dmabuf.fd[j] == fd;
        }
        if (seen) {
            continue;
        }
        struct dma_buf_export_sync_file request = { .flags = DMA_BUF_SYNC_READ, .fd = -1 };
        if (ioctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) != 0 || request.fd < 0) {
            continue;
        }
        struct pollfd poll_fd = { .fd = request.fd, .events = POLLIN };
        if (poll(&poll_fd, 1, 0) > 0) {
            close(request.fd); // already signaled
            continue;
        }
        struct held_file *file = &held->files[held->file_count];
        *file = (struct held_file) { held, request.fd, NULL };
        file->source = wl_event_loop_add_fd(loop, request.fd, WL_EVENT_READABLE, handle_file_ready, file);
        if (!file->source) {
            close(request.fd);
            continue;
        }
        ++held->file_count;
        ++held->remaining;
    }
}

static void release_oldest(struct gate *gate)
{
    struct wl_list *link = list_pop_front(&gate->held);
    if (!link) {
        return;
    }
    struct held *oldest = wl_container_of(link, oldest, link);
    struct wlr_surface *surface = gate->surface;
    uint32_t seq = oldest->seq;
    struct wl_list notify;
    wl_list_init(&notify);
    held_detach(oldest, &notify);
    wlr_surface_unlock_cached(surface, seq);
    drain_notify(&notify);
}

static bool already_waits_on(const struct held *parent_held, const struct held *child_held)
{
    const struct child_wait *wait;
    wl_list_for_each(wait, &parent_held->deps, parent_link)
    {
        if (wait->child == child_held) {
            return true;
        }
    }
    return false;
}

static void add_child_dependency_gate(struct held *parent_held, struct gate *child_gate)
{
    struct held *child_held;
    wl_list_for_each(child_held, &child_gate->held, link)
    {
        if (already_waits_on(parent_held, child_held)) {
            continue;
        }
        struct child_wait *wait = VELA_NEW(struct child_wait);
        wait->parent = parent_held;
        wait->child = child_held;
        wl_list_insert(parent_held->deps.prev, &wait->parent_link);
        wl_list_insert(child_held->dependents.prev, &wait->child_link);
        ++parent_held->remaining;
    }
}

static void wait_sync_subsurfaces_tree(struct held *parent_held, struct wlr_surface *surface, bool ancestor_synced,
    int depth, uint64_t visit_gen, int *budget);

static void visit_subsurface(struct held *parent_held, struct wlr_subsurface *sub, bool ancestor_synced, int depth,
    uint64_t visit_gen, int *budget)
{
    if (!sub->surface || (!sub->synchronized && !ancestor_synced)) {
        return;
    }
    struct wlr_addon *addon = wlr_addon_find(&sub->surface->addons, NULL, &gate_addon);
    if (addon) {
        struct gate *child_gate = wl_container_of(addon, child_gate, addon);
        // Every committed subsurface sits in both current and pending lists;
        // deduplicate by generation so traversal stays linear in the tree size.
        if (child_gate->visited_gen == visit_gen) {
            return;
        }
        child_gate->visited_gen = visit_gen;
        ++parent_held->gate->ready->subsurface_visits;
        add_child_dependency_gate(parent_held, child_gate);
    } else {
        if (*budget <= 0) {
            return;
        }
        --(*budget);
        ++parent_held->gate->ready->subsurface_visits;
    }
    wait_sync_subsurfaces_tree(parent_held, sub->surface, true, depth + 1, visit_gen, budget);
}

static void wait_sync_subsurfaces_tree(struct held *parent_held, struct wlr_surface *surface, bool ancestor_synced,
    int depth, uint64_t visit_gen, int *budget)
{
    if (!surface || depth > 16) {
        return;
    }
    struct wlr_subsurface *sub;
    wl_list_for_each(sub, &surface->current.subsurfaces_below, current.link)
    {
        visit_subsurface(parent_held, sub, ancestor_synced, depth, visit_gen, budget);
    }
    wl_list_for_each(sub, &surface->current.subsurfaces_above, current.link)
    {
        visit_subsurface(parent_held, sub, ancestor_synced, depth, visit_gen, budget);
    }
    wl_list_for_each(sub, &surface->pending.subsurfaces_below, pending.link)
    {
        visit_subsurface(parent_held, sub, ancestor_synced, depth, visit_gen, budget);
    }
    wl_list_for_each(sub, &surface->pending.subsurfaces_above, pending.link)
    {
        visit_subsurface(parent_held, sub, ancestor_synced, depth, visit_gen, budget);
    }
}

static int client_held_count(const struct vela_ready *ready, const struct wl_client *client)
{
    int count = 0;
    const struct gate *g;
    wl_list_for_each(g, &ready->gates, link)
    {
        if (g->client == client) {
            count += g->held_count;
        }
    }
    return count;
}

// Each entry in gate->held owns one lock on an earlier cached commit.
// wlroots may also hold a lock, for instance while an explicit acquire
// point is still waiting for submission. A partial drain could then replay
// an unfinished frame after another role has been assigned.
bool vela_ready_can_drain(const struct wlr_surface *surface, size_t held_count)
{
    size_t remaining = held_count;
    const struct wlr_surface_state *state;
    wl_list_for_each(state, &surface->cached, cached_state_link)
    {
        if (state->cached_state_locks > remaining) {
            return false;
        }
        remaining -= state->cached_state_locks;
    }
    return remaining == 0 && !surface->pending.cached_state_locks;
}

static void handle_client_commit(struct wl_listener *listener, void *data)
{
    struct gate *gate = wl_container_of(listener, gate, client_commit);
    struct wlr_surface *surface = gate->surface;
    const struct wlr_surface_state *pending = &surface->pending;

    // The role is permanent but its resource can go away between commits.
    // Remember it while wlroots can still identify the xdg_surface.
    if (!gate->role_checked && surface->role_resource) {
        gate->role_checked = true;
        gate->xdg = wlr_xdg_surface_try_from_wlr_surface(surface) != NULL;
    }
    if (gate->xdg && !surface->role_resource && !surface->mapped && (pending->committed & WLR_SURFACE_STATE_BUFFER)
        && !pending->buffer && vela_ready_can_drain(surface, gate->held_count)) {
        // Qt can destroy the role, detach the buffer and request a new role
        // in one flush. Drain our waits while the old frames have no view.
        // Otherwise the detach queues behind them and wlroots sees the old
        // buffer at role creation or replays it on the new role. Leave the
        // children's own waits and any locks taken by wlroots intact.
        while (!wl_list_empty(&gate->held)) {
            release_oldest(gate);
        }
        return;
    }

    struct wl_event_loop *loop = wl_display_get_event_loop(wl_client_get_display(gate->client));
    struct held *held = VELA_NEW(struct held);
    held->gate = gate;
    wl_list_init(&held->link);
    wl_list_init(&held->deps);
    wl_list_init(&held->dependents);

    if ((pending->committed & WLR_SURFACE_STATE_BUFFER) && pending->buffer) {
        struct wlr_linux_drm_syncobj_surface_v1_state *sync = pending_syncobj(surface);
        if (sync && sync->acquire_timeline) {
            wait_syncobj(held, sync, loop);
        } else {
            wait_dmabuf(held, pending->buffer, loop);
        }
    }
    // Hold parent commit if any synchronized subsurface still has a held commit
    // so parent and child apply atomically without tearing.
    uint64_t visit_gen = ++gate->ready->visit_gen;
    if (visit_gen == 0) {
        struct gate *g;
        wl_list_for_each(g, &gate->ready->gates, link)
        {
            g->visited_gen = 0;
        }
        visit_gen = ++gate->ready->visit_gen;
    }
    gate->visited_gen = visit_gen;
    int budget = VELA_READY_MAX_SUBSURFACE_VISITS;
    wait_sync_subsurfaces_tree(held, surface, false, 0, visit_gen, &budget);

    if (held->remaining == 0) {
        struct wl_list empty;
        wl_list_init(&empty);
        held_detach(held, &empty);
        return;
    }

    // Only enforce caps once we know this commit actually needs to wait.
    while (gate->held_count >= VELA_READY_MAX_PER_SURFACE) {
        release_oldest(gate);
    }
    if (client_held_count(gate->ready, gate->client) >= VELA_READY_MAX_PER_CLIENT
        || gate->ready->held_now >= VELA_READY_MAX_TOTAL) {
        struct wl_list empty;
        wl_list_init(&empty);
        held_detach(held, &empty);
        return;
    }

    held->seq = wlr_surface_lock_pending(surface);
    held->locked = true;
    ++gate->ready->held_total;
    ++gate->ready->held_now;
    ++gate->held_count;
    wl_list_insert(gate->held.prev, &held->link);
}

static void handle_new_surface(struct wl_listener *listener, void *data)
{
    struct vela_ready *ready = wl_container_of(listener, ready, new_surface);
    struct wlr_surface *surface = data;
    struct gate *gate = VELA_NEW(struct gate);
    gate->ready = ready;
    gate->surface = surface;
    gate->client = wl_resource_get_client(surface->resource);
    wl_list_init(&gate->held);
    wl_list_insert(ready->gates.prev, &gate->link);
    wlr_addon_init(&gate->addon, &surface->addons, NULL, &gate_addon);
    vela_listen(&surface->events.client_commit, &gate->client_commit, handle_client_commit);
}

void vela_ready_init(struct vela_ready *ready, struct wlr_compositor *compositor)
{
    ready->held_total = 0;
    ready->held_now = 0;
    ready->visit_gen = 0;
    ready->subsurface_visits = 0;
    ready->enabled = !vela_env_off("VELA_READY_WAIT");
    wl_list_init(&ready->gates);
    wl_list_init(&ready->new_surface.link);
    if (!ready->enabled) {
        wlr_log(WLR_INFO, "VELA_READY_WAIT=0: frames wait for the apps' GPU");
        return;
    }
    vela_listen(&compositor->events.new_surface, &ready->new_surface, handle_new_surface);
}

void vela_ready_finish(struct vela_ready *ready)
{
    vela_unlisten(&ready->new_surface);
}

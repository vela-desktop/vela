// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The GBM allocator's attempts, without a GPU: the real allocator.c with GBM
// and the Vulkan render-target probe replaced, so each step can refuse.
// - A cursor buffer GBM accepts but Vulkan can't import moves on to the next
//   flags, like one GBM refuses.
// - Cursor flags: CURSOR, then CURSOR|WRITE; never WRITE first.
// - Ordinary buffers: SCANOUT|RENDERING, then RENDERING, never probed.
// - The cursor log gives each attempt's reason (errno) and is written when
//   cursor buffers stop or start being available, not on every request.
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>

#include "../src/render/allocator.c"

#define MAX_STEPS 4

// The script of one request: what each GBM attempt and each probe answers.
static int gbm_errors[MAX_STEPS]; // 0: GBM allocates; otherwise the errno of its refusal
static bool probe_results[MAX_STEPS]; // per GBM attempt
static uint32_t gbm_flags[MAX_STEPS];
static int gbm_calls, probe_calls, live_bos;
static char last_log[512];
static int logs;

static struct gbm_bo *const fake_bo = (struct gbm_bo *)&live_bos;
static struct gbm_device *const fake_device = (struct gbm_device *)&gbm_calls;

void _wlr_log(enum wlr_log_importance importance, const char *format, ...)
{
    if (importance > WLR_INFO) {
        return;
    }
    va_list args;
    va_start(args, format);
    vsnprintf(last_log, sizeof(last_log), format, args);
    va_end(args);
    ++logs;
}

bool vela_env_one(const char *name)
{
    return false;
}

struct gbm_device *gbm_create_device(int fd)
{
    return fake_device;
}

void gbm_device_destroy(struct gbm_device *gbm)
{
}

struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *gbm, uint32_t width, uint32_t height, uint32_t format,
    const uint64_t *modifiers, const unsigned int count, uint32_t flags)
{
    assert(gbm_calls < MAX_STEPS);
    gbm_flags[gbm_calls] = flags;
    int error = gbm_errors[gbm_calls++];
    if (error) {
        errno = error;
        return NULL;
    }
    ++live_bos;
    return fake_bo;
}

void gbm_bo_destroy(struct gbm_bo *bo)
{
    assert(bo == fake_bo && live_bos > 0);
    --live_bos;
}

uint64_t gbm_bo_get_modifier(struct gbm_bo *bo)
{
    return DRM_FORMAT_MOD_LINEAR;
}
int gbm_bo_get_plane_count(struct gbm_bo *bo)
{
    return 1;
}
int gbm_bo_get_fd_for_plane(struct gbm_bo *bo, int plane)
{
    return open("/dev/null", O_RDONLY | O_CLOEXEC);
}
uint32_t gbm_bo_get_offset(struct gbm_bo *bo, int plane)
{
    return 0;
}
uint32_t gbm_bo_get_stride_for_plane(struct gbm_bo *bo, int plane)
{
    return 256;
}

bool vela_renderer_validate_target(struct vela_renderer *renderer, struct wlr_buffer *buffer)
{
    // The answer for the attempt whose buffer GBM just made.
    assert(gbm_calls > 0);
    ++probe_calls;
    return probe_results[gbm_calls - 1];
}

static void script(int error0, bool probe0, int error1, bool probe1)
{
    gbm_errors[0] = error0;
    gbm_errors[1] = error1;
    probe_results[0] = probe0;
    probe_results[1] = probe1;
    gbm_calls = probe_calls = 0;
    memset(gbm_flags, 0, sizeof(gbm_flags));
    logs = 0;
    last_log[0] = '\0';
}

static struct wlr_buffer *request(struct wlr_allocator *allocator, int size, uint64_t modifier)
{
    uint64_t modifiers[] = { modifier };
    const struct wlr_drm_format format = {
        .format = DRM_FORMAT_ARGB8888,
        .len = 1,
        .capacity = 1,
        .modifiers = modifiers,
    };
    return wlr_allocator_create_buffer(allocator, size, size, &format);
}

int main(void)
{
    struct vela_renderer *renderer = (struct vela_renderer *)&probe_calls; // only passed to the probe
    struct wlr_allocator *cursor = vela_gbm_cursor_allocator_create(-1, renderer);
    assert(cursor);

    // GBM gives a buffer that Vulkan can't import: the second flags are
    // tried, and their buffer is kept.
    script(0, false, 0, true);
    struct wlr_buffer *buffer = request(cursor, 64, DRM_FORMAT_MOD_LINEAR);
    assert(buffer);
    assert(gbm_calls == 2 && probe_calls == 2);
    assert(gbm_flags[0] == GBM_BO_USE_CURSOR);
    assert(gbm_flags[1] == (GBM_BO_USE_CURSOR | GBM_BO_USE_WRITE));
    assert(live_bos == 1); // the refused one is gone
    assert(logs == 0);
    wlr_buffer_drop(buffer);
    assert(live_bos == 0);

    // Mesa on a render node: CURSOR works at once, nothing else is tried.
    script(0, true, 0, true);
    buffer = request(cursor, 64, DRM_FORMAT_MOD_LINEAR);
    assert(buffer && gbm_calls == 1 && probe_calls == 1 && logs == 0);
    wlr_buffer_drop(buffer);

    // GBM refuses CURSOR, accepts CURSOR|WRITE.
    script(EINVAL, false, 0, true);
    buffer = request(cursor, 64, DRM_FORMAT_MOD_LINEAR);
    assert(buffer && gbm_calls == 2 && probe_calls == 1 && logs == 0);
    wlr_buffer_drop(buffer);

    // Nothing works: one line with both reasons, errno included.
    script(EACCES, false, 0, false);
    assert(!request(cursor, 64, DRM_FORMAT_MOD_LINEAR));
    assert(live_bos == 0);
    assert(logs == 1);
    assert(strstr(last_log, "64x64"));
    assert(strstr(last_log, "CURSOR: Permission denied"));
    assert(strstr(last_log, "CURSOR|WRITE: not a Vulkan render target"));
    // The next refusal is quiet: wlroots asks at every cursor image.
    script(EACCES, false, EACCES, false);
    assert(!request(cursor, 64, DRM_FORMAT_MOD_LINEAR));
    assert(logs == 0);
    // Available again: said once, and a later refusal is logged anew.
    script(0, true, 0, true);
    buffer = request(cursor, 64, DRM_FORMAT_MOD_LINEAR);
    assert(buffer && logs == 1 && strstr(last_log, "available again"));
    wlr_buffer_drop(buffer);
    script(EACCES, false, EACCES, false);
    assert(!request(cursor, 64, DRM_FORMAT_MOD_LINEAR));
    assert(logs == 1 && strstr(last_log, "CURSOR|WRITE: Permission denied"));

    // Not a cursor request (tiled modifier): refused before GBM.
    script(0, true, 0, true);
    assert(!request(cursor, 64, 0x100000000000001ULL));
    assert(gbm_calls == 0);
    wlr_allocator_destroy(cursor);

    // Ordinary buffers: SCANOUT|RENDERING, then RENDERING, and no probe.
    struct wlr_allocator *ordinary = vela_gbm_allocator_create(-1);
    assert(ordinary);
    script(EINVAL, false, 0, false);
    buffer = request(ordinary, 128, DRM_FORMAT_MOD_LINEAR);
    assert(buffer && gbm_calls == 2 && probe_calls == 0);
    assert(gbm_flags[0] == (GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING));
    assert(gbm_flags[1] == GBM_BO_USE_RENDERING);
    wlr_buffer_drop(buffer);
    wlr_allocator_destroy(ordinary);
    assert(live_bos == 0);

    puts("gbm allocator: attempts, Vulkan probe retry and cursor log OK");
    return 0;
}

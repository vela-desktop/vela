// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#undef NDEBUG
#include "../src/window_icon.c"

#include <assert.h>

void vela_view_refresh_decoration(struct vela_view *view)
{
    assert(false); // All test views are undecorated.
}

static void reply(struct vela_view *view, struct vela_x11_icon icon)
{
    struct vela_server *server = view->server;
    server->xwayland_icon_view = view;
    server->xwayland_icon_pending = true;
    vela_window_icon_complete_x11(server, icon);
    assert(!server->xwayland_icon_pending && !server->xwayland_icon_view);
}

static void test_queued_refresh(struct vela_server *server)
{
    struct vela_view view = { .server = server };
    wl_list_init(&server->xwayland_icons);
    wl_list_insert(&server->xwayland_icons, &view.x11_icon_link);
    uint32_t pixel = 0xff123456;
    struct vela_x11_icon icon = { &pixel, 1, 1 };
    reply(&view, icon);
    assert(view.window_icon && view.window_icon->image.pixels[0] == pixel);
    pixel = 0xffaabbcc;
    reply(&view, icon);
    assert(view.window_icon && view.window_icon->image.pixels[0] == pixel && view.icon_revision == 2);
    vela_window_icon_unmapped(&view);
    // The old reply is cancelled. Only the queued read for the remap remains.
    server->xwayland_icon_pending = true;
    vela_window_icon_complete_x11(server, icon);
    assert(!view.window_icon && !server->xwayland_icon_pending && !server->window_icon_bytes);
    assert(server->xwayland_icons.next == &view.x11_icon_link);
    wl_list_remove(&view.x11_icon_link);
}

static void test_pixels(struct vela_server *server)
{
    struct vela_view view = { .server = server };
    uint32_t pixels[] = { 0x80ff0040, 0x00ffffff };
    struct vela_x11_icon x11 = { pixels, 2, 1 };
    reply(&view, x11);
    assert(view.icon_revision == 1 && view.window_icon && !view.window_icon->preferred);
    struct vela_image *image = &view.window_icon->image;
    assert(image->width == 2 && image->height == 2);
    assert(image->pixels[0] == 0x80800020 && image->pixels[1] == 0);
    assert(image->pixels[2] == 0 && image->pixels[3] == 0);
    struct vela_image small = vela_window_icon_draw(view.window_icon, 1);
    assert(small.pixels[0] == 0x20200008);
    vela_image_finish(&small);
    reply(&view, x11);
    assert(view.icon_revision == 1);
    pixels[0] = 0xff0000ff;
    reply(&view, x11);
    assert(view.icon_revision == 2 && view.window_icon && view.window_icon->image.pixels[0] == pixels[0]);
    reply(&view, (struct vela_x11_icon) { 0 });
    assert(view.icon_revision == 3 && !view.window_icon && !server->window_icon_bytes);

    uint8_t bytes[18] = { [0] = 0xa5, [9] = 0x5a };
    memcpy(bytes + 1, pixels, 8);
    pixels[0] = 0xff00ff00;
    memcpy(bytes + 10, pixels, 8);
    struct vela_window_icon *icon = snapshot(server, "../invalid", bytes + 1, 2, 2, 9, DRM_FORMAT_ABGR8888, false).icon;
    assert(icon && icon->preferred && !icon->name[0]);
    assert(icon->image.pixels[0] == 0xffff0000 && icon->image.pixels[1] == 0);
    assert(icon->image.pixels[2] == 0xff00ff00 && icon->image.pixels[3] == 0);
    struct vela_image scaled = vela_window_icon_draw(icon, 3);
    assert(scaled.pixels[0] == 0xffff0000 && scaled.pixels[1] == 0x80800000 && scaled.pixels[2] == 0);
    vela_image_finish(&scaled);
    drop_icon(icon);
    icon = snapshot(server, "app", pixels + 1, 1, 1, 4, DRM_FORMAT_XRGB8888, false).icon;
    assert(icon && icon->image.pixels[0] == 0xffffffff && !strcmp(icon->name, "app"));
    drop_icon(icon);
    assert(!server->window_icon_bytes);
}

static void test_formats(struct vela_server *server)
{
    uint8_t bytes[34] = { 0 };
    uint16_t rgb = 0xfc00;
    memcpy(bytes + 1, &rgb, sizeof(rgb));
    assert(!snapshot(server, NULL, bytes + 1, 1, 1, 1, DRM_FORMAT_RGB565, false).icon);
    struct vela_window_icon *icon = snapshot(server, NULL, bytes + 1, 1, 1, 2, DRM_FORMAT_RGB565, false).icon;
    assert(icon && icon->image.pixels[0] == 0xffff8200);
    drop_icon(icon);

    uint32_t packed = (2u << 30) | (1023u << 20) | (512u << 10);
    memcpy(bytes + 1, &packed, sizeof(packed));
    const uint32_t formats[] = { DRM_FORMAT_ARGB2101010, DRM_FORMAT_XRGB2101010, DRM_FORMAT_ABGR2101010,
        DRM_FORMAT_XBGR2101010 };
    const uint32_t expected[] = { 0xaaaa8000, 0xffff8000, 0xaa0080aa, 0xff0080ff };
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        icon = snapshot(server, NULL, bytes + 1, 1, 1, 4, formats[i], false).icon;
        assert(icon && icon->image.pixels[0] == expected[i]);
        drop_icon(icon);
    }

    // Two unaligned rows with padding. Include NaN, infinities and a subnormal.
    const uint16_t rgba[] = { 0x3c00, 0x3400, 0xbc00, 0x3800, 0x7c00, 0x7e00, 0x0001, 0x4000 };
    memcpy(bytes + 1, rgba, sizeof(rgba));
    const uint16_t second[] = { 0xfc00, 0x3800, 0x4000, 0x3c00, 0x3c00, 0x3c00, 0x3c00, 0x7e00 };
    memcpy(bytes + 18, second, sizeof(second));
    assert(!snapshot(server, NULL, bytes + 1, 2, 2, 15, DRM_FORMAT_ABGR16161616F, false).icon);
    icon = snapshot(server, NULL, bytes + 1, 2, 2, 17, DRM_FORMAT_ABGR16161616F, false).icon;
    assert(icon && icon->image.pixels[0] == 0x80804000 && icon->image.pixels[1] == 0xffff0000);
    assert(icon->image.pixels[2] == 0xff0080ff && icon->image.pixels[3] == 0);
    drop_icon(icon);
    icon = snapshot(server, NULL, bytes + 1, 1, 1, 8, DRM_FORMAT_XBGR16161616F, false).icon;
    assert(icon && icon->image.pixels[0] == 0xffff4000);
    drop_icon(icon);
    assert(!server->window_icon_bytes);
}

static void test_limits(struct vela_server *server)
{
    assert(valid_name("org.example.Test-symbolic") && valid_name("caffè"));
    assert(!valid_name("/tmp/icon") && !valid_name("a|b") && !valid_name(".."));
    assert(!valid_name("file:app") && !valid_name("\xc0\x80") && !valid_name("a\nb"));
    uint32_t pixel = 0;
    assert(!snapshot(server, NULL, &pixel, 1, 1, 3, DRM_FORMAT_ARGB8888, false).icon);
    assert(!snapshot(server, NULL, &pixel, 2, 2, SIZE_MAX, DRM_FORMAT_ARGB8888, false).icon);
    assert(!snapshot(server, NULL, &pixel, 513, 513, 513 * 4, DRM_FORMAT_ARGB8888, false).icon);
    assert(!snapshot(server, NULL, &pixel, 1, 1, 4, DRM_FORMAT_RGB888, false).icon);
    static uint32_t large[512 * 512];
    large[0] = 0xffffffff;
    struct vela_window_icon *icon = snapshot(server, NULL, large, 512, 512, 2048, DRM_FORMAT_ARGB8888, false).icon;
    assert(icon && icon->image.width == 128 && icon->image.pixels[0] == 0x10101010);
    assert(server->window_icon_bytes == sizeof(*icon) + 65536);
    drop_icon(icon);
    server->window_icon_bytes = ICON_BUDGET - sizeof(*icon);
    assert(!snapshot(server, NULL, &pixel, 1, 1, 4, DRM_FORMAT_ARGB8888, false).icon);
    drop_icon(snapshot(server, "named", NULL, 0, 0, 0, 0, false).icon);
    assert(server->window_icon_bytes == ICON_BUDGET - sizeof(*icon));
    server->window_icon_bytes = 0;
}

static void test_full_budget(struct vela_server *server)
{
    struct vela_view view = { .server = server };
    uint32_t pixel = 0xff123456;
    struct vela_x11_icon x11 = { &pixel, 1, 1 };
    reply(&view, x11);
    size_t other = ICON_BUDGET - server->window_icon_bytes;
    server->window_icon_bytes += other;
    reply(&view, x11);
    assert(view.icon_revision == 1 && view.window_icon && server->window_icon_bytes == ICON_BUDGET);
    reply(&view, (struct vela_x11_icon) { 0 });
    assert(!view.window_icon && server->window_icon_bytes == other);
    server->window_icon_bytes -= other;
}

static void test_cached_commit(struct vela_server *server)
{
    struct vela_view view = { .server = server };
    struct vela_icon_sync sync = { .view = &view };
    struct icon_update cached = { 0 };
    struct wlr_xdg_toplevel_icon_v1 source = { .name = "first" };
    wl_list_init(&source.buffers);
    // Keep a client reference while the pending state takes another.
    wlr_xdg_toplevel_icon_v1_ref(&source);
    sync.pending =
        (struct icon_update) { .changed = true, .source = wlr_xdg_toplevel_icon_v1_ref(&source), .server = server };
    move_update(&cached, &sync.pending);
    assert(cached.icon && !cached.source && !sync.pending.changed && !view.window_icon);
    // Refusing a new snapshot cannot discard a previous cached commit.
    size_t other = ICON_BUDGET - server->window_icon_bytes;
    server->window_icon_bytes += other;
    source.name = "second";
    sync.pending =
        (struct icon_update) { .changed = true, .source = wlr_xdg_toplevel_icon_v1_ref(&source), .server = server };
    move_update(&cached, &sync.pending);
    assert(!sync.pending.source && !sync.pending.changed && server->window_icon_bytes == ICON_BUDGET);
    sync.pending.changed = true; // explicit reset behind the cached commit
    move_update(&sync.current, &cached);
    commit_icon(&sync.synced);
    assert(view.window_icon && !strcmp(view.window_icon->name, "first"));
    move_update(&sync.current, &cached); // unchanged state preserves the icon
    commit_icon(&sync.synced);
    assert(view.icon_revision == 1);
    move_update(&sync.current, &sync.pending);
    commit_icon(&sync.synced);
    assert(view.icon_revision == 2 && !view.window_icon && server->window_icon_bytes == other);
    server->window_icon_bytes -= other;
    cached = xdg_icon(server, &source);
    replace_icon(&view, xdg_icon(server, &source).icon);
    vela_window_icon_unmapped(&view);
    assert(!view.window_icon && server->window_icon_bytes == sizeof(*cached.icon));
    finish_update(&cached); // a discarded commit
    assert(!server->window_icon_bytes);
}

int main(void)
{
    struct vela_server server = { 0 };
    test_pixels(&server);
    test_queued_refresh(&server);
    test_formats(&server);
    test_limits(&server);
    test_full_budget(&server);
    test_cached_commit(&server);
    return 0;
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "decoration.h"

#include "alloc/alloc.h"
#include "appmenu.h"
#include "geometry.h"
#include "icons.h"
#include "motion.h"
#include "render/pixel_buffer.h"
#include "scene/scene.h"
#include "server.h"
#include "text.h"
#include "util.h"
#include "window_icon.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

#define HEIGHT VELA_DECORATION_HEIGHT
#define BUTTON_WIDTH VELA_DECORATION_BUTTON_WIDTH
#define GLYPH_SIZE 10 // logical, like Windows 11's glyphs
#define TITLE_MARGIN 12 // without an icon
#define TITLE_AFTER_ICON (VELA_DECORATION_ICON_X + VELA_DECORATION_ICON_SIZE + 8)

// The app's menu bar (docs/renderer.md §9.7): it starts where the icon stops
// taking clicks, and always leaves some bar free, to move the window.
#define MENU_AFTER_ICON (VELA_DECORATION_ICON_X + VELA_DECORATION_ICON_SIZE + 6)
#define MENU_WITHOUT_ICON (TITLE_MARGIN - MENU_PADDING)
#define MENU_PADDING 8 // on each side of an entry's label
#define MENU_FREE 64
#define MENU_DIVIDER_GAP 8 // on each side of the line before the title
#define MENU_DIVIDER_HEIGHT 14
#define MENU_DISABLED_OPACITY 0.4f

// The buttons' hover: WinUI's SubtleFillColorSecondary, Theme.subtleHover in
// QML (white in dark mode, black in light mode; scripts/check-shared-values.py
// keeps them equal).
#define HOVER_DARK_ALPHA 0.061f
#define HOVER_LIGHT_ALPHA 0.037f

// Colors like Windows 11, in dark and light theme (the apps' mode). The
// backgrounds without Mica (no shell, or before it sends the colors).
struct palette {
    struct wlr_render_color active_background;
    struct wlr_render_color inactive_background;
    struct wlr_render_color hover; // premultiplied
    uint32_t active_text;
    uint32_t inactive_text;
};

static const struct palette dark_palette = {
    { 0.125f, 0.125f, 0.125f, 1.0f }, // #202020
    { 0.169f, 0.169f, 0.169f, 1.0f }, // #2b2b2b
    { HOVER_DARK_ALPHA, HOVER_DARK_ALPHA, HOVER_DARK_ALPHA, HOVER_DARK_ALPHA },
    0xffffffff,
    0xff9a9a9a,
};

static const struct palette light_palette = {
    { 0.953f, 0.953f, 0.953f, 1.0f }, // #f3f3f3
    { 0.976f, 0.976f, 0.976f, 1.0f }, // #f9f9f9
    { 0.0f, 0.0f, 0.0f, HOVER_LIGHT_ALPHA },
    0xff1a1a1a,
    0xff8f8f8f,
};

// Close's red is its hover; on it the glyph is white.
static const struct wlr_render_color close_hover_color = { 0.769f, 0.169f, 0.110f, 1.0f }; // #c42b1c
#define CLOSE_HOVER_TEXT 0xffffffffu

static const enum vela_decoration_part button_parts[3] = {
    VELA_DECORATION_MINIMIZE,
    VELA_DECORATION_MAXIMIZE,
    VELA_DECORATION_CLOSE,
};

// A CPU image (text, glyph) as a scene node.
struct image {
    struct vela_buffer_node *node;
};

// A button's hover, faded (docs/visual-coherence.md §6.6): `amount` goes from
// 0 (none) to 1 (its hover color), retargeted from where it is.
struct fade {
    double from, to, amount;
    struct vela_tween tween;
    bool running;
};

// An entry of the app's menu bar; the last one is the "…".
struct menu_entry {
    int id;
    int x, width;
    bool visible;
    bool enabled;
    struct vela_rect_node *hover;
    struct fade fade;
    struct image label;
};

struct vela_decoration {
    struct vela_server *server;
    struct vela_tree *tree;
    struct vela_rect_node *background;
    struct vela_rect_node *hover_rects[3]; // minimize, maximize, close
    struct fade fades[3];
    struct image glyphs[3];
    struct image close_white; // above Close's glyph, faded with its red
    struct image title;
    struct image icon;
    struct menu_entry *menu; // NULL without a menu
    int menu_count;
    bool menu_more; // the app has entries that aren't here
    struct vela_rect_node *menu_divider; // between the entries and the title
    int menu_end;
    int menu_hover; // an entry's id, or VELA_APP_MENU_NONE
    int menu_open;
    uint32_t menu_revision;

    // What is drawn now.
    int width;
    float scale;
    char *title_text;
    struct vela_text_layout title_layout; // fit_min..fit_max: the widths it stays the same at
    int title_left; // where the title starts
    double title_x, title_y; // where the title's image is, in the bar
    char *app_id;
    bool has_icon;
    bool app_icon;
    uint64_t icon_revision;
    uint32_t look_version; // the theme and Mica it's drawn with
    uint32_t text_color; // the title's and the glyphs'
    bool active;
    bool maximized;
    bool drawn;
    enum vela_decoration_part hover;
};

static const struct palette *palette(const struct vela_server *server)
{
    return server->light_apps ? &light_palette : &dark_palette;
}

// ----------------------------------------------------------------- glyphs --

struct segment {
    double x1, y1, x2, y2;
};

static const struct segment minimize_glyph[] = { { 0.0, 0.5, 1.0, 0.5 } };
static const struct segment maximize_glyph[] = {
    { 0.0, 0.0, 1.0, 0.0 },
    { 1.0, 0.0, 1.0, 1.0 },
    { 1.0, 1.0, 0.0, 1.0 },
    { 0.0, 1.0, 0.0, 0.0 },
};
// "Restore": two overlapping squares.
static const struct segment restore_glyph[] = {
    { 0.0, 0.2, 0.8, 0.2 },
    { 0.8, 0.2, 0.8, 1.0 },
    { 0.8, 1.0, 0.0, 1.0 },
    { 0.0, 1.0, 0.0, 0.2 },
    { 0.2, 0.2, 0.2, 0.0 },
    { 0.2, 0.0, 1.0, 0.0 },
    { 1.0, 0.0, 1.0, 0.8 },
    { 1.0, 0.8, 0.8, 0.8 },
};
static const struct segment more_glyph[] = { { 0.0, 0.5, 0.0, 0.5 }, { 0.5, 0.5, 0.5, 0.5 }, { 1.0, 0.5, 1.0, 0.5 } };
static const struct segment close_glyph[] = { { 0.0, 0.0, 1.0, 1.0 }, { 1.0, 0.0, 0.0, 1.0 } };

static const struct segment *glyph(enum vela_decoration_part part, bool maximized, int *count)
{
    switch (part) {
    case VELA_DECORATION_MINIMIZE:
        *count = 1;
        return minimize_glyph;
    case VELA_DECORATION_MAXIMIZE:
        *count = maximized ? 8 : 4;
        return maximized ? restore_glyph : maximize_glyph;
    case VELA_DECORATION_CLOSE:
        *count = 2;
        return close_glyph;
    default:
        *count = 0;
        return NULL;
    }
}

static uint32_t scaled_channel(uint32_t color, int shift, double coverage)
{
    return (uint32_t)lround(((color >> shift) & 0xff) * coverage) << shift;
}

// A glyph made of segments in the unit square, drawn at `size` pixels with a
// `stroke` pixel line and antialiased edges, premultiplied.
static struct vela_image draw_segments(int size, double stroke, uint32_t color, const struct segment *segments,
    int count)
{
    struct vela_image image = { size, size, VELA_NEW_N(uint32_t, vela_size_mul((size_t)size, (size_t)size)) };
    double span = size - stroke; // the stroke stays inside the image
    double offset = stroke / 2.0;
    double alpha = ((color >> 24) & 0xff) / 255.0;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            double px = x + 0.5;
            double py = y + 0.5;
            double distance = 1e9;
            for (int i = 0; i < count; ++i) {
                const struct segment *s = &segments[i];
                double ax = offset + s->x1 * span;
                double ay = offset + s->y1 * span;
                double bx = offset + s->x2 * span;
                double by = offset + s->y2 * span;
                double dx = bx - ax;
                double dy = by - ay;
                double length = dx * dx + dy * dy;
                double t = length > 0 ? vela_clampd(((px - ax) * dx + (py - ay) * dy) / length, 0.0, 1.0) : 0.0;
                distance = fmin(distance, hypot(px - (ax + t * dx), py - (ay + t * dy)));
            }
            double coverage = vela_clampd(stroke / 2.0 + 0.5 - distance, 0.0, 1.0) * alpha;
            if (coverage > 0.0) {
                image.pixels[(size_t)y * (size_t)size + (size_t)x] = (uint32_t)lround(coverage * 255.0) << 24
                    | scaled_channel(color, 16, coverage) | scaled_channel(color, 8, coverage)
                    | scaled_channel(color, 0, coverage);
            }
        }
    }
    return image;
}

static struct vela_image draw_glyph(enum vela_decoration_part part, bool maximized, float scale, uint32_t color)
{
    int size = vela_max(1, (int)lround(GLYPH_SIZE * scale));
    double stroke = fmax(1.0, scale);
    int count = 0;
    const struct segment *segments = glyph(part, maximized, &count);
    return draw_segments(size, stroke, color, segments, count);
}

// ---------------------------------------------------------------- colors --

// The bar's background: Mica as the shell computed it (docs/renderer.md
// §9.4), or Windows 11's gray.
static struct wlr_render_color background_color(const struct vela_server *server, bool active)
{
    const struct palette *colors = palette(server);
    if (!server->has_mica) {
        return active ? colors->active_background : colors->inactive_background;
    }
    return active ? server->mica_active : server->mica_inactive;
}

// A button's hover color at `amount` (premultiplied: a scaled color fades).
static struct wlr_render_color hover_color(const struct vela_server *server, int button, double amount)
{
    struct wlr_render_color full
        = button_parts[button] == VELA_DECORATION_CLOSE ? close_hover_color : palette(server)->hover;
    float a = (float)amount;
    return (struct wlr_render_color) { full.r * a, full.g * a, full.b * a, full.a * a };
}

static void apply_fade(struct vela_decoration *decoration, int button)
{
    struct wlr_render_color color = hover_color(decoration->server, button, decoration->fades[button].amount);
    vela_rect_node_set_color(decoration->hover_rects[button], &color);
    if (button_parts[button] == VELA_DECORATION_CLOSE && decoration->close_white.node) {
        vela_node_set_opacity(&decoration->close_white.node->node, (float)decoration->fades[button].amount);
    }
}

// ----------------------------------------------------------------- images --

// The texture of a bar image lives as long as its buffer, not the image: a
// snapshot (window animations) can keep the buffer locked after the bar has
// replaced it.
struct texture_owner {
    struct wlr_addon addon;
    struct wlr_texture *texture;
};

static void destroy_texture_owner(struct wlr_addon *addon)
{
    struct texture_owner *owner = wl_container_of(addon, owner, addon);
    wlr_texture_destroy(owner->texture);
    wlr_addon_finish(addon);
    free(owner);
}

static const struct wlr_addon_interface texture_owner_impl = {
    .name = "vela-decoration-texture",
    .destroy = destroy_texture_owner,
};

static void clear_image(struct image *image)
{
    // Unlocks the buffer; the texture goes with it (texture_owner).
    if (image->node) {
        vela_node_destroy(&image->node->node);
    }
    image->node = NULL;
}

struct vela_buffer_node *vela_decoration_image_create(struct vela_server *server, struct vela_tree *parent,
    struct vela_image *pixels, double logical_width, double logical_height)
{
    struct vela_buffer_node *node = NULL;
    int width = pixels->width;
    int height = pixels->height;
    struct wlr_buffer *buffer = vela_pixel_buffer_create(pixels);
    struct wlr_texture *texture = wlr_texture_from_buffer(server->wlr_renderer, buffer);
    if (texture) {
        struct texture_owner *owner = VELA_NEW(struct texture_owner);
        owner->texture = texture;
        wlr_addon_init(&owner->addon, &buffer->addons, owner, &texture_owner_impl);
        const struct wlr_fbox src = { 0, 0, width, height };
        node = vela_buffer_node_create(
            parent, buffer, texture, &src, WL_OUTPUT_TRANSFORM_NORMAL, logical_width, logical_height);
    }
    wlr_buffer_drop(buffer);
    return node;
}

static void set_image(struct vela_decoration *decoration, struct image *image, struct vela_image *pixels, double x,
    double y, double logical_width, double logical_height)
{
    clear_image(image);
    image->node =
        vela_decoration_image_create(decoration->server, decoration->tree, pixels, logical_width, logical_height);
    if (image->node) {
        vela_node_set_position(&image->node->node, x, y);
        image->node->node.hittable = true;
    }
}

// Keeps only the line box and a column, uncropped, as titles were before their ink was
// kept (test-title-line-box): what the tests compare the bar with, whatever
// size the image had.
static void keep_line_box(struct vela_image *image, struct vela_text_layout *layout)
{
    int width = layout->line_width + 1;
    int height = layout->line_height;
    uint32_t *pixels = VELA_NEW_N(uint32_t, vela_size_mul((size_t)width, (size_t)height));
    int copied = vela_max(0, vela_min(width, image->width - layout->line_x));
    for (int y = 0; y < vela_min(height, image->height - layout->line_y); ++y) {
        memcpy(&pixels[(size_t)y * (size_t)width],
            &image->pixels[(size_t)(layout->line_y + y) * (size_t)image->width + (size_t)layout->line_x],
            (size_t)copied * sizeof(uint32_t));
    }
    vela_image_finish(image);
    image->pixels = pixels;
    image->width = width;
    image->height = height;
    layout->line_x = 0;
    layout->line_y = 0;
}

// The bars' text, loaded on first use (NULL: no font).
struct vela_text *vela_decoration_text(struct vela_server *server)
{
    if (!server->text_loaded) {
        server->text_loaded = true;
        server->text = vela_text_create();
    }
    return server->text;
}

static struct vela_icons *icon_loader(struct vela_server *server)
{
    if (!server->icons) {
        server->icons = vela_icons_create();
    }
    return server->icons;
}

// One line of text in the bar, its line box starting at `x` (logical),
// rasterized at the output's physical pixels. `node_x` and `node_y`: where the
// image is.
static void draw_text(struct vela_decoration *decoration, struct image *image, const char *string, uint32_t color,
    float scale, int max_width, int x, struct vela_text_layout *layout, double *node_x, double *node_y)
{
    struct vela_text *text = vela_decoration_text(decoration->server);
    // Ink outside the line box (a "j"'s tail, an italic's slant, marks
    // stacked above a letter) widens the image to the left and above
    // by whole logical units, so the line box keeps its pixels
    // wherever the window is (§3.4). The caller crops the node.
    int units = vela_whole_pixel_units(scale);
    int margin = units > 0 ? (int)lround(units * (double)scale) : 1;
    struct vela_image pixels = { 0 };
    vela_text_render(text, string, vela_text_pixel_size(text) * scale, color, max_width, margin, &pixels, layout);
    if (decoration->server->test_title_line_box) {
        keep_line_box(&pixels, layout);
    }
    double left = units > 0 ? layout->line_x / margin * units : layout->line_x / (double)scale;
    double above = units > 0 ? layout->line_y / margin * units : layout->line_y / (double)scale;
    double line_y = round((HEIGHT - layout->line_height / (double)scale) / 2.0);
    double logical_width = pixels.width / (double)scale;
    double logical_height = pixels.height / (double)scale;
    *node_x = x - left;
    *node_y = line_y - above;
    set_image(decoration, image, &pixels, *node_x, *node_y, logical_width, logical_height);
}

static void update_icon(struct vela_decoration *decoration, const struct vela_decoration_state *state)
{
    int pixels = vela_max(1, (int)lround(VELA_DECORATION_ICON_SIZE * state->scale));
    // Keep a copy: the loader's cache may evict its entry while this bar uses it.
    struct vela_image icon = { 0 };
    struct vela_icons *icons = icon_loader(decoration->server);
    const struct vela_window_icon *window = state->window_icon;
    // xdg-toplevel-icon overrides the default until reset. Keep installed
    // icons ahead of the often low-resolution _NET_WM_ICON fallback.
    if (window && window->preferred && !vela_icons_named(icons, window->name, pixels, &icon)) {
        icon = vela_window_icon_draw(window, pixels);
    }
    decoration->app_icon = !icon.pixels && vela_icons_app(icons, state->app_id, pixels, &icon);
    if (!icon.pixels && window && !window->preferred) {
        icon = vela_window_icon_draw(window, pixels);
    }
    decoration->has_icon = icon.pixels != NULL;
    if (decoration->has_icon) {
        set_image(decoration, &decoration->icon, &icon, VELA_DECORATION_ICON_X,
            (HEIGHT - VELA_DECORATION_ICON_SIZE) / 2.0, VELA_DECORATION_ICON_SIZE, VELA_DECORATION_ICON_SIZE);
    } else {
        clear_image(&decoration->icon);
    }
}

static void layout_buttons(struct vela_decoration *decoration)
{
    for (int i = 0; i < 3; ++i) {
        double x = decoration->width - (3 - i) * BUTTON_WIDTH;
        bool visible = x >= 0.0;
        vela_node_set_position(&decoration->hover_rects[i]->node, x, 0);
        vela_node_set_enabled(&decoration->hover_rects[i]->node, visible);
        decoration->hover_rects[i]->node.hittable = visible;
        if (decoration->glyphs[i].node) {
            vela_node_set_position(&decoration->glyphs[i].node->node, x + (BUTTON_WIDTH - GLYPH_SIZE) / 2.0,
                (HEIGHT - GLYPH_SIZE) / 2.0);
            vela_node_set_enabled(&decoration->glyphs[i].node->node, visible);
        }
    }
    if (decoration->close_white.node) {
        double x = decoration->width - BUTTON_WIDTH;
        bool visible = x >= 0.0;
        vela_node_set_position(&decoration->close_white.node->node, x + (BUTTON_WIDTH - GLYPH_SIZE) / 2.0,
            (HEIGHT - GLYPH_SIZE) / 2.0);
        vela_node_set_enabled(&decoration->close_white.node->node, visible);
    }
}

static bool same_text(const char *a, const char *b)
{
    return a && b && strcmp(a, b) == 0;
}

// ------------------------------------------------------------ the app's menu --

static void apply_menu_fade(const struct vela_decoration *decoration, const struct menu_entry *entry)
{
    const struct wlr_render_color *full = &palette(decoration->server)->hover;
    const float a = (float)entry->fade.amount;
    const struct wlr_render_color color = { full->r * a, full->g * a, full->b * a, full->a * a };
    vela_rect_node_set_color(entry->hover, &color);
}

static double menu_fade_target(const struct vela_decoration *decoration, const struct menu_entry *entry)
{
    return entry->enabled && (entry->id == decoration->menu_hover || entry->id == decoration->menu_open) ? 1.0 : 0.0;
}

static void clear_menu(struct vela_decoration *decoration)
{
    for (int i = 0; i < decoration->menu_count; ++i) {
        clear_image(&decoration->menu[i].label);
        vela_node_destroy(&decoration->menu[i].hover->node);
    }
    free(decoration->menu);
    decoration->menu = NULL;
    decoration->menu_count = 0;
    decoration->menu_end = 0;
    if (decoration->menu_divider) {
        vela_node_destroy(&decoration->menu_divider->node);
        decoration->menu_divider = NULL;
    }
}

static void build_menu(
    struct vela_decoration *decoration, const struct vela_app_menu *menu, float scale, uint32_t color)
{
    const struct wlr_render_color none = { 0 };
    decoration->menu_count = menu->count + 1;
    decoration->menu_more = menu->more;
    decoration->menu = VELA_NEW_N(struct menu_entry, (size_t)decoration->menu_count);
    for (int i = 0; i < decoration->menu_count; ++i) {
        struct menu_entry *entry = &decoration->menu[i];
        const struct vela_app_menu_item *item = i < menu->count ? &menu->items[i] : NULL;
        entry->id = item ? item->id : VELA_APP_MENU_MORE;
        entry->enabled = !item || item->enabled;
        // The hover first: it is below the label.
        entry->hover = vela_rect_node_create(decoration->tree, 0, HEIGHT, &none);
        entry->hover->node.hittable = true;
        if (item) {
            struct vela_text_layout layout = { 0 };
            double x = 0.0;
            double y = 0.0;
            // Placed at 0: layout_menu() moves it.
            draw_text(decoration, &entry->label, item->label, color, scale, 0, MENU_PADDING, &layout, &x, &y);
            entry->width = (int)ceil(layout.line_width / (double)scale) + 2 * MENU_PADDING;
            if (entry->label.node) {
                const struct wlr_fbox box = { -x, -y, entry->width, HEIGHT };
                vela_buffer_node_set_crop(entry->label.node, &box);
                vela_node_set_opacity(&entry->label.node->node, item->enabled ? 1.0f : MENU_DISABLED_OPACITY);
            }
        } else {
            struct vela_image dots =
                draw_segments(vela_max(1, (int)lround(GLYPH_SIZE * scale)), 1.8 * scale, color, more_glyph, 3);
            set_image(
                decoration, &entry->label, &dots, MENU_PADDING, (HEIGHT - GLYPH_SIZE) / 2.0, GLYPH_SIZE, GLYPH_SIZE);
            entry->width = GLYPH_SIZE + 2 * MENU_PADDING;
        }
        vela_rect_node_set_size(entry->hover, entry->width, HEIGHT);
        entry->fade.amount = entry->fade.to = menu_fade_target(decoration, entry);
        apply_menu_fade(decoration, entry);
    }
    const float a = 0.25f * (float)((color >> 24) & 0xff) / 255.0f;
    const struct wlr_render_color line = { a * (float)((color >> 16) & 0xff) / 255.0f,
        a * (float)((color >> 8) & 0xff) / 255.0f, a * (float)(color & 0xff) / 255.0f, a };
    decoration->menu_divider = vela_rect_node_create(decoration->tree, 1, MENU_DIVIDER_HEIGHT, &line);
    decoration->menu_divider->node.hittable = true;
}

static void place_entry(struct menu_entry *entry, int x, bool visible)
{
    if (entry->label.node) {
        // Its place in the entry stays the one it was drawn for.
        struct vela_node *node = &entry->label.node->node;
        vela_node_set_position(node, node->x + (x - entry->x), node->y);
        vela_node_set_enabled(node, visible);
    }
    vela_node_set_position(&entry->hover->node, x, 0);
    vela_node_set_enabled(&entry->hover->node, visible);
    entry->x = x;
    entry->visible = visible;
}

// The entries that fit, in order, then the "…" if any doesn't: the end of the
// bar stays free. Entries past VELA_APP_MENU_ITEMS are only in the "…".
static void layout_menu(struct vela_decoration *decoration)
{
    const int limit = decoration->width - 3 * BUTTON_WIDTH - MENU_FREE;
    const int items = decoration->menu_count - 1;
    struct menu_entry *more = &decoration->menu[items];
    const int start = decoration->has_icon ? MENU_AFTER_ICON : MENU_WITHOUT_ICON;
    int end = start;
    int fit = 0;
    int fit_end = start; // of those that leave room for the "…"
    for (int i = 0; i < items; ++i) {
        end += decoration->menu[i].width;
        if (end + more->width <= limit) {
            fit = i + 1;
            fit_end = end;
        }
    }
    const bool all = end <= limit && !decoration->menu_more;
    const bool overflow = !all && fit_end + more->width <= limit;
    int x = start;
    for (int i = 0; i < items; ++i) {
        place_entry(&decoration->menu[i], x, all || (overflow && i < fit));
        x += decoration->menu[i].width;
    }
    place_entry(more, fit_end, overflow);
    decoration->menu_end = all ? end : overflow ? fit_end + more->width : 0;
}

static void retarget_fade(struct fade *fade, double to, const char *name)
{
    if (to == fade->to && (fade->running || fade->amount == to)) {
        return;
    }
    fade->from = fade->amount;
    fade->to = to;
    fade->running = true;
    vela_tween_start(&fade->tween, name, vela_motion_ms(VELA_MOTION_FAST_MS), &vela_decelerate);
}

static void retarget_menu(struct vela_decoration *decoration)
{
    for (int i = 0; i < decoration->menu_count; ++i) {
        struct menu_entry *entry = &decoration->menu[i];
        retarget_fade(&entry->fade, menu_fade_target(decoration, entry), "menu-hover");
    }
    vela_server_schedule_frames(decoration->server);
}

static void update_menu(
    struct vela_decoration *decoration, const struct vela_decoration_state *state, uint32_t color, bool redraw)
{
    const struct vela_app_menu *menu = state->menu;
    const uint32_t revision = menu ? menu->revision : 0; // 0: no entries
    const int open = menu ? menu->open : VELA_APP_MENU_NONE;
    const bool reopened = open != decoration->menu_open;
    decoration->menu_open = open;
    if (revision != decoration->menu_revision || (revision && redraw)) {
        clear_menu(decoration);
        decoration->menu_revision = 0;
        if (revision && vela_decoration_text(decoration->server)) {
            build_menu(decoration, menu, state->scale, color);
            decoration->menu_revision = revision;
        }
    } else if (reopened) {
        retarget_menu(decoration);
    }
    if (decoration->menu_count > 0) {
        layout_menu(decoration);
    }
}

// -------------------------------------------------------------------- bar --

void vela_decoration_update(struct vela_decoration *decoration, const struct vela_decoration_state *state)
{
    struct vela_server *server = decoration->server;
    vela_node_set_enabled(&decoration->tree->node, !state->fullscreen);
    // At the top of the window frame (Wayland apps can have their geometry
    // offset from the surface origin).
    vela_node_set_position(&decoration->tree->node, state->geometry.x, state->geometry.y);
    int width = state->geometry.width;
    float scale = state->scale;
    bool active = state->active;
    bool maximized = state->maximized;
    // Each image is drawn again only when what it is drawn from changes: a
    // new Mica or accent changes colors, not images.
    bool first = !decoration->drawn;
    bool resized = width != decoration->width;
    bool rescaled = first || scale != decoration->scale;
    bool reactivated = first || active != decoration->active;
    bool relooked = first || decoration->look_version != server->look_version;
    bool remaximized = first || maximized != decoration->maximized;
    bool new_app = !same_text(state->app_id, decoration->app_id);
    bool new_icon = decoration->icon_revision != state->icon_revision;
    bool new_title = !same_text(state->title, decoration->title_text);
    const struct palette *colors = palette(server);
    uint32_t text_color = active ? colors->active_text : colors->inactive_text;
    bool recolored = first || text_color != decoration->text_color;
    decoration->width = width;
    if (resized) {
        vela_rect_node_set_size(decoration->background, width, HEIGHT);
    }
    if (relooked || reactivated) {
        struct wlr_render_color background = background_color(server, active);
        vela_rect_node_set_color(decoration->background, &background);
    }

    // The app icon, drawn at the exact physical size (§9.6).
    if (rescaled || new_app
        || (new_icon && (!decoration->app_icon || (state->window_icon && state->window_icon->preferred)))) {
        update_icon(decoration, state);
    }
    decoration->icon_revision = state->icon_revision;
    if (decoration->icon.node) {
        vela_node_set_opacity(&decoration->icon.node->node, active ? 1.0f : 0.6f);
    }
    update_menu(decoration, state, text_color, recolored || rescaled || relooked);
    int title_x = decoration->has_icon ? TITLE_AFTER_ICON : TITLE_MARGIN;
    if (decoration->menu_end > 0) {
        title_x = decoration->menu_end + 2 * MENU_DIVIDER_GAP + 1;
    }
    const bool moved = title_x != decoration->title_left;
    decoration->title_left = title_x;

    // The title, rasterized at the output's physical pixels. A new width
    // alone draws it again only when it would change, cut at another glyph:
    // an interactive resize changes the width on every frame.
    struct vela_text *text = vela_decoration_text(server);
    int max_width = (int)((width - title_x - 3 * BUTTON_WIDTH - 8) * scale);
    bool refit =
        resized && !(decoration->title.node && max_width > 0 && vela_text_fits(&decoration->title_layout, max_width));
    if (text && (recolored || rescaled || refit || new_title || new_app || moved)) {
        if (max_width > 0 && state->title[0]) {
            draw_text(decoration, &decoration->title, state->title, text_color, scale, max_width, title_x,
                &decoration->title_layout, &decoration->title_x, &decoration->title_y);
        } else {
            clear_image(&decoration->title);
        }
    }
    if (decoration->menu_divider) {
        const bool divided = decoration->menu_end > 0 && decoration->title.node;
        vela_node_set_enabled(&decoration->menu_divider->node, divided);
        vela_node_set_position(&decoration->menu_divider->node, decoration->menu_end + MENU_DIVIDER_GAP,
            (HEIGHT - MENU_DIVIDER_HEIGHT) / 2.0);
    }
    // The title is drawn and takes clicks only within the bar, left of the
    // buttons, exactly to the pixels of their edges wherever the window is
    // (scene.h): ink past the bar (a font taller than it, marks stacked
    // below a letter) would cover the app and take its clicks.
    if (decoration->title.node && !server->test_title_line_box) {
        const struct wlr_fbox bar = { -decoration->title_x, -decoration->title_y, vela_max(0, width - 3 * BUTTON_WIDTH),
            HEIGHT };
        vela_buffer_node_set_crop(decoration->title.node, &bar);
    }

    // The button glyphs in the text's color; Close's white one, shown as much
    // as its red is, only from the scale and the state.
    bool glyphs = recolored || rescaled || remaximized;
    if (glyphs) {
        for (int i = 0; i < 3; ++i) {
            struct vela_image pixels = draw_glyph(button_parts[i], maximized, scale, text_color);
            set_image(decoration, &decoration->glyphs[i], &pixels, 0, 0, GLYPH_SIZE, GLYPH_SIZE);
        }
    }
    bool close_white = rescaled || remaximized;
    if (close_white) {
        struct vela_image white = draw_glyph(VELA_DECORATION_CLOSE, maximized, scale, CLOSE_HOVER_TEXT);
        set_image(decoration, &decoration->close_white, &white, 0, 0, GLYPH_SIZE, GLYPH_SIZE);
    }
    if (glyphs || close_white || relooked) {
        for (int i = 0; i < 3; ++i) {
            apply_fade(decoration, i); // the mode's hover color, and the white glyph's opacity
        }
    }
    if (resized || glyphs || close_white) {
        layout_buttons(decoration);
    }

    decoration->scale = scale;
    decoration->text_color = text_color;
    decoration->active = active;
    decoration->maximized = maximized;
    if (new_title) {
        free(decoration->title_text);
        decoration->title_text = vela_strdup(state->title);
    }
    if (new_app) {
        free(decoration->app_id);
        decoration->app_id = vela_strdup(state->app_id);
    }
    decoration->look_version = server->look_version;
    decoration->drawn = true;
}

void vela_decoration_refresh_text(struct vela_decoration *decoration, const struct vela_decoration_state *state)
{
    free(decoration->title_text);
    decoration->title_text = NULL;
    clear_menu(decoration);
    decoration->menu_revision = 0;
    vela_decoration_update(decoration, state);
}

void vela_decoration_refresh_icon(struct vela_decoration *decoration, const struct vela_decoration_state *state)
{
    // As for a new app id: the icon from the new theme, at the window's
    // opacity, and the title moved where the icon (now there or gone)
    // leaves it.
    free(decoration->app_id);
    decoration->app_id = NULL;
    vela_decoration_update(decoration, state);
}

struct vela_decoration *vela_decoration_create(struct vela_server *server, struct vela_tree *parent,
    const struct vela_decoration_state *state)
{
    struct vela_decoration *decoration = VELA_NEW(struct vela_decoration);
    decoration->server = server;
    decoration->width = -1;
    decoration->menu_hover = VELA_APP_MENU_NONE;
    decoration->menu_open = VELA_APP_MENU_NONE;
    decoration->tree = vela_tree_create(parent);
    decoration->background = vela_rect_node_create(decoration->tree, 0, HEIGHT, &dark_palette.active_background);
    // Above the app's surface, outside its area.
    vela_node_set_position(&decoration->tree->node, 0, -HEIGHT);
    decoration->background->node.hittable = true;
    const struct wlr_render_color none = { 0 };
    for (int i = 0; i < 3; ++i) {
        decoration->hover_rects[i] = vela_rect_node_create(decoration->tree, BUTTON_WIDTH, HEIGHT, &none);
        decoration->hover_rects[i]->node.hittable = true;
    }
    vela_decoration_update(decoration, state);
    return decoration;
}

void vela_decoration_destroy(struct vela_decoration *decoration)
{
    if (!decoration) {
        return;
    }
    clear_menu(decoration);
    clear_image(&decoration->icon);
    clear_image(&decoration->title);
    clear_image(&decoration->close_white);
    for (int i = 0; i < 3; ++i) {
        clear_image(&decoration->glyphs[i]);
    }
    for (int i = 2; i >= 0; --i) {
        vela_node_destroy(&decoration->hover_rects[i]->node);
    }
    vela_node_destroy(&decoration->background->node);
    vela_node_destroy(&decoration->tree->node);
    free(decoration->title_text);
    free(decoration->app_id);
    free(decoration);
}

// The entry of the app's menu at `x` in the bar, or NULL.
static const struct menu_entry *menu_entry_at(const struct vela_decoration *decoration, double x)
{
    for (int i = 0; i < decoration->menu_count; ++i) {
        const struct menu_entry *entry = &decoration->menu[i];
        if (entry->visible && x >= entry->x && x < entry->x + entry->width) {
            return entry;
        }
    }
    return NULL;
}

enum vela_decoration_part vela_decoration_part_at(const struct vela_decoration *decoration, double lx, double ly)
{
    double ox = 0.0;
    double oy = 0.0;
    vela_node_coords(&decoration->tree->node, &ox, &oy);
    double x = lx - ox;
    double y = ly - oy;
    int width = decoration->width;
    if (y < 0 || y >= HEIGHT || x < 0 || x >= width) {
        return VELA_DECORATION_NONE;
    }
    if (x >= width - BUTTON_WIDTH && width - BUTTON_WIDTH >= 0) {
        return VELA_DECORATION_CLOSE;
    }
    if (x >= width - 2 * BUTTON_WIDTH && width - 2 * BUTTON_WIDTH >= 0) {
        return VELA_DECORATION_MAXIMIZE;
    }
    if (x >= width - 3 * BUTTON_WIDTH && width - 3 * BUTTON_WIDTH >= 0) {
        return VELA_DECORATION_MINIMIZE;
    }
    if (decoration->has_icon && x >= VELA_DECORATION_ICON_X - 6
        && x < VELA_DECORATION_ICON_X + VELA_DECORATION_ICON_SIZE + 6) {
        return VELA_DECORATION_ICON;
    }
    return menu_entry_at(decoration, x) ? VELA_DECORATION_MENU : VELA_DECORATION_TITLE;
}

bool vela_decoration_menu_entry(
    const struct vela_decoration *decoration, int index, struct vela_decoration_menu_entry *out)
{
    for (int i = 0; i < decoration->menu_count; ++i) {
        const struct menu_entry *entry = &decoration->menu[i];
        if (entry->visible && index-- == 0) {
            *out = (struct vela_decoration_menu_entry) { entry->id, entry->x, entry->width };
            return true;
        }
    }
    return false;
}

int vela_decoration_menu_at(const struct vela_decoration *decoration, double lx, double ly)
{
    if (vela_decoration_part_at(decoration, lx, ly) != VELA_DECORATION_MENU) {
        return VELA_APP_MENU_NONE;
    }
    double ox = 0.0;
    double oy = 0.0;
    vela_node_coords(&decoration->tree->node, &ox, &oy);
    return menu_entry_at(decoration, lx - ox)->id;
}

int vela_decoration_menu_end(const struct vela_decoration *decoration)
{
    return decoration->menu_end;
}

void vela_decoration_set_menu_hover(struct vela_decoration *decoration, int id)
{
    if (id != decoration->menu_hover) {
        decoration->menu_hover = id;
        retarget_menu(decoration);
    }
}

struct wlr_box vela_decoration_maximize_box(const struct vela_decoration *decoration)
{
    double ox = 0.0;
    double oy = 0.0;
    vela_node_coords(&decoration->tree->node, &ox, &oy);
    return (struct wlr_box) { (int)lround(ox) + decoration->width - 2 * BUTTON_WIDTH, (int)lround(oy), BUTTON_WIDTH,
        HEIGHT };
}

void vela_decoration_set_hover(struct vela_decoration *decoration, enum vela_decoration_part part)
{
    if (part != VELA_DECORATION_MENU) {
        vela_decoration_set_menu_hover(decoration, VELA_APP_MENU_NONE);
    }
    if (part == decoration->hover) {
        return;
    }
    decoration->hover = part;
    // Each button fades toward its new state from where it is (a hover left
    // halfway turns back from there), in `fast`, like Vela's other hovers.
    static const char *const names[3] = { "minimize-hover", "maximize-hover", "close-hover" };
    for (int i = 0; i < 3; ++i) {
        retarget_fade(&decoration->fades[i], button_parts[i] == part ? 1.0 : 0.0, names[i]);
    }
    vela_server_schedule_frames(decoration->server);
}

// Moves a running fade to `now_ms`; whether it still runs.
static bool tick_fade(struct fade *fade, double now_ms, double wall_ms)
{
    double p = vela_tween_progress(&fade->tween, now_ms);
    fade->amount = fade->from + (fade->to - fade->from) * p;
    if (vela_motion_logger) {
        wlr_log(WLR_INFO, "animation: %s #%u fill %.4f", fade->tween.name, fade->tween.serial, fade->amount);
    }
    if (vela_tween_retired(&fade->tween, wall_ms)) {
        fade->amount = fade->to;
        fade->running = false;
    }
    return fade->running;
}

bool vela_decoration_tick(struct vela_decoration *decoration, double now_ms, double wall_ms)
{
    bool running = false;
    for (int i = 0; i < 3; ++i) {
        if (decoration->fades[i].running) {
            running = tick_fade(&decoration->fades[i], now_ms, wall_ms) || running;
            apply_fade(decoration, i);
        }
    }
    for (int i = 0; i < decoration->menu_count; ++i) {
        struct menu_entry *entry = &decoration->menu[i];
        if (entry->fade.running) {
            running = tick_fade(&entry->fade, now_ms, wall_ms) || running;
            apply_menu_fade(decoration, entry);
        }
    }
    return running;
}

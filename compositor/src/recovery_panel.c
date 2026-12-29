// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "recovery_panel.h"

#include "alloc/alloc.h"
#include "color.h"
#include "config.h"
#include "decoration.h"
#include "focus.h"
#include "interact.h"
#include "listen.h"
#include "output.h"
#include "render/renderer.h"
#include "scene/frame.h"
#include "scene/scene.h"
#include "server.h"
#include "shell.h"
#include "text.h"
#include "util.h"
#include "view.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_output.h>

enum page { RECOVER, CONFIRM, TAB };

struct button {
    enum vela_recovery_action action;
    struct vela_rect_node *fill;
    struct vela_buffer_node *label;
    struct wlr_render_color rest, hover;
};

struct vela_recovery_panel {
    struct vela_server *server;
    struct vela_tree *tree;
    struct vela_rect_node *background;
    struct vela_buffer_node *status;
    uint64_t pending_warning, pending_caption;
    struct wl_listener mouse_frame, mouse_destroy;
    struct button buttons[4];
    int count;
    enum page page;
    bool italian, light;
    int seconds;
    double scale, fit;
};

// The shell and Qt's catalogs can both be unavailable. Use Vela's language
// choice, falling back to the session language and then English.
static bool use_italian(void)
{
    struct vela_config config;
    vela_config_read(&config);
    const char *language = vela_config_get(&config, "language", "");
    const char *keys[] = { "LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG" };
    for (size_t i = 0; (!language || !*language) && i < sizeof(keys) / sizeof(*keys); ++i) {
        language = getenv(keys[i]);
    }
    bool italian = language && strncmp(language, "it", 2) == 0 && strchr("_-.@:", language[2]);
    vela_config_finish(&config);
    return italian;
}

// Only the panel owns these nodes. Destroy the children before their tree.
static void destroy_nodes(struct vela_node *node)
{
    if (node->type == VELA_NODE_TREE) {
        struct vela_tree *tree = (struct vela_tree *)node;
        struct vela_node *child, *next;
        wl_list_for_each_safe(child, next, &tree->children, link)
        {
            destroy_nodes(child);
        }
    }
    vela_node_destroy(node);
}

static void cancel_confirmation(struct vela_recovery_panel *panel)
{
    vela_unlisten(&panel->mouse_frame);
    vela_unlisten(&panel->mouse_destroy);
}

static void clear(struct vela_recovery_panel *panel)
{
    cancel_confirmation(panel);
    if (panel->server->interaction) {
        panel->server->interaction->recovery_press = VELA_RECOVERY_NONE;
    }
    if (panel->tree) {
        destroy_nodes(&panel->tree->node);
    }
    panel->tree = NULL;
    panel->status = NULL;
    panel->pending_warning = panel->pending_caption = 0;
    panel->count = 0;
}

static struct wlr_render_color gray(float value)
{
    return (struct wlr_render_color) { value, value, value, 1.0f };
}

static uint32_t ink(const struct vela_recovery_panel *panel)
{
    return panel->light ? 0xff1a1a1a : 0xffffffff;
}

// Rasterize directly at output resolution, including on very narrow screens
// where the layout itself shrinks to fit. Center on the line box, not the ink.
static struct vela_buffer_node *label(struct vela_recovery_panel *panel, const char *string, int size, uint32_t color,
    double x, double y, double width, bool centered)
{
    struct vela_text *font = vela_decoration_text(panel->server);
    if (!font) {
        return NULL;
    }
    double pixels = panel->scale * panel->fit;
    struct vela_image image = { 0 };
    struct vela_text_layout layout;
    vela_text_render(font, string, size * pixels, color, vela_max(1, (int)(width * pixels)), 1, &image, &layout);
    struct vela_buffer_node *node = vela_decoration_image_create(
        panel->server, panel->tree, &image, image.width / panel->scale, image.height / panel->scale);
    if (node) {
        double left = x * pixels + (centered ? (width * pixels - layout.line_width) / 2 : 0);
        double top = y * pixels - layout.line_height / 2.0;
        vela_node_set_position(
            &node->node, (round(left) - layout.line_x) / panel->scale, (round(top) - layout.line_y) / panel->scale);
    }
    return node;
}

static void status(struct vela_recovery_panel *panel)
{
    if (panel->status) {
        vela_node_destroy(&panel->status->node);
    }
    bool it = panel->italian;
    char countdown[96];
    const char *line = it ? "Avvio di Vela Shell…" : "Starting Vela Shell…";
    if (panel->seconds == VELA_RECOVERY_MANUAL) {
        line = it ? "Riprova quando vuoi." : "You can retry manually.";
    } else if (panel->seconds >= 60) {
        vela_format(countdown, sizeof(countdown), "%s %d:%02d", it ? "Nuovo tentativo tra" : "Retrying in",
            panel->seconds / 60, panel->seconds % 60);
        line = countdown;
    } else if (panel->seconds > 0) {
        const char *unit = panel->seconds == 1 ? (it ? "secondo" : "second") : (it ? "secondi" : "seconds");
        vela_format(countdown, sizeof(countdown), "%s %d %s.", it ? "Nuovo tentativo tra" : "Retrying in",
            panel->seconds, unit);
        line = countdown;
    }
    panel->status = label(panel, line, 14, panel->light ? 0xff505050 : 0xffcccccc, 20, 92, 408, false);
}

static void button(
    struct vela_recovery_panel *panel, enum vela_recovery_action action, const char *text, int x, int y, int width)
{
    double fit = panel->fit;
    struct vela_tree *tree = vela_tree_create(panel->tree);
    vela_tree_set_shape(
        tree, &(struct vela_shape) { .enabled = true, .width = width * fit, .height = 36 * fit, .radius = 5 * fit });
    vela_node_set_position(&tree->node, x * fit, y * fit);
    struct wlr_render_color color = gray(panel->light ? 1.0f : 0.235f);
    struct wlr_render_color hover = gray(panel->light ? 0.90f : 0.31f);
    uint32_t foreground = ink(panel);
    if (action == VELA_RECOVERY_RETRY || action == VELA_RECOVERY_CANCEL) {
        color = panel->server->accent;
        // Pick the higher-contrast text and move the fill away from it on hover.
        float luminance = 0.2126f * vela_srgb_to_linear(color.r) + 0.7152f * vela_srgb_to_linear(color.g)
            + 0.0722f * vela_srgb_to_linear(color.b);
        foreground = luminance > 0.179f ? 0xff000000 : 0xffffffff;
        float tint = luminance > 0.179f ? 0.15f : 0;
        hover = (struct wlr_render_color) { color.r * 0.85f + tint, color.g * 0.85f + tint, color.b * 0.85f + tint, 1 };
    } else if (action == VELA_RECOVERY_SIGN_OUT) {
        color = (struct wlr_render_color) { 0.769f, 0.169f, 0.110f, 1.0f };
        hover = (struct wlr_render_color) { 0.68f, 0.12f, 0.08f, 1.0f };
        foreground = 0xffffffff;
    }
    struct vela_rect_node *fill = vela_rect_node_create(tree, width * fit, 36 * fit, &color);
    struct vela_buffer_node *caption = label(panel, text, 14, foreground, x + 5, y + 18, width - 10, true);
    if (!caption) {
        // Never allow a click on an unlabelled action, especially Sign out.
        vela_node_set_enabled(&tree->node, false);
        return;
    }
    if (action == VELA_RECOVERY_SIGN_OUT) {
        panel->pending_caption = caption->serial;
    }
    panel->buttons[panel->count++] = (struct button) { action, fill, caption, color, hover };
}

static void draw(struct vela_recovery_panel *panel, struct wlr_box output)
{
    clear(panel);
    bool tab = panel->page == TAB;
    bool it = panel->italian;
    double fit = panel->fit = fmin(1.0, fmin(output.width / 448.0, output.height / 192.0));
    double width = (tab ? 220 : 448) * fit;
    double height = (tab ? 40 : 192) * fit;
    double y = tab ? output.height - 52 * fit : (output.height - height) / 2;
    // Lock hides this whole layer synchronously. Stay below its dialogs.
    struct vela_tree *overlay = panel->server->layers.overlay;
    struct vela_tree *tree = panel->tree = vela_tree_create(overlay);
    struct vela_node *first = wl_container_of(overlay->children.next, first, link);
    vela_node_place_below(&tree->node, first);
    vela_tree_set_output_box(tree, output);
    vela_node_set_position(&tree->node, output.x + (output.width - width) / 2, output.y + y);
    vela_tree_set_shape(tree,
        &(struct vela_shape) {
            .enabled = true, .width = width, .height = height, .radius = 10 * fit, .shadow = true, .active = true });
    struct wlr_render_color background = gray(panel->light ? 0.953f : 0.125f);
    panel->background = vela_rect_node_create(tree, width, height, &background);
    panel->background->node.hittable = true;

    uint32_t text = ink(panel);
    if (tab) {
        label(panel, it ? "Ripristino di Vela Shell" : "Vela Shell recovery", 14, text, 8, 20, 204, true);
    } else if (panel->page == CONFIRM) {
        label(panel, it ? "Terminare la sessione?" : "Sign out?", 19, text, 20, 32, 408, false);
        label(panel, it ? "Tutte le app verranno chiuse." : "All your apps will close.", 15, text, 20, 66, 408, false);
        // A double click on the original Sign out lands on Cancel.
        struct vela_buffer_node *warning =
            label(panel, it ? "Le modifiche non salvate andranno perse." : "You will lose any unsaved changes.", 14,
                text, 20, 92, 408, false);
        if (warning) {
            panel->pending_warning = warning->serial;
            button(panel, VELA_RECOVERY_SIGN_OUT, it ? "Esci" : "Sign out", 16, 134, 128);
        }
        button(panel, VELA_RECOVERY_CANCEL, it ? "Annulla" : "Cancel", 304, 134, 128);
    } else {
        label(panel, it ? "Vela Shell ha smesso di funzionare" : "Vela Shell stopped working", 18, text, 20, 32, 316,
            false);
        label(panel, it ? "Le tue app sono ancora aperte." : "Your apps are still open.", 15, text, 20, 66, 408, false);
        status(panel);
        button(panel, VELA_RECOVERY_MINIMIZE, it ? "Riduci" : "Minimize", 346, 14, 86);
        if (panel->seconds != 0) {
            button(panel, VELA_RECOVERY_RETRY, it ? "Riprova ora" : "Retry now", 16, 134, 128);
        }
        button(panel, VELA_RECOVERY_TERMINAL, it ? "Apri terminale" : "Open terminal", 160, 134, 128);
        button(panel, VELA_RECOVERY_ASK_SIGN_OUT, it ? "Esci" : "Sign out", 304, 134, 128);
    }
}

static struct vela_output *target(struct vela_server *server)
{
    if (wl_list_empty(&server->outputs)) {
        return NULL;
    }
    // Keep the panel still when the pointer or focus moves to another output.
    struct vela_recovery_panel *panel = server->recovery_panel;
    struct vela_output *preferred = panel ? NULL : vela_active_output(server);
    struct vela_output *first = NULL, *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        struct wlr_box box = vela_output_box(output);
        if (!output->wlr->enabled || wlr_box_empty(&box)) {
            continue;
        }
        if (output == preferred || (panel && wlr_box_equal(&box, &panel->tree->output_box))) {
            return output;
        }
        if (!first) {
            first = output;
        }
    }
    return first;
}

void vela_recovery_panel_update(struct vela_server *server, int seconds)
{
    struct vela_recovery_panel *panel = server->recovery_panel;
    struct vela_output *output = seconds == VELA_RECOVERY_HIDDEN ? NULL : target(server);
    if (!output || !vela_decoration_text(server)) {
        if (panel) {
            clear(panel);
            free(panel);
            server->recovery_panel = NULL;
        }
        return;
    }
    if (!panel) {
        server->recovery_panel = panel = VELA_NEW(struct vela_recovery_panel);
        panel->server = server;
        wl_list_init(&panel->mouse_frame.link);
        wl_list_init(&panel->mouse_destroy.link);
        panel->page = server->shell_recovery.minimized ? TAB : RECOVER;
        panel->italian = use_italian();
    }
    struct wlr_box box = vela_output_box(output);
    int previous = panel->seconds;
    panel->seconds = seconds;
    if (!panel->tree || !wlr_box_equal(&box, &panel->tree->output_box) || panel->scale != output->wlr->scale
        || panel->light != server->light_shell || (panel->page == RECOVER && (previous == 0) != (seconds == 0))) {
        panel->scale = output->wlr->scale;
        panel->light = server->light_shell;
        draw(panel, box);
    } else if (panel->page == RECOVER && previous != seconds) {
        status(panel);
    }
}

// A queued click on Retry must not confirm sign-out at the same coordinates
// before the warning and button have been drawn. A magnifier may show them
// in separate frames. Buffer serials are unique across the scene.
void vela_recovery_panel_rendered(struct vela_recovery_panel *panel, const struct vela_elements *elements)
{
    for (int i = elements->count - 1; i >= 0 && (panel->pending_warning || panel->pending_caption); --i) {
        const struct vela_element *element = &elements->items[i];
        if (!element->visible || !element->buffer_serial) {
            continue;
        }
        if (element->buffer_serial == panel->pending_warning) {
            panel->pending_warning = 0;
        }
        if (element->buffer_serial == panel->pending_caption) {
            panel->pending_caption = 0;
        }
    }
}

enum vela_recovery_action vela_recovery_panel_hit(
    struct vela_server *server, const struct vela_node *node, double lx, double ly)
{
    struct vela_recovery_panel *panel = server->recovery_panel;
    if (!panel || node != &panel->background->node || server->locked || vela_focus_is_modal(server)) {
        return VELA_RECOVERY_NONE;
    }
    if (panel->page == TAB) {
        return VELA_RECOVERY_RESTORE;
    }
    for (int i = 0; i < panel->count; ++i) {
        const struct button *button = &panel->buttons[i];
        struct vela_rect_node *fill = button->fill;
        double x, y;
        vela_node_coords(&fill->node, &x, &y);
        if (lx >= x && lx < x + fill->width && ly >= y && ly < y + fill->height) {
            // Vulkan can defer an upload even when the texture exists.
            if (!vela_texture_shown(button->label->texture)
                || (button->action == VELA_RECOVERY_SIGN_OUT && (panel->pending_warning || panel->pending_caption))) {
                return VELA_RECOVERY_PANEL;
            }
            return button->action;
        }
    }
    return VELA_RECOVERY_PANEL;
}

void vela_recovery_panel_hover(struct vela_server *server, enum vela_recovery_action action)
{
    struct vela_recovery_panel *panel = server->recovery_panel;
    if (!panel) {
        return;
    }
    if (panel->page == TAB) {
        bool hover = action == VELA_RECOVERY_RESTORE;
        struct wlr_render_color color = gray(panel->light ? (hover ? 0.85f : 0.953f) : (hover ? 0.235f : 0.125f));
        vela_rect_node_set_color(panel->background, &color);
    }
    for (int i = 0; i < panel->count; ++i) {
        const struct button *b = &panel->buttons[i];
        vela_rect_node_set_color(b->fill, b->action == action ? &b->hover : &b->rest);
    }
}

void vela_recovery_panel_activate(struct vela_server *server, enum vela_recovery_action action)
{
    struct vela_recovery_panel *panel = server->recovery_panel;
    if (!panel) {
        return;
    }
    switch (action) {
    case VELA_RECOVERY_MINIMIZE: panel->page = TAB; break;
    case VELA_RECOVERY_ASK_SIGN_OUT: panel->page = CONFIRM; break;
    case VELA_RECOVERY_RESTORE:
    case VELA_RECOVERY_CANCEL: panel->page = RECOVER; break;
    default: return;
    }
    bool minimized = panel->page == TAB;
    bool changed = server->shell_recovery.minimized != minimized;
    server->shell_recovery.minimized = minimized;
    draw(panel, panel->tree->output_box);
    if (changed) {
        // Stop the second ticks in the tab and refresh the countdown on restore.
        vela_shell_recovery_refresh(server, true);
    }
}

static void mouse_destroyed(struct wl_listener *listener, void *data)
{
    struct vela_recovery_panel *panel = wl_container_of(listener, panel, mouse_destroy);
    cancel_confirmation(panel);
}

static void mouse_frame(struct wl_listener *listener, void *data)
{
    struct vela_recovery_panel *panel = wl_container_of(listener, panel, mouse_frame);
    struct vela_server *server = panel->server;
    cancel_confirmation(panel);
    if (!server->locked && !vela_focus_is_modal(server) && !vela_views_system_prompt(server)) {
        vela_server_quit(server);
    }
}

void vela_recovery_panel_sign_out(struct vela_server *server, struct wlr_pointer *pointer)
{
    if (!pointer) {
        // Touch and pen already distinguish cancellation from release.
        vela_server_quit(server);
        return;
    }
    // wlroots releases held buttons while removing a mouse. Only an
    // explicit release finishes with a frame from that same pointer.
    struct vela_recovery_panel *panel = server->recovery_panel;
    cancel_confirmation(panel);
    vela_listen(&pointer->events.frame, &panel->mouse_frame, mouse_frame);
    vela_listen(&pointer->base.events.destroy, &panel->mouse_destroy, mouse_destroyed);
}

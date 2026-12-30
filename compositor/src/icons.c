// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "icons.h"
#include "alloc/alloc.h"
#include "config.h"
#include "icon_cache.h"
#include "kde_config.h"

#include "util.h"
#include "path_security.h"
#include "../../common/steamgame.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wlr/util/log.h>

#if VELA_HAVE_RSVG
#include <cairo.h>
#include <librsvg/rsvg.h>
#endif

// A list of allocated strings.
struct strings {
    char **items;
    int count;
    int capacity;
};

static void strings_push(struct strings *list, const char *text)
{
    list->items = vela_grow(list->items, &list->capacity, list->count + 1, sizeof(*list->items));
    list->items[list->count++] = vela_strdup(text);
}

static void strings_free(struct strings *list)
{
    for (int i = 0; i < list->count; ++i) {
        free(list->items[i]);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

// The non-empty entries of "a,b,c" (or with another separator).
static void strings_split(struct strings *list, const char *text, char separator)
{
    while (*text) {
        const char *end = strchr(text, separator);
        const size_t length = end ? (size_t)(end - text) : strlen(text);
        if (length > 0) {
            char *item = vela_strndup(text, length);
            strings_push(list, item);
            free(item);
        }
        if (!end) {
            break;
        }
        text = end + 1;
    }
}

// A name -> icon mapping, from .desktop files.
struct icon_name {
    char *key; // lowercase
    char *icon;
};

struct icon_names {
    struct icon_name *items;
    int count;
    int capacity;
};

static const char *icon_names_find(const struct icon_names *names, const char *key)
{
    for (int i = 0; i < names->count; ++i) {
        if (strcmp(names->items[i].key, key) == 0) {
            return names->items[i].icon;
        }
    }
    return NULL;
}

// The first one found wins (directories go from the most important).
static void icon_names_add(struct icon_names *names, const char *key, const char *icon)
{
    if (icon_names_find(names, key)) {
        return;
    }
    names->items = vela_grow(names->items, &names->capacity, names->count + 1, sizeof(*names->items));
    names->items[names->count].key = vela_strdup(key);
    names->items[names->count].icon = vela_strdup(icon);
    ++names->count;
}

static void icon_names_free(struct icon_names *names)
{
    for (int i = 0; i < names->count; ++i) {
        free(names->items[i].key);
        free(names->items[i].icon);
    }
    free(names->items);
}

// Parsed index.theme directories for one (theme, base dir) root, cached for
// the lifetime of `vela_icons` so misses never re-open or re-parse index.theme.
struct cached_theme_root {
    int theme_index;
    char *root;
    struct vela_icon_theme_dir *dirs;
    int dir_count;
};

struct vela_icons {
    struct strings theme_chain; // the theme, those it inherits, hicolor
    struct strings icon_dirs; // .../icons
    bool desktop_loaded;
    bool theme_dirs_loaded;
    struct cached_theme_root *theme_roots;
    int theme_root_count;
    int theme_root_capacity;
    struct icon_names by_id; // .desktop id (without extension) -> Icon
    struct icon_names by_class; // StartupWMClass -> Icon
    struct icon_names by_steam; // a Steam game's app_id (steamgame.h) -> Icon
    // The icons already drawn (or looked up without success), per app and
    // size: at most VELA_ICON_CACHE_BUDGET entries, the least recently used
    // evicted first (icon_cache.h).
    struct vela_icon_cache *cache;
};

static void lowercase(char *text)
{
    for (; *text; ++text) {
        *text = (char)tolower((unsigned char)*text);
    }
}

static bool exists(const char *path)
{
    return access(path, F_OK) == 0;
}

// The XDG data directories, most important first.
static void data_dirs(struct strings *dirs)
{
    const char *home = getenv("HOME");
    const char *data_home = getenv("XDG_DATA_HOME");
    char path[PATH_MAX];
    if (data_home && *data_home) {
        strings_push(dirs, data_home);
    } else if (home) {
        snprintf(path, sizeof(path), "%s/.local/share", home);
        strings_push(dirs, path);
    }
    const char *system = getenv("XDG_DATA_DIRS");
    strings_split(dirs, system && *system ? system : "/usr/local/share:/usr/share", ':');
}

struct vela_icons *vela_icons_create(void)
{
    struct vela_icons *icons = VELA_NEW(struct vela_icons);
    icons->cache = vela_icon_cache_create(VELA_ICON_CACHE_BUDGET);
    struct strings dirs = { 0 };
    data_dirs(&dirs);
    char path[PATH_MAX];
    // ~/.icons first, as the icon theme specification orders them: Settings
    // offers the themes installed there too.
    const char *home = getenv("HOME");
    if (home && *home == '/' && snprintf(path, sizeof(path), "%s/.icons", home) < (int)sizeof(path)) {
        strings_push(&icons->icon_dirs, path);
    }
    for (int i = 0; i < dirs.count; ++i) {
        snprintf(path, sizeof(path), "%s/icons", dirs.items[i]);
        strings_push(&icons->icon_dirs, path);
    }
    strings_free(&dirs);

    // The theme chosen in KDE ([Icons] Theme in kdeglobals, a Global
    // Theme's or the system's included: kde_config.h), otherwise Breeze.
    static const char *const theme_key[] = { "Theme" };
    char theme[1][256];
    vela_kde_read("kdeglobals", "Icons", theme_key, theme, 1);
    // The chain: the theme, those it inherits (Inherits), finally hicolor.
    vela_icon_theme_chain_build((const char *const *)icons->icon_dirs.items, icons->icon_dirs.count, theme[0],
        &icons->theme_chain.items, &icons->theme_chain.count);
    icons->theme_chain.capacity = icons->theme_chain.count;
    return icons;
}

void vela_icons_destroy(struct vela_icons *icons)
{
    if (!icons) {
        return;
    }
    for (int i = 0; i < icons->theme_root_count; ++i) {
        free(icons->theme_roots[i].root);
        free(icons->theme_roots[i].dirs);
    }
    free(icons->theme_roots);
    strings_free(&icons->theme_chain);
    strings_free(&icons->icon_dirs);
    icon_names_free(&icons->by_id);
    icon_names_free(&icons->by_class);
    icon_names_free(&icons->by_steam);
    vela_icon_cache_destroy(icons->cache);
    free(icons);
}

// Read Icon, StartupWMClass, and any Steam app id from [Desktop Entry].
// Reading line by line avoids truncating long Exec= lines before the app id.
static bool read_desktop_entry(
    const char *path, char icon[256], char wm_class[256], char steam_app[VELA_STEAM_APP_ID_SIZE])
{
    icon[0] = '\0';
    wm_class[0] = '\0';
    steam_app[0] = '\0';
    bool missing = false;
    FILE *file = vela_config_open(path, &missing);
    if (!file) {
        return false;
    }
    bool inside = false;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t n = 0;
    int status;
    while ((status = vela_read_line(file, &line, &capacity, &n)) > 0) {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = '\0';
        }
        if (line[0] == '[') {
            inside = strcmp(line, "[Desktop Entry]") == 0;
            continue;
        }
        char *eq = inside ? strchr(line, '=') : NULL;
        if (!eq) {
            continue;
        }
        *eq = '\0';
        if (strcmp(line, "Icon") == 0) {
            snprintf(icon, 256, "%s", eq + 1);
        } else if (strcmp(line, "StartupWMClass") == 0) {
            snprintf(wm_class, 256, "%s", eq + 1);
        } else if (strcmp(line, "Exec") == 0) {
            steam_app[0] = '\0';
            vela_steam_app_id(eq + 1, steam_app);
        }
    }
    free(line);
    fclose(file);
    if (status < 0) {
        icon[0] = '\0';
        wm_class[0] = '\0';
        steam_app[0] = '\0';
        return false;
    }
    return true;
}

// The .desktop files under `dir` (relative: the part of the id after `apps`),
// recursively. Linked directories aren't followed.
static void scan_applications(struct vela_icons *icons, const char *apps, const char *relative)
{
    char dir_path[PATH_MAX];
    snprintf(dir_path, sizeof(dir_path), "%s%s%s", apps, *relative ? "/" : "", relative);
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[PATH_MAX];
        char path[PATH_MAX];
        struct stat link_info;
        if (!vela_format(child, sizeof(child), "%s%s%s", relative, *relative ? "/" : "", entry->d_name)
            || !vela_format(path, sizeof(path), "%s/%s", apps, child) || lstat(path, &link_info) != 0) {
            continue;
        }
        if (S_ISDIR(link_info.st_mode)) {
            scan_applications(icons, apps, child);
            continue;
        }
        struct stat info;
        size_t length = strlen(child);
        if (stat(path, &info) != 0 || !S_ISREG(info.st_mode) || length <= 8
            || strcmp(child + length - 8, ".desktop") != 0) {
            continue;
        }
        char icon[256];
        char wm_class[256];
        char steam_app[VELA_STEAM_APP_ID_SIZE];
        if (!read_desktop_entry(path, icon, wm_class, steam_app) || !icon[0]) {
            continue;
        }
        // The id with subdirectories joined by '-' (Desktop Entry spec).
        child[length - 8] = '\0';
        for (char *c = child; *c; ++c) {
            if (*c == '/') {
                *c = '-';
            }
        }
        lowercase(child);
        icon_names_add(&icons->by_id, child, icon);
        if (wm_class[0]) {
            lowercase(wm_class);
            icon_names_add(&icons->by_class, wm_class, icon);
        }
        if (steam_app[0]) {
            icon_names_add(&icons->by_steam, steam_app, icon);
        }
    }
    closedir(dir);
}

static void load_desktop_entries(struct vela_icons *icons)
{
    icons->desktop_loaded = true;
    struct strings dirs = { 0 };
    data_dirs(&dirs);
    for (int i = 0; i < dirs.count; ++i) {
        char apps[PATH_MAX];
        snprintf(apps, sizeof(apps), "%s/applications", dirs.items[i]);
        scan_applications(icons, apps, "");
    }
    strings_free(&dirs);
}

// The app's icon name. From the safest rule: the .desktop name is the app_id,
// then the X11 class, then the Steam game its shortcut starts, then the last
// part of a reverse-domain id (the first in alphabetical order); finally the
// app_id itself, because the theme often has an icon named after the app.
//
// The app_id comes from the client, which chooses it freely: it is only ever
// an icon name, one file name component, never a path. An absolute path is
// accepted only from a .desktop file's Icon= (docs/security-model.md).
// lookup() checks the component before any desktop entry can match it.
static const char *icon_name(struct vela_icons *icons, const char *app_id)
{
    if (!icons->desktop_loaded) {
        load_desktop_entries(icons);
    }
    char id[256];
    snprintf(id, sizeof(id), "%s", app_id);
    lowercase(id);
    const char *icon = icon_names_find(&icons->by_id, id);
    if (!icon) {
        icon = icon_names_find(&icons->by_class, id);
    }
    if (!icon) {
        icon = icon_names_find(&icons->by_steam, id);
    }
    if (icon) {
        return icon;
    }
    const char *best_id = NULL;
    for (int i = 0; i < icons->by_id.count; ++i) {
        const char *desktop_id = icons->by_id.items[i].key;
        const char *dot = strrchr(desktop_id, '.');
        if (dot && strcmp(dot + 1, id) == 0 && (!best_id || strcmp(desktop_id, best_id) < 0)) {
            best_id = desktop_id;
            icon = icons->by_id.items[i].icon;
        }
    }
    return icon ? icon : app_id;
}

static void load_theme_dirs(struct vela_icons *icons)
{
    icons->theme_dirs_loaded = true;
    char root[PATH_MAX];
    char path[PATH_MAX];
    for (int t = 0; t < icons->theme_chain.count; ++t) {
        const char *theme = icons->theme_chain.items[t];
        // Per the Icon Theme Specification, a theme's index.theme need only
        // exist in one base directory (e.g. /usr/share/icons/hicolor); merge
        // index.theme definitions across every base directory so a narrow user
        // index.theme (e.g. ~/.icons/hicolor with only scalable) cannot hide
        // system-defined size directories from another base dir without an
        // index.theme of its own (such as Steam's icons under
        // ~/.local/share/icons/hicolor).
        struct vela_icon_theme_dir *shared_dirs = NULL;
        int shared_count = 0;
        int shared_capacity = 0;
        for (int b = 0; b < icons->icon_dirs.count; ++b) {
            if (!vela_format(path, sizeof(path), "%s/%s/index.theme", icons->icon_dirs.items[b], theme)
                || !exists(path)) {
                continue;
            }
            struct vela_icon_theme_dir *part = NULL;
            int part_count = vela_icon_theme_dirs_read(path, &part);
            for (int d = 0; d < part_count; ++d) {
                bool duplicate = false;
                for (int s = 0; s < shared_count; ++s) {
                    if (strcmp(shared_dirs[s].name, part[d].name) == 0) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) {
                    shared_dirs = vela_grow(shared_dirs, &shared_capacity, shared_count + 1, sizeof(*shared_dirs));
                    shared_dirs[shared_count++] = part[d];
                }
            }
            free(part);
        }
        if (shared_count == 0) {
            free(shared_dirs);
            continue;
        }
        for (int b = 0; b < icons->icon_dirs.count; ++b) {
            struct stat info;
            if (!vela_format(root, sizeof(root), "%s/%s", icons->icon_dirs.items[b], theme) || stat(root, &info) != 0
                || !S_ISDIR(info.st_mode)) {
                continue;
            }
            const struct vela_icon_theme_dir *source = shared_dirs;
            int count = shared_count;
            struct vela_icon_theme_dir *local_dirs = NULL;
            if (vela_format(path, sizeof(path), "%s/index.theme", root) && exists(path)) {
                int local_count = vela_icon_theme_dirs_read(path, &local_dirs);
                if (local_count > 0) {
                    source = local_dirs;
                    count = local_count;
                } else {
                    free(local_dirs);
                    local_dirs = NULL;
                }
            }
            struct vela_icon_theme_dir *kept_dirs = NULL;
            int kept = 0;
            int kept_capacity = 0;
            for (int d = 0; d < count; ++d) {
                // Keep only safe, existing subdirectories so misses avoid
                // redundant access() checks on absent theme directories.
                if (!vela_relative_path_safe(source[d].name)
                    || !vela_format(path, sizeof(path), "%s/%s", root, source[d].name) || !exists(path)) {
                    continue;
                }
                kept_dirs = vela_grow(kept_dirs, &kept_capacity, kept + 1, sizeof(*kept_dirs));
                kept_dirs[kept++] = source[d];
            }
            free(local_dirs);
            if (kept == 0) {
                free(kept_dirs);
                continue;
            }
            icons->theme_roots = vela_grow(icons->theme_roots, &icons->theme_root_capacity, icons->theme_root_count + 1,
                sizeof(*icons->theme_roots));
            icons->theme_roots[icons->theme_root_count++] = (struct cached_theme_root) {
                .theme_index = t,
                .root = vela_strdup(root),
                .dirs = kept_dirs,
                .dir_count = kept,
            };
        }
        free(shared_dirs);
    }
}

// The file of icon `name` for `size` pixels, in `out`; false if there is none.
// In the theme and those it inherits: the directory with the closest size; on
// a tie, the SVG (drawn exactly at any size).
static bool find_file(struct vela_icons *icons, const char *name, int size, char *out, size_t out_size)
{
    if (!name || !*name) {
        return false;
    }
    if (name[0] == '/') {
        // Icon=/absolute/path is explicitly supported by .desktop files.
        snprintf(out, out_size, "%s", name);
        return exists(name);
    }
    if (!vela_relative_path_safe(name)) {
        return false;
    }
    if (!icons->theme_dirs_loaded) {
        load_theme_dirs(icons);
    }
    char path[PATH_MAX];
    int r = 0;
    for (int t = 0; t < icons->theme_chain.count; ++t) {
        bool found = false;
        int best_score = INT_MAX;
        while (r < icons->theme_root_count && icons->theme_roots[r].theme_index == t) {
            const struct cached_theme_root *tr = &icons->theme_roots[r++];
            for (int d = 0; d < tr->dir_count; ++d) {
                static const char *const extensions[] = { ".svg", ".png" };
                for (int e = 0; e < 2; ++e) {
                    if (!vela_format(path, sizeof(path), "%s/%s/%s%s", tr->root, tr->dirs[d].name, name, extensions[e])
                        || !exists(path)) {
                        continue;
                    }
                    const int score = vela_icon_dir_score(&tr->dirs[d], size, e == 0);
                    if (score < best_score) {
                        best_score = score;
                        snprintf(out, out_size, "%s", path);
                        found = true;
                    }
                }
            }
        }
        if (found) {
            return true;
        }
    }
    static const char *const pixmaps[] = { ".svg", ".png" };
    for (int e = 0; e < 2; ++e) {
        snprintf(path, sizeof(path), "/usr/share/pixmaps/%s%s", name, pixmaps[e]);
        if (exists(path)) {
            snprintf(out, out_size, "%s", path);
            return true;
        }
    }
    return false;
}

#if VELA_HAVE_RSVG
// The whole icon file, at most VELA_ICON_FILE_MAX bytes, in a buffer the
// caller frees; NULL if it cannot be read, is not a regular file or is
// larger. Opened like every metadata file (path_security.h): nonblocking, so
// a FIFO is refused without waiting for a writer, and checked to be a
// regular file before a byte is read. The decoders then work on this buffer
// alone and never open a file themselves.
static unsigned char *read_icon_file(const char *path, size_t *length)
{
    int fd = vela_path_open_read(path);
    if (fd < 0) {
        return NULL;
    }
    struct stat info;
    if (fstat(fd, &info) != 0 || info.st_size < 0 || (uintmax_t)info.st_size > VELA_ICON_FILE_MAX) {
        close(fd);
        return NULL;
    }
    // One byte more than the limit, so a file that grew meanwhile is caught.
    size_t capacity = (size_t)info.st_size + 1;
    unsigned char *data = VELA_NEW_N(unsigned char, capacity);
    size_t used = 0;
    while (used < capacity) {
        ssize_t n = read(fd, data + used, capacity - used);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            // An error after part of the file: never a shorter icon.
            close(fd);
            free(data);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        used += (size_t)n;
    }
    close(fd);
    if (used == 0 || used > VELA_ICON_FILE_MAX || used == capacity) {
        free(data);
        return NULL;
    }
    *length = used;
    return data;
}

struct png_reader {
    const unsigned char *data;
    size_t length;
    size_t offset;
};

static cairo_status_t read_png(void *closure, unsigned char *out, unsigned int count)
{
    struct png_reader *reader = closure;
    if (count > reader->length - reader->offset) {
        return CAIRO_STATUS_READ_ERROR;
    }
    memcpy(out, reader->data + reader->offset, count);
    reader->offset += count;
    return CAIRO_STATUS_SUCCESS;
}
#endif

static void render(const char *path, int size, struct vela_image *image)
{
#if VELA_HAVE_RSVG
    size_t file_length = 0;
    unsigned char *file = read_icon_file(path, &file_length);
    if (!file) {
        return;
    }
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t *cr = cairo_create(surface);
    bool ok = false;
    size_t length = strlen(path);
    if (length > 4 && strcmp(path + length - 4, ".svg") == 0) {
        GError *error = NULL;
        // From memory, without a base file: librsvg then loads no external
        // file an SVG refers to (only data: URLs), so drawing opens nothing.
        RsvgHandle *handle = rsvg_handle_new_from_data(file, file_length, &error);
        if (handle) {
            RsvgRectangle viewport = { 0, 0, (double)size, (double)size };
            ok = rsvg_handle_render_document(handle, cr, &viewport, &error);
            g_object_unref(handle);
        }
        if (error) {
            g_error_free(error);
        }
    } else if (vela_icon_png_size_acceptable(file, file_length)) {
        struct png_reader reader = { file, file_length, 0 };
        cairo_surface_t *png = cairo_image_surface_create_from_png_stream(read_png, &reader);
        if (cairo_surface_status(png) == CAIRO_STATUS_SUCCESS) {
            int w = cairo_image_surface_get_width(png);
            int h = cairo_image_surface_get_height(png);
            double scale = (double)size / (w > h ? w : h);
            cairo_translate(cr, (size - w * scale) / 2.0, (size - h * scale) / 2.0);
            cairo_scale(cr, scale, scale);
            cairo_set_source_surface(cr, png, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
            cairo_paint(cr);
            ok = true;
        }
        cairo_surface_destroy(png);
    }
    free(file);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    if (ok) {
        // Cairo ARGB32 is already premultiplied ARGB8888, row by row.
        int stride = cairo_image_surface_get_stride(surface);
        const unsigned char *data = cairo_image_surface_get_data(surface);
        image->width = size;
        image->height = size;
        image->pixels = VELA_NEW_N(uint32_t, vela_size_mul((size_t)size, (size_t)size));
        for (int y = 0; y < size; ++y) {
            memcpy(&image->pixels[(size_t)y * (size_t)size], data + (size_t)y * (size_t)stride, (size_t)size * 4);
        }
    }
    cairo_surface_destroy(surface);
#else
    (void)path;
    (void)size;
    (void)image;
#endif
}

static void draw_name(struct vela_icons *icons, const char *name, int size, struct vela_image *image)
{
    char path[PATH_MAX];
    if (find_file(icons, name, size, path, sizeof(path))) {
        render(path, size, image);
    }
}

static bool lookup(struct vela_icons *icons, const char *id, bool theme_only, int size, struct vela_image *out)
{
    *out = (struct vela_image) { 0 };
    // Neither a .desktop id nor an icon file's name is this long (NAME_MAX),
    // so there is nothing to find, and nothing to remember: the cache's keys
    // stay short whatever a client sends.
    if (!vela_path_component_safe(id) || strlen(id) > VELA_ICON_APP_ID_MAX) {
        return false;
    }
    // A slash cannot occur in an app_id key. Keep theme names separate:
    // xdg_toplevel_icon.set_name never names a desktop entry.
    char theme_key[VELA_ICON_APP_ID_MAX + 2];
    if (theme_only) {
        snprintf(theme_key, sizeof(theme_key), "/%s", id);
    }
    const char *key = theme_only ? theme_key : id;
    const struct vela_image *cached = vela_icon_cache_find(icons->cache, key, size);
    if (!cached) {
        struct vela_image drawn = { 0 };
        const char *name = theme_only ? id : icon_name(icons, id);
        draw_name(icons, name, size, &drawn);
        if (!drawn.pixels && strcmp(name, id) != 0) {
            draw_name(icons, id, size, &drawn);
        }
        char steam[VELA_STEAM_APP_ID_SIZE];
        if (!drawn.pixels && !theme_only && vela_steam_icon_name(id, steam) && strcmp(name, steam) != 0) {
            draw_name(icons, steam, size, &drawn);
        }
        if (!drawn.pixels) {
            wlr_log(WLR_DEBUG, "Icons: no icon for %s", id);
        }
        // A miss is remembered too: it is the lookup that searched the most.
        cached = vela_icon_cache_insert(icons->cache, key, size, &drawn);
    }
    if (!cached->pixels) {
        return false;
    }
    // A copy, because the cache may evict this entry at the next request
    // while the caller's image is still on screen.
    size_t count = vela_size_mul((size_t)cached->width, (size_t)cached->height);
    out->width = cached->width;
    out->height = cached->height;
    out->pixels = VELA_NEW_N(uint32_t, count);
    memcpy(out->pixels, cached->pixels, vela_size_mul(count, sizeof(uint32_t)));
    return true;
}

bool vela_icons_app(struct vela_icons *icons, const char *app_id, int size, struct vela_image *out)
{
    return lookup(icons, app_id, false, size, out);
}

bool vela_icons_named(struct vela_icons *icons, const char *name, int size, struct vela_image *out)
{
    return lookup(icons, name, true, size, out);
}

int vela_icons_cached(const struct vela_icons *icons)
{
    return vela_icon_cache_count(icons->cache);
}

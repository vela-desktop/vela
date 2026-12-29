// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The title bars' icons under a client that keeps changing its app_id
// (docs/memory-allocation-policy.md, "Aggregate growth"), through
// vela_icons_app as decoration.c calls it, on an icon theme written here:
// the cache stays within VELA_ICON_CACHE_BUDGET; an icon handed out stays
// valid after its entry is evicted, and is drawn again when asked for; a
// recently used entry survives and the oldest goes; a miss is remembered;
// an app_id too long to have an icon is never remembered.
//
// The client's app_id is never a path (docs/security-model.md): an absolute
// or multi-component app_id finds nothing, while a .desktop file's absolute
// Icon= still works. A FIFO, whether as the app_id, as an Icon=, as a theme's
// icon or as its index.theme, is refused without waiting for a writer (an
// alarm fails the test instead of hanging it), and so is a device. Files
// over VELA_ICON_FILE_MAX bytes and PNGs over VELA_ICON_PNG_SIDE_MAX pixels a
// side are not drawn, and neither are empty, foreign or truncated PNGs.
//
// A Steam game's window finds the icon of the shortcut that starts it, or
// Steam's installed icon when there is no shortcut (common/steamgame.h).
//
// Without librsvg nothing is ever drawn: the cases that need an icon found
// are skipped, the others run on misses alone.

#include "icon_cache.h"
#include "icons.h"
#include "../../common/steamgame.h"

#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if VELA_HAVE_RSVG
#include <cairo.h>
#endif

// CTest builds with NDEBUG in RelWithDebInfo, so assert() would skip checks.
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAILED: %s (%s:%d)\n", #expr, __FILE__, __LINE__); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

#define BUDGET VELA_ICON_CACHE_BUDGET

// Premultiplied ARGB8888 of the opaque colors the icons are filled with.
#define RED 0xffff0000u
#define GREEN 0xff00ff00u
#define BLUE 0xff0000ffu
#define YELLOW 0xffffff00u

static char root[PATH_MAX];
static char apps_dir[PATH_MAX]; // the theme's directory of app icons

static void make_dir(const char *relative)
{
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/%s", root, relative) < (int)sizeof(path));
    CHECK(mkdir(path, 0700) == 0);
}

static void write_text(const char *path, const char *text)
{
    // Created for the owner only, whatever the umask (fopen asks for 0666).
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    FILE *file = fdopen(fd, "w");
    CHECK(file);
    CHECK(fputs(text, file) >= 0);
    CHECK(fclose(file) == 0);
}

// The theme's icon of `app_id`: a square filled with `color`.
static void write_icon(const char *app_id, uint32_t color)
{
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/%s.svg", apps_dir, app_id) < (int)sizeof(path));
    char svg[256];
    snprintf(svg, sizeof(svg),
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
        "<rect width=\"16\" height=\"16\" fill=\"#%06x\"/></svg>\n",
        (unsigned)(color & 0xffffffu));
    write_text(path, svg);
}

// Whether the image is size x size with every pixel `color`. It reads every
// pixel, so under ASan a freed image fails here.
static bool filled(const struct vela_image *image, int size, uint32_t color)
{
    if (!image->pixels || image->width != size || image->height != size) {
        return false;
    }
    for (int i = 0; i < size * size; ++i) {
        if (image->pixels[i] != color) {
            return false;
        }
    }
    return true;
}

static void check_steam_exec(const char *exec, const char *expected)
{
    char app_id[VELA_STEAM_APP_ID_SIZE];
    bool found = vela_steam_app_id(exec, app_id);
    if (found != (expected[0] != '\0') || strcmp(app_id, expected) != 0) {
        fprintf(stderr, "Exec=%s gave \"%s\", not \"%s\"\n", exec, app_id, expected);
        exit(EXIT_FAILURE);
    }
}

// Which game an Exec= starts, as its windows' app_id; "" for none.
static void test_steam_exec(void)
{
    check_steam_exec("steam steam://rungameid/250900", "steam_app_250900");
    check_steam_exec("steam \"steam://rungameid/250900\"", "steam_app_250900");
    check_steam_exec("flatpak run com.valvesoftware.Steam steam://rungameid/250900 -x", "steam_app_250900");
    check_steam_exec("steam://rungameid/250900", "steam_app_250900");
    check_steam_exec("steam steam://rungameid/4294967295", "steam_app_4294967295");
    // Added to Steam by hand: 2359161070 << 32 | 0x02000000. That lower half
    // alone is an ordinary id, and another lower half is no such game.
    check_steam_exec("steam steam://rungameid/10132519641679921152", "steam_app_2359161070");
    check_steam_exec("steam steam://rungameid/33554432", "steam_app_33554432");
    check_steam_exec("steam steam://rungameid/10132519641679921153", "");
    // The first valid one, past what isn't.
    check_steam_exec("steam steam://rungameid/x steam://rungameid/250900", "steam_app_250900");
    check_steam_exec("", "");
    check_steam_exec("steam %U", "");
    check_steam_exec("steam steam://rungameid/", "");
    check_steam_exec("steam steam://rungameid/0", "");
    check_steam_exec("steam steam://rungameid/250900x", "");
    check_steam_exec("steam steam://rungameid/-250900", "");
    check_steam_exec("steam xsteam://rungameid/250900", "");
    check_steam_exec("steam steam://store/250900", "");
    check_steam_exec("steam steam://rungameid/99999999999999999999999", ""); // over 64 bits
}

static void test_steam_icon_name(void)
{
    char name[VELA_STEAM_APP_ID_SIZE];
    CHECK(vela_steam_icon_name("steam_app_1", name));
    CHECK(strcmp(name, "steam_icon_1") == 0);
    CHECK(vela_steam_icon_name("steam_app_4294967295", name));
    CHECK(strcmp(name, "steam_icon_4294967295") == 0);
    CHECK(!vela_steam_icon_name("steam_icon_1", name));
    CHECK(!vela_steam_icon_name("steam_app_", name));
    CHECK(!vela_steam_icon_name("steam_app_0", name));
    CHECK(!vela_steam_icon_name("steam_app_01", name));
    CHECK(!vela_steam_icon_name("steam_app_+1", name));
    CHECK(!vela_steam_icon_name("steam_app_1x", name));
    CHECK(!vela_steam_icon_name("steam_app_4294967296", name));
    CHECK(!vela_steam_icon_name("steam_app_10132519641679921152", name));
}

// `count` requests for app_ids never asked before and without an icon: each
// adds a miss to the cache.
static void misses(struct vela_icons *icons, int count)
{
    static int next;
    for (int i = 0; i < count; ++i) {
        char app_id[64];
        snprintf(app_id, sizeof(app_id), "vela-icons-test.unknown%d", next++);
        struct vela_image image;
        CHECK(!vela_icons_app(icons, app_id, 16, &image));
        CHECK(!image.pixels && image.width == 0 && image.height == 0);
        CHECK(vela_icons_cached(icons) <= BUDGET);
    }
}

// A client cycling through app_ids, on outputs of several scales, some with
// an icon and most without: the cache never passes its budget.
static void test_budget(void)
{
    struct vela_icons *icons = vela_icons_create();
    CHECK(vela_icons_cached(icons) == 0);
    static const int sizes[] = { 16, 20, 24, 32 };
    int found = 0;
    for (int i = 0; i < 3 * BUDGET; ++i) {
        char app_id[64];
        snprintf(app_id, sizeof(app_id), "vela-icons-test.cycle%d", i / 2);
        bool has_file = (i / 2) % 4 == 0;
        if (has_file && i % 2 == 0) {
            write_icon(app_id, RED);
        }
        int size = sizes[i % 4];
        struct vela_image image;
        bool ok = vela_icons_app(icons, app_id, size, &image);
#if VELA_HAVE_RSVG
        CHECK(ok == has_file);
#else
        CHECK(!ok);
#endif
        if (ok) {
            CHECK(filled(&image, size, RED));
            ++found;
        } else {
            CHECK(!image.pixels);
        }
        vela_image_finish(&image);
        int expected = i + 1 < BUDGET ? i + 1 : BUDGET;
        CHECK(vela_icons_cached(icons) == expected);
    }
#if VELA_HAVE_RSVG
    CHECK(found == 3 * BUDGET / 4);
#else
    CHECK(found == 0);
#endif
    vela_icons_destroy(icons);
}

// A miss is remembered (the theme is not searched again), counts toward the
// budget, and is evicted like any entry.
static void test_miss_is_remembered(void)
{
    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(!vela_icons_app(icons, "vela-icons-test.late", 16, &image));
    CHECK(vela_icons_cached(icons) == 1);
    // The icon appears on disk, but the answer is the remembered one.
    write_icon("vela-icons-test.late", GREEN);
    CHECK(!vela_icons_app(icons, "vela-icons-test.late", 16, &image));
    CHECK(vela_icons_cached(icons) == 1);
    // Another size is another entry.
    bool other_size = vela_icons_app(icons, "vela-icons-test.late", 32, &image);
    CHECK(vela_icons_cached(icons) == 2);
    vela_image_finish(&image);
    // Once the miss is evicted, the theme is searched again.
    misses(icons, BUDGET);
    CHECK(vela_icons_cached(icons) == BUDGET);
    bool again = vela_icons_app(icons, "vela-icons-test.late", 16, &image);
#if VELA_HAVE_RSVG
    CHECK(other_size);
    CHECK(again && filled(&image, 16, GREEN));
#else
    CHECK(!other_size && !again);
#endif
    vela_image_finish(&image);
    vela_icons_destroy(icons);
}

// An app_id longer than any file name has no icon and takes no entry; the
// longest one that can have an icon takes one.
static void test_long_app_id(void)
{
    struct vela_icons *icons = vela_icons_create();
    char app_id[VELA_ICON_APP_ID_MAX + 2];
    memset(app_id, 'a', sizeof(app_id));
    app_id[VELA_ICON_APP_ID_MAX + 1] = '\0';
    struct vela_image image;
    for (int i = 0; i < 2 * BUDGET; ++i) {
        // Distinct every time.
        snprintf(app_id, 16, "%015d", i);
        app_id[15] = 'a';
        CHECK(strlen(app_id) == VELA_ICON_APP_ID_MAX + 1);
        CHECK(!vela_icons_app(icons, app_id, 16, &image));
        CHECK(!image.pixels);
        CHECK(vela_icons_cached(icons) == 0);
    }
    app_id[VELA_ICON_APP_ID_MAX] = '\0';
    CHECK(!vela_icons_app(icons, app_id, 16, &image));
    CHECK(vela_icons_cached(icons) == 1);
    vela_icons_destroy(icons);
}

#if VELA_HAVE_RSVG
static void write_theme(const char *name, uint32_t color)
{
    char relative[PATH_MAX];
    char path[PATH_MAX];
    CHECK(snprintf(relative, sizeof(relative), "data/icons/%s", name) < (int)sizeof(relative));
    make_dir(relative);
    CHECK(snprintf(relative, sizeof(relative), "data/icons/%s/scalable", name) < (int)sizeof(relative));
    make_dir(relative);
    CHECK(snprintf(relative, sizeof(relative), "data/icons/%s/scalable/apps", name) < (int)sizeof(relative));
    make_dir(relative);
    CHECK(snprintf(path, sizeof(path), "%s/data/icons/%s/index.theme", root, name) < (int)sizeof(path));
    write_text(path, "[Icon Theme]\nDirectories=scalable/apps\n\n[scalable/apps]\nSize=16\nType=Scalable\n");
    CHECK(snprintf(apps_dir, sizeof(apps_dir), "%s/data/icons/%s/scalable/apps", root, name) < (int)sizeof(apps_dir));
    write_icon("vela-icons-test.theme", color);
}

static void test_theme_reload(void)
{
    write_theme("vela-red", RED);
    write_theme("vela-blue", BLUE);
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/config/kdeglobals", root) < (int)sizeof(path));
    write_text(path, "[Icons]\nTheme=vela-red\n");

    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(vela_icons_app(icons, "vela-icons-test.theme", 16, &image));
    CHECK(filled(&image, 16, RED));
    vela_image_finish(&image);

    write_text(path, "[Icons]\nTheme=vela-blue\n");
    vela_icons_destroy(icons);
    icons = vela_icons_create();
    CHECK(vela_icons_app(icons, "vela-icons-test.theme", 16, &image));
    CHECK(filled(&image, 16, BLUE));
    vela_image_finish(&image);
    vela_icons_destroy(icons);

    // A theme in ~/.icons, the legacy place Settings offers too.
    make_dir(".icons");
    make_dir(".icons/vela-legacy");
    make_dir(".icons/vela-legacy/scalable");
    make_dir(".icons/vela-legacy/scalable/apps");
    char index[PATH_MAX];
    CHECK(snprintf(index, sizeof(index), "%s/.icons/vela-legacy/index.theme", root) < (int)sizeof(index));
    write_text(index, "[Icon Theme]\nDirectories=scalable/apps\n\n[scalable/apps]\nSize=16\nType=Scalable\n");
    CHECK(snprintf(apps_dir, sizeof(apps_dir), "%s/.icons/vela-legacy/scalable/apps", root) < (int)sizeof(apps_dir));
    write_icon("vela-icons-test.legacy", GREEN);
    write_text(path, "[Icons]\nTheme=vela-legacy\n");
    icons = vela_icons_create();
    CHECK(vela_icons_app(icons, "vela-icons-test.legacy", 16, &image));
    CHECK(filled(&image, 16, GREEN));
    vela_image_finish(&image);
    vela_icons_destroy(icons);

    write_text(path, "[Icons]\nTheme=hicolor\n");
    CHECK(snprintf(apps_dir, sizeof(apps_dir), "%s/data/icons/hicolor/scalable/apps", root) < (int)sizeof(apps_dir));
}

// A title bar holds its icon while the entry it came from is evicted: the
// held image is untouched, and the same request draws the icon again.
static void test_held_icon_outlives_eviction(void)
{
    struct vela_icons *icons = vela_icons_create();
    write_icon("vela-icons-test.held", RED);
    struct vela_image held;
    CHECK(vela_icons_app(icons, "vela-icons-test.held", 32, &held));
    CHECK(filled(&held, 32, RED));
    // The file changes, so that a new drawing can be told from the entry.
    write_icon("vela-icons-test.held", BLUE);
    struct vela_image second;
    CHECK(vela_icons_app(icons, "vela-icons-test.held", 32, &second));
    CHECK(filled(&second, 32, RED)); // still the entry
    CHECK(second.pixels != held.pixels); // each caller has its own copy

    misses(icons, BUDGET); // the entry is evicted
    CHECK(vela_icons_cached(icons) == BUDGET);
    CHECK(filled(&held, 32, RED));
    CHECK(filled(&second, 32, RED));

    // Asked again, the evicted icon is searched and drawn again.
    struct vela_image again;
    CHECK(vela_icons_app(icons, "vela-icons-test.held", 32, &again));
    CHECK(filled(&again, 32, BLUE));
    CHECK(vela_icons_cached(icons) == BUDGET);
    CHECK(filled(&held, 32, RED));

    // The images outlive the loader too.
    vela_icons_destroy(icons);
    CHECK(filled(&held, 32, RED));
    CHECK(filled(&second, 32, RED));
    CHECK(filled(&again, 32, BLUE));
    vela_image_finish(&held);
    vela_image_finish(&second);
    vela_image_finish(&again);
}

// The least recently used entry is the one evicted: an icon asked for again
// stays, an icon not asked for since goes.
static void test_recently_used_survives(void)
{
    struct vela_icons *icons = vela_icons_create();
    write_icon("vela-icons-test.old", YELLOW);
    write_icon("vela-icons-test.kept", GREEN);
    struct vela_image image;
    CHECK(vela_icons_app(icons, "vela-icons-test.old", 16, &image));
    CHECK(filled(&image, 16, YELLOW));
    vela_image_finish(&image);
    CHECK(vela_icons_app(icons, "vela-icons-test.kept", 16, &image));
    CHECK(filled(&image, 16, GREEN));
    vela_image_finish(&image);
    // From here a blue icon means "drawn again": the entry had been evicted.
    write_icon("vela-icons-test.old", BLUE);
    write_icon("vela-icons-test.kept", BLUE);

    misses(icons, BUDGET - 2); // full: old, kept, the misses
    CHECK(vela_icons_cached(icons) == BUDGET);
    CHECK(vela_icons_app(icons, "vela-icons-test.kept", 16, &image));
    CHECK(filled(&image, 16, GREEN)); // used: now the most recent
    vela_image_finish(&image);

    misses(icons, 1); // evicts the least recently used: old
    CHECK(vela_icons_app(icons, "vela-icons-test.old", 16, &image));
    CHECK(filled(&image, 16, BLUE));
    vela_image_finish(&image);
    CHECK(vela_icons_app(icons, "vela-icons-test.kept", 16, &image));
    CHECK(filled(&image, 16, GREEN)); // older than every miss, yet kept
    vela_image_finish(&image);

    // Not used while a whole budget of other entries arrives: evicted.
    misses(icons, BUDGET);
    CHECK(vela_icons_app(icons, "vela-icons-test.kept", 16, &image));
    CHECK(filled(&image, 16, BLUE));
    vela_image_finish(&image);
    CHECK(vela_icons_cached(icons) == BUDGET);
    vela_icons_destroy(icons);
}
#endif

// A FIFO nobody ever writes to: opening it for reading without O_NONBLOCK
// would wait forever.
static void make_fifo(const char *path)
{
    CHECK(mkfifo(path, 0600) == 0);
}

static void on_alarm(int signal_number)
{
    (void)signal_number;
    static const char message[] = "FAILED: the icon loader blocked (on a FIFO?)\n";
    ssize_t ignored = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)ignored;
    _exit(EXIT_FAILURE);
}

// The app_id is only ever an icon name. A FIFO named by an absolute app_id
// is never opened, so the request returns at once, in every build.
static void test_app_id_is_never_a_path(void)
{
    struct vela_icons *icons = vela_icons_create();
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/client-fifo.png", root) < (int)sizeof(path));
    make_fifo(path);
    struct vela_image image;
    CHECK(!vela_icons_app(icons, path, 16, &image));
    CHECK(!image.pixels);
#if VELA_HAVE_RSVG
    // A real icon, named by its absolute path: still nothing.
    CHECK(snprintf(path, sizeof(path), "%s/client-icon.svg", root) < (int)sizeof(path));
    write_text(path,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
        "<rect width=\"16\" height=\"16\" fill=\"#ff0000\"/></svg>\n");
    CHECK(!vela_icons_app(icons, path, 16, &image));
    path[strlen(path) - 4] = '\0'; // without the extension, as a theme name
    CHECK(!vela_icons_app(icons, path, 16, &image));
    // A theme icon in a subdirectory of an icon directory: an app_id with a
    // '/' does not reach it, the same name without one does.
    char dir[PATH_MAX];
    CHECK(snprintf(dir, sizeof(dir), "%s/sub", apps_dir) < (int)sizeof(dir));
    CHECK(mkdir(dir, 0700) == 0);
    CHECK(snprintf(path, sizeof(path), "%s/vela-icons-test.nested.svg", dir) < (int)sizeof(path));
    write_text(path,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
        "<rect width=\"16\" height=\"16\" fill=\"#ff0000\"/></svg>\n");
    CHECK(!vela_icons_app(icons, "sub/vela-icons-test.nested", 16, &image));
    write_icon("vela-icons-test.flat", RED);
    CHECK(vela_icons_app(icons, "vela-icons-test.flat", 16, &image));
    CHECK(filled(&image, 16, RED));
    vela_image_finish(&image);
#endif
    vela_icons_destroy(icons);
}

// A theme whose index.theme is a FIFO is skipped without waiting on it, and
// the next theme in the chain (hicolor) answers.
static void test_index_theme_fifo(void)
{
    make_dir("data/icons/vela-fifo");
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/data/icons/vela-fifo/index.theme", root) < (int)sizeof(path));
    make_fifo(path);
    char kdeglobals[PATH_MAX];
    CHECK(snprintf(kdeglobals, sizeof(kdeglobals), "%s/config/kdeglobals", root) < (int)sizeof(kdeglobals));
    write_text(kdeglobals, "[Icons]\nTheme=vela-fifo\n");
    write_icon("vela-icons-test.fallback", GREEN);

    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    bool ok = vela_icons_app(icons, "vela-icons-test.fallback", 16, &image);
#if VELA_HAVE_RSVG
    CHECK(ok && filled(&image, 16, GREEN));
#else
    CHECK(!ok);
#endif
    vela_image_finish(&image);
    vela_icons_destroy(icons);
    write_text(kdeglobals, "[Icons]\nTheme=hicolor\n");
}

#if VELA_HAVE_RSVG
// The .desktop file of app `id`, with Icon=`icon`.
static void write_desktop(const char *id, const char *icon)
{
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/data/applications/%s.desktop", root, id) < (int)sizeof(path));
    char text[PATH_MAX + 128];
    CHECK(snprintf(text, sizeof(text), "[Desktop Entry]\nType=Application\nName=%s\nIcon=%s\n", id, icon)
        < (int)sizeof(text));
    write_text(path, text);
}

// Whether the image is size x size and its middle pixel `color`: a PNG scaled
// down with Cairo's filter may blend its edges with transparency.
static bool centered(const struct vela_image *image, int size, uint32_t color)
{
    return image->pixels && image->width == size && image->height == size
        && image->pixels[(size / 2) * size + size / 2] == color;
}

// A PNG of width x height pixels, opaque `color`.
static void write_png(const char *path, int width, int height, uint32_t color)
{
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    CHECK(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
    cairo_t *cr = cairo_create(surface);
    cairo_set_source_rgb(cr, ((color >> 16) & 0xff) / 255.0, ((color >> 8) & 0xff) / 255.0, (color & 0xff) / 255.0);
    cairo_paint(cr);
    cairo_destroy(cr);
    CHECK(cairo_surface_write_to_png(surface, path) == CAIRO_STATUS_SUCCESS);
    cairo_surface_destroy(surface);
}

// A .desktop file's absolute Icon= is still followed, to regular files only;
// an empty, foreign or truncated PNG draws nothing. An app_id with a '/'
// matches no StartupWMClass.
static void test_desktop_absolute_icon(void)
{
    make_dir("data/applications");
    make_dir("outside");
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/outside/absolute.svg", root) < (int)sizeof(path));
    write_text(path,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
        "<rect width=\"16\" height=\"16\" fill=\"#00ff00\"/></svg>\n");
    write_desktop("vela-icons-test-absolute", path);
    // The same icon by X11 class: a class with a '/' is no app_id, so it
    // matches nothing; the one without matches.
    char desktop[PATH_MAX];
    char text[2 * PATH_MAX];
    CHECK(snprintf(desktop, sizeof(desktop), "%s/data/applications/vela-icons-test-slash.desktop", root)
        < (int)sizeof(desktop));
    CHECK(snprintf(text, sizeof(text),
              "[Desktop Entry]\nType=Application\nName=Slash\nIcon=%s\n"
              "StartupWMClass=sub/vela-icons-test.class\n",
              path)
        < (int)sizeof(text));
    write_text(desktop, text);
    CHECK(snprintf(desktop, sizeof(desktop), "%s/data/applications/vela-icons-test-class.desktop", root)
        < (int)sizeof(desktop));
    CHECK(snprintf(text, sizeof(text),
              "[Desktop Entry]\nType=Application\nName=Class\nIcon=%s\n"
              "StartupWMClass=vela-icons-test.class\n",
              path)
        < (int)sizeof(text));
    write_text(desktop, text);
    CHECK(snprintf(path, sizeof(path), "%s/outside/absolute.png", root) < (int)sizeof(path));
    write_png(path, 32, 32, BLUE);
    write_desktop("vela-icons-test-png", path);
    CHECK(snprintf(path, sizeof(path), "%s/outside/fifo.png", root) < (int)sizeof(path));
    make_fifo(path);
    write_desktop("vela-icons-test-fifo", path);
    write_desktop("vela-icons-test-device", "/dev/zero");
    // An empty file, text that is no PNG, and a PNG cut after its header.
    CHECK(snprintf(path, sizeof(path), "%s/outside/empty.png", root) < (int)sizeof(path));
    write_text(path, "");
    write_desktop("vela-icons-test-empty", path);
    CHECK(snprintf(path, sizeof(path), "%s/outside/text.png", root) < (int)sizeof(path));
    write_text(path, "not a PNG, though long enough to hold a header\n");
    write_desktop("vela-icons-test-text", path);
    CHECK(snprintf(path, sizeof(path), "%s/outside/cut.png", root) < (int)sizeof(path));
    write_png(path, 32, 32, BLUE);
    CHECK(truncate(path, 40) == 0);
    write_desktop("vela-icons-test-cut", path);

    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(vela_icons_app(icons, "vela-icons-test-absolute", 16, &image));
    CHECK(filled(&image, 16, GREEN));
    vela_image_finish(&image);
    CHECK(!vela_icons_app(icons, "sub/vela-icons-test.class", 16, &image));
    CHECK(vela_icons_app(icons, "vela-icons-test.class", 16, &image));
    CHECK(filled(&image, 16, GREEN));
    vela_image_finish(&image);
    CHECK(vela_icons_app(icons, "vela-icons-test-png", 16, &image));
    CHECK(centered(&image, 16, BLUE));
    vela_image_finish(&image);
    CHECK(!vela_icons_app(icons, "vela-icons-test-fifo", 16, &image));
    CHECK(!vela_icons_app(icons, "vela-icons-test-device", 16, &image));
    CHECK(!vela_icons_app(icons, "vela-icons-test-empty", 16, &image));
    CHECK(!vela_icons_app(icons, "vela-icons-test-text", 16, &image));
    CHECK(!vela_icons_app(icons, "vela-icons-test-cut", 16, &image));
    CHECK(!image.pixels);
    vela_icons_destroy(icons);
}

// A shortcut in the applications directory with that Exec= and more keys.
static void write_launcher(const char *id, const char *icon, const char *exec, const char *more)
{
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/data/applications/%s.desktop", root, id) < (int)sizeof(path));
    char text[2048];
    CHECK(snprintf(text, sizeof(text), "[Desktop Entry]\nType=Application\nName=%s\nIcon=%s\nExec=%s\n%s", id, icon,
              exec, more)
        < (int)sizeof(text));
    write_text(path, text);
}

// A Steam game's window, "steam_app_<id>", has the icon of the shortcut that
// starts that game and of no other; an explicit StartupWMClass comes first.
static void test_steam_game(void)
{
    write_icon("steam_icon_250900", GREEN);
    write_icon("steam_icon_2359161070", BLUE);
    write_icon("steam_icon_77", YELLOW);
    write_icon("steam_icon_78", YELLOW);
    write_icon("steam_icon_79", YELLOW);
    write_icon("steam_app_79", BLUE);
    write_icon("vela-icons-test.explicit", RED);
    write_launcher("A Steam Game", "steam_icon_250900", "steam steam://rungameid/250900", "");
    write_launcher("Added By Hand", "steam_icon_2359161070", "steam steam://rungameid/10132519641679921152", "");
    write_launcher("Implicit", "steam_icon_250900", "steam steam://rungameid/77", "");
    write_launcher("Explicit", "vela-icons-test.explicit", "true", "StartupWMClass=steam_app_77\n");
    write_launcher("Missing Icon", "vela-icons-test.missing", "steam steam://rungameid/79", "");
    // Read into a buffer of 256 bytes, this id would lose its last digits.
    char cut[512];
    memset(cut, 'x', sizeof(cut));
    CHECK(snprintf(cut + 232, sizeof(cut) - 232, " steam://rungameid/991234") > 0);
    write_launcher("Cut", "steam_icon_250900", cut, "");

    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(vela_icons_app(icons, "steam_app_250900", 16, &image));
    CHECK(filled(&image, 16, GREEN));
    vela_image_finish(&image);
    CHECK(vela_icons_app(icons, "steam_app_2359161070", 16, &image));
    CHECK(filled(&image, 16, BLUE));
    vela_image_finish(&image);
    CHECK(vela_icons_app(icons, "steam_app_77", 16, &image));
    CHECK(filled(&image, 16, RED));
    vela_image_finish(&image);
    // No launcher. A client's theme name must never hit the cached app lookup.
    CHECK(vela_icons_app(icons, "steam_app_78", 16, &image));
    CHECK(filled(&image, 16, YELLOW));
    vela_image_finish(&image);
    CHECK(!vela_icons_named(icons, "steam_app_78", 16, &image));
    CHECK(vela_icons_named(icons, "steam_icon_78", 16, &image));
    CHECK(filled(&image, 16, YELLOW));
    vela_image_finish(&image);
    // A broken launcher icon leaves the app_id's own theme icon first.
    CHECK(vela_icons_app(icons, "steam_app_79", 16, &image));
    CHECK(filled(&image, 16, BLUE));
    vela_image_finish(&image);
    CHECK(!vela_icons_app(icons, "steam_app_2509", 16, &image));
    CHECK(!vela_icons_app(icons, "steam_app_2509001", 16, &image));
    CHECK(!vela_icons_app(icons, "steam_app_9912", 16, &image));
    CHECK(!vela_icons_app(icons, "steam_app_", 16, &image));
    vela_icons_destroy(icons);
}

// Steam writes steam_icon_<id>.png under ~/.local/share/icons/hicolor/ without
// creating a user index.theme: the directories from /usr/share/icons/hicolor's
// index.theme must still apply to the user base directory and prefer it.
static void test_steam_icon_without_user_index_theme(void)
{
    make_dir("system/icons");
    make_dir("system/icons/hicolor");
    make_dir("system/icons/hicolor/256x256");
    make_dir("system/icons/hicolor/256x256/apps");
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/system/icons/hicolor/index.theme", root) < (int)sizeof(path));
    write_text(path,
        "[Icon Theme]\nName=Hicolor\nDirectories=256x256/apps\n\n"
        "[256x256/apps]\nSize=256\nType=Fixed\n");
    CHECK(snprintf(path, sizeof(path), "%s/system/icons/hicolor/256x256/apps/steam_icon_424242.png", root)
        < (int)sizeof(path));
    write_png(path, 32, 32, RED);

    make_dir("steam-user-data");
    make_dir("steam-user-data/applications");
    make_dir("steam-user-data/icons");
    make_dir("steam-user-data/icons/hicolor");
    make_dir("steam-user-data/icons/hicolor/256x256");
    make_dir("steam-user-data/icons/hicolor/256x256/apps");
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data/icons/hicolor/256x256/apps/steam_icon_424242.png", root)
        < (int)sizeof(path));
    write_png(path, 32, 32, GREEN);
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data/icons/hicolor/256x256/apps/steam_icon_424243.png", root)
        < (int)sizeof(path));
    write_png(path, 32, 32, BLUE);
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data/applications/Steam No Index.desktop", root)
        < (int)sizeof(path));
    write_text(path,
        "[Desktop Entry]\nType=Application\nName=Steam No Index\n"
        "Icon=steam_icon_424242\nExec=steam steam://rungameid/424242\n");
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data/applications/Steam User Only.desktop", root)
        < (int)sizeof(path));
    write_text(path,
        "[Desktop Entry]\nType=Application\nName=Steam User Only\n"
        "Icon=steam_icon_424243\nExec=steam steam://rungameid/424243\n");

    char saved_data_home[PATH_MAX];
    CHECK(snprintf(saved_data_home, sizeof(saved_data_home), "%s/data", root) < (int)sizeof(saved_data_home));
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data", root) < (int)sizeof(path));
    CHECK(setenv("XDG_DATA_HOME", path, 1) == 0);

    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    // User icon overrides system icon even without a user index.theme.
    CHECK(vela_icons_app(icons, "steam_app_424242", 16, &image));
    CHECK(centered(&image, 16, GREEN));
    vela_image_finish(&image);
    // Icon present only in the user dir (no system copy) is also found.
    CHECK(vela_icons_app(icons, "steam_app_424243", 16, &image));
    CHECK(centered(&image, 16, BLUE));
    vela_image_finish(&image);
    vela_icons_destroy(icons);

    // A narrow user index.theme in ~/.icons/hicolor must not mask system-defined
    // size directories for ~/.local/share/icons/hicolor (which has no index.theme).
    make_dir(".icons/hicolor");
    CHECK(snprintf(path, sizeof(path), "%s/.icons/hicolor/index.theme", root) < (int)sizeof(path));
    write_text(path,
        "[Icon Theme]\nName=Hicolor\nDirectories=scalable/apps\n\n"
        "[scalable/apps]\nSize=48\nType=Scalable\n");
    icons = vela_icons_create();
    CHECK(vela_icons_app(icons, "steam_app_424242", 16, &image));
    CHECK(centered(&image, 16, GREEN));
    vela_image_finish(&image);
    CHECK(vela_icons_app(icons, "steam_app_424243", 16, &image));
    CHECK(centered(&image, 16, BLUE));
    vela_image_finish(&image);
    vela_icons_destroy(icons);
    CHECK(unlink(path) == 0);

    // Long Steam Exec= lines (>= 255 bytes) must still resolve the app id.
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data/applications/Steam Long Exec.desktop", root)
        < (int)sizeof(path));
    write_text(path,
        "[Desktop Entry]\nType=Application\nName=Steam Long Exec\n"
        "Icon=steam_icon_424243\n"
        "Exec=env MANGOHUD=1 PROTON_ENABLE_NVAPI=1 VKD3D_CONFIG=dxr11 "
        "DXVK_HUD=fps,frametimes,gpuload,memory,version,api "
        "LD_PRELOAD=/usr/lib/libgamemodeauto.so.0:/usr/lib/libmangohud.so "
        "SDL_VIDEODRIVER=wayland SDL_AUDIODRIVER=pipewire "
        "/usr/bin/steam steam://rungameid/424244\n");
    icons = vela_icons_create();
    CHECK(vela_icons_app(icons, "steam_app_424244", 16, &image));
    CHECK(centered(&image, 16, BLUE));
    vela_image_finish(&image);
    vela_icons_destroy(icons);

    // A system base dir with its own index.theme still contributes directories
    // not listed in a narrower user index.theme.
    CHECK(snprintf(path, sizeof(path), "%s/steam-user-data/icons/hicolor/index.theme", root) < (int)sizeof(path));
    write_text(path,
        "[Icon Theme]\nName=Hicolor\nDirectories=scalable/apps\n\n"
        "[scalable/apps]\nSize=48\nType=Scalable\n");
    icons = vela_icons_create();
    CHECK(vela_icons_app(icons, "steam_app_424242", 16, &image));
    CHECK(centered(&image, 16, RED));
    vela_image_finish(&image);
    vela_icons_destroy(icons);

    CHECK(setenv("XDG_DATA_HOME", saved_data_home, 1) == 0);
}

// A FIFO in the icon theme, where a real icon would be, is refused without
// waiting on it; an SVG that refers to it is drawn without opening it.
static void test_theme_icon_fifo(void)
{
    char path[PATH_MAX];
    CHECK(snprintf(path, sizeof(path), "%s/vela-icons-test.fifo.svg", apps_dir) < (int)sizeof(path));
    make_fifo(path);
    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(!vela_icons_app(icons, "vela-icons-test.fifo", 16, &image));
    CHECK(snprintf(path, sizeof(path), "%s/vela-icons-test.refers.svg", apps_dir) < (int)sizeof(path));
    write_text(path,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" "
        "width=\"16\" height=\"16\"><rect width=\"16\" height=\"16\" fill=\"#00ff00\"/>"
        "<image width=\"16\" height=\"16\" xlink:href=\"vela-icons-test.fifo.svg\"/></svg>\n");
    CHECK(vela_icons_app(icons, "vela-icons-test.refers", 16, &image));
    CHECK(filled(&image, 16, GREEN));
    vela_image_finish(&image);
    vela_icons_destroy(icons);
}

// Files over VELA_ICON_FILE_MAX bytes and PNGs over VELA_ICON_PNG_SIDE_MAX
// pixels a side are not drawn; just within the limits, they are.
static void test_limits(void)
{
    char path[PATH_MAX];
    // An SVG one byte over the limit, padded with a comment.
    static const char head[] = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\">"
                               "<rect width=\"16\" height=\"16\" fill=\"#ff0000\"/><!--";
    static const char tail[] = "--></svg>\n";
    size_t length = VELA_ICON_FILE_MAX + 1;
    char *svg = malloc(length + 1);
    CHECK(svg);
    memset(svg, ' ', length);
    memcpy(svg, head, sizeof(head) - 1);
    memcpy(svg + length - (sizeof(tail) - 1), tail, sizeof(tail) - 1);
    svg[length] = '\0';
    CHECK(snprintf(path, sizeof(path), "%s/vela-icons-test.huge.svg", apps_dir) < (int)sizeof(path));
    write_text(path, svg);
    // The same drawing at the limit exactly is drawn.
    memmove(svg + length - 1 - (sizeof(tail) - 1), tail, sizeof(tail));
    CHECK(strlen(svg) == VELA_ICON_FILE_MAX);
    CHECK(snprintf(path, sizeof(path), "%s/vela-icons-test.big.svg", apps_dir) < (int)sizeof(path));
    write_text(path, svg);
    free(svg);

    CHECK(snprintf(path, sizeof(path), "%s/outside/wide.png", root) < (int)sizeof(path));
    write_png(path, (int)VELA_ICON_PNG_SIDE_MAX + 1, 1, RED);
    write_desktop("vela-icons-test-wide", path);
    CHECK(snprintf(path, sizeof(path), "%s/outside/tall.png", root) < (int)sizeof(path));
    write_png(path, 1, (int)VELA_ICON_PNG_SIDE_MAX + 1, RED);
    write_desktop("vela-icons-test-tall", path);
    CHECK(snprintf(path, sizeof(path), "%s/outside/side.png", root) < (int)sizeof(path));
    write_png(path, (int)VELA_ICON_PNG_SIDE_MAX, (int)VELA_ICON_PNG_SIDE_MAX, YELLOW);
    write_desktop("vela-icons-test-side", path);

    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(!vela_icons_app(icons, "vela-icons-test.huge", 16, &image));
    CHECK(vela_icons_app(icons, "vela-icons-test.big", 16, &image));
    CHECK(filled(&image, 16, RED));
    vela_image_finish(&image);
    CHECK(!vela_icons_app(icons, "vela-icons-test-wide", 16, &image));
    CHECK(!vela_icons_app(icons, "vela-icons-test-tall", 16, &image));
    CHECK(vela_icons_app(icons, "vela-icons-test-side", 16, &image));
    CHECK(centered(&image, 16, YELLOW));
    vela_image_finish(&image);
    vela_icons_destroy(icons);
}
#endif

static int remove_entry(const char *path, const struct stat *info, int type, struct FTW *walk)
{
    (void)info;
    (void)walk;
    return type == FTW_DP ? rmdir(path) : unlink(path);
}

// index.theme is parsed once per vela_icons instance; subsequent misses do not
// reopen it from disk.
static void test_index_theme_cached_across_misses(void)
{
    struct vela_icons *icons = vela_icons_create();
    struct vela_image image;
    CHECK(!vela_icons_app(icons, "vela-icons-test.cache-prime", 16, &image));
    char index_path[PATH_MAX];
    char backup_path[PATH_MAX];
    CHECK(
        snprintf(index_path, sizeof(index_path), "%s/data/icons/hicolor/index.theme", root) < (int)sizeof(index_path));
    CHECK(snprintf(backup_path, sizeof(backup_path), "%s/data/icons/hicolor/index.theme.bak", root)
        < (int)sizeof(backup_path));
    // Replace index.theme with a FIFO after priming: if a later miss tries to
    // reopen index.theme, the FIFO would either fail or hang (caught by alarm).
    CHECK(rename(index_path, backup_path) == 0);
    CHECK(mkfifo(index_path, 0600) == 0);
    misses(icons, 16);
#if VELA_HAVE_RSVG
    write_icon("vela-icons-test.after-cache", BLUE);
    CHECK(vela_icons_app(icons, "vela-icons-test.after-cache", 16, &image));
    CHECK(filled(&image, 16, BLUE));
    vela_image_finish(&image);
#endif
    CHECK(unlink(index_path) == 0);
    CHECK(rename(backup_path, index_path) == 0);
    vela_icons_destroy(icons);
}

int main(void)
{
    // Every request below returns in milliseconds; one that waits on a FIFO
    // fails the test here instead of hanging CTest until its timeout.
    CHECK(signal(SIGALRM, on_alarm) != SIG_ERR);
    alarm(120); // room for Valgrind (VELA_TEST_TIMEOUT_SCALE)
    // A private directory under the test's own working directory (the build
    // tree), never in a publicly writable one. Every place icons.c reads is
    // inside it: the user's and the system's themes and .desktop files, and
    // kdeglobals.
    char cwd[PATH_MAX - 64];
    CHECK(getcwd(cwd, sizeof(cwd)));
    snprintf(root, sizeof(root), "%s/vela-icons-XXXXXX", cwd);
    CHECK(mkdtemp(root));
    char path[PATH_MAX];
    CHECK(setenv("HOME", root, 1) == 0);
    CHECK(snprintf(path, sizeof(path), "%s/data", root) < (int)sizeof(path));
    CHECK(setenv("XDG_DATA_HOME", path, 1) == 0);
    CHECK(snprintf(path, sizeof(path), "%s/system", root) < (int)sizeof(path));
    CHECK(setenv("XDG_DATA_DIRS", path, 1) == 0);
    CHECK(snprintf(path, sizeof(path), "%s/config", root) < (int)sizeof(path));
    CHECK(setenv("XDG_CONFIG_HOME", path, 1) == 0);
    // Never the machine's /etc/xdg/kdeglobals.
    CHECK(snprintf(path, sizeof(path), "%s/system-config", root) < (int)sizeof(path));
    CHECK(setenv("XDG_CONFIG_DIRS", path, 1) == 0);
    make_dir("config");
    make_dir("system");
    make_dir("data");
    make_dir("data/icons");
    make_dir("data/icons/hicolor");
    make_dir("data/icons/hicolor/scalable");
    make_dir("data/icons/hicolor/scalable/apps");
    CHECK(snprintf(apps_dir, sizeof(apps_dir), "%s/data/icons/hicolor/scalable/apps", root) < (int)sizeof(apps_dir));
    CHECK(snprintf(path, sizeof(path), "%s/data/icons/hicolor/index.theme", root) < (int)sizeof(path));
    write_text(path, "[Icon Theme]\nName=Hicolor\nDirectories=scalable/apps\n\n"
                     "[scalable/apps]\nSize=48\nType=Scalable\n");

    test_steam_exec();
    test_steam_icon_name();
    test_budget();
    test_miss_is_remembered();
    test_index_theme_cached_across_misses();
    test_long_app_id();
#if VELA_HAVE_RSVG
    test_theme_reload();
    test_held_icon_outlives_eviction();
    test_recently_used_survives();
#endif
    test_app_id_is_never_a_path();
    test_index_theme_fifo();
#if VELA_HAVE_RSVG
    test_desktop_absolute_icon();
    test_steam_game();
    test_steam_icon_without_user_index_theme();
    test_theme_icon_fifo();
    test_limits();
#endif

    CHECK(nftw(root, remove_entry, 8, FTW_DEPTH | FTW_PHYS) == 0);
#if VELA_HAVE_RSVG
    puts("icons passed");
#else
    puts("icons passed (without librsvg: the cases that need an icon found were skipped)");
#endif
    return 0;
}

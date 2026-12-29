// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-x11: a test X11 app (through Xwayland), so the X11 window tests do
// not depend on installed programs.
//
// Usage: vela-x11 [--menu X,Y] [--id-file PATH] [--backdrop-id-file PATH]
//                 [--wine-style HEX] [--wine-backdrop] [--checker]
//                 [--clicks PATH] [--ask-size] [--drop-target]
//                 [--drag-source] [--menu-owner] [--log-keys]
//                 [WIDTH HEIGHT]
//        vela-x11 --fullscreen XID on|off
//        vela-x11 --wait-fullscreen XID on|off (require a fresh _NET_WM_STATE write)
//        vela-x11 --activate XID
//        vela-x11 --iconify XID (WM_CHANGE_STATE IconicState, as Wine sends;
//                                fails unless a WM_STATE write answers it)
//        vela-x11 --request-iconify XID (send only, for a withdrawn window)
//        vela-x11 --map XID on|off (map or withdraw it from another client)
//        vela-x11 --initial-fullscreen XID (_NET_WM_STATE_FULLSCREEN in the
//                                           property, as a client sets it
//                                           while the window is withdrawn)
//        vela-x11 --wm-state XID (WM_STATE normal|iconic|withdrawn|none, then
//                                 "hidden" if _NET_WM_STATE has it)
//        vela-x11 --urgency XID on|off
//        vela-x11 --state XID below|skip-taskbar on|off
//        vela-x11 --override-redirect XID on|off
//        vela-x11 --decorations XID on|off (Motif window decorations)
//        vela-x11 --set-wine-style XID HEX
//        vela-x11 --delete-wine-style XID
//        vela-x11 --geometry XID (root-relative X11 x y width height)
//        vela-x11 --move XID X Y [WIDTH HEIGHT] (one ConfigureRequest)
//        vela-x11 --root-size (current X11 root width height)
//        vela-x11 [--start-fullscreen] [WIDTH HEIGHT]
//
// Opens an orange window with class "vela.x11" and title "vela-x11", which
// closes on WM_DELETE_WINDOW (Alt+F4). --menu also opens a green 120x80
// override-redirect menu at (X, Y) on the screen, like the drop-down menus
// of X11 apps. Like most apps, it draws only when the server asks (Expose).
// --wine-backdrop also opens Wine's black fullscreen backdrop (same class):
// override-redirect and as large as the screen; once it is shown the orange
// window asks for fullscreen and the backdrop becomes managed, asking for
// fullscreen, skip-taskbar/pager and below after mapping.
// --checker draws a black and white checkerboard of single pixels instead of
// orange (sharpness: drawn 1:1, it reaches the screen unchanged). --clicks
// writes a line "X Y ROOT_X ROOT_Y" to PATH for every button press and
// release: where in the window and in the root the pointer was. --ask-size
// asks the window manager for the size before mapping, as Wine does.
// --drop-target accepts anything dropped on the window (XDND, action copy) and
// writes "vela-x11: drop"; with --log-keys, the keys it gets too.
// --drag-source starts a drag on a left press and motion: it claims
// XdndSelection and shows an override-redirect icon under the pointer, as
// toolkits do. The target gets no messages. Writes "vela-x11: drag-start" and
// "vela-x11: drag-end". --menu-owner names the window the menu belongs to
// (WM_TRANSIENT_FOR), as toolkits do.

#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xcb/xcb.h>

static xcb_atom_t atom(xcb_connection_t* connection, const char* name)
{
    xcb_intern_atom_reply_t* reply
        = xcb_intern_atom_reply(connection, xcb_intern_atom(connection, 0, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t result = reply ? reply->atom : XCB_ATOM_NONE;
    free(reply);
    return result;
}

static xcb_window_t create(xcb_connection_t* connection, xcb_screen_t* screen, int x, int y, int width, int height,
    uint32_t color, int overrideRedirect)
{
    xcb_window_t window = xcb_generate_id(connection);
    const uint32_t values[] = { color, (uint32_t)overrideRedirect,
        XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE
            | XCB_EVENT_MASK_KEY_PRESS };
    xcb_create_window(connection, XCB_COPY_FROM_PARENT, window, screen->root, (int16_t)x, (int16_t)y,
        (uint16_t)width, (uint16_t)height, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
        XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, values);
    return window;
}

// A GC that fills with the 2x2 checkerboard tile.
static xcb_gcontext_t checker_gc(xcb_connection_t* connection, xcb_screen_t* screen, xcb_window_t window)
{
    xcb_pixmap_t tile = xcb_generate_id(connection);
    xcb_create_pixmap(connection, screen->root_depth, tile, window, 2, 2);
    xcb_gcontext_t pen = xcb_generate_id(connection);
    uint32_t color = 0x000000;
    xcb_create_gc(connection, pen, tile, XCB_GC_FOREGROUND, &color);
    const xcb_rectangle_t all = { 0, 0, 2, 2 };
    xcb_poly_fill_rectangle(connection, tile, pen, 1, &all);
    color = 0xffffff;
    xcb_change_gc(connection, pen, XCB_GC_FOREGROUND, &color);
    const xcb_point_t white[] = { { 0, 0 }, { 1, 1 } };
    xcb_poly_point(connection, XCB_COORD_MODE_ORIGIN, tile, pen, 2, white);
    xcb_free_gc(connection, pen);
    xcb_gcontext_t gc = xcb_generate_id(connection);
    const uint32_t values[] = { XCB_FILL_STYLE_TILED, tile };
    xcb_create_gc(connection, gc, window, XCB_GC_FILL_STYLE | XCB_GC_TILE, values);
    return gc;
}

static int write_xid_file(const char* path, xcb_window_t window)
{
    // O_EXCL prevents replacing an existing file or following a symlink.
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        perror("vela-x11: create XID file");
        return -1;
    }
    char xid[32];
    int len = snprintf(xid, sizeof(xid), "0x%x\n", window);
    int ok = len > 0 && write(fd, xid, (size_t)len) == len;
    if (!ok) {
        perror("vela-x11: write XID file");
    }
    close(fd);
    return ok ? 0 : -1;
}

static long long monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000LL + now.tv_nsec / 1000000;
}

// Like Wine, wait for the window manager to write WM_STATE or _NET_WM_STATE
// after this request, for at most `ms` milliseconds regardless of other events.
static int wait_for_wm_state(
    xcb_connection_t *connection, xcb_window_t window, xcb_atom_t wmState, xcb_void_cookie_t request, int ms)
{
    const long long deadline = monotonic_ms() + ms;
    struct pollfd fd = { xcb_get_file_descriptor(connection), POLLIN, 0 };
    for (;;) {
        xcb_generic_event_t *event;
        while ((event = xcb_poll_for_event(connection))) {
            const xcb_property_notify_event_t *property = (const xcb_property_notify_event_t *)event;
            int answered = (event->response_type & 0x7f) == XCB_PROPERTY_NOTIFY && property->window == window
                && property->atom == wmState && property->state == XCB_PROPERTY_NEW_VALUE
                && event->full_sequence >= request.sequence;
            free(event);
            if (answered) {
                return 1;
            }
            if (monotonic_ms() >= deadline) { // a steady stream of other events
                return 0;
            }
        }
        const long long left = deadline - monotonic_ms();
        if (xcb_connection_has_error(connection) || left <= 0 || poll(&fd, 1, (int)left) < 0) {
            return 0;
        }
    }
}

static void send_state(xcb_connection_t* connection, xcb_screen_t* screen, xcb_window_t window, const char* first,
    const char* second)
{
    xcb_client_message_event_t event = { 0 };
    event.response_type = XCB_CLIENT_MESSAGE;
    event.window = window;
    event.type = atom(connection, "_NET_WM_STATE");
    event.format = 32;
    event.data.data32[0] = 1; // add
    event.data.data32[1] = atom(connection, first);
    event.data.data32[2] = second ? atom(connection, second) : XCB_ATOM_NONE;
    event.data.data32[3] = 1; // application source
    xcb_send_event(connection, 0, screen->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
        (const char*)&event);
}

// Wine's order: the game goes fullscreen; the backdrop is unmapped, drops
// override-redirect, is mapped again, then asks for its states.
static void wine_backdrop_managed(xcb_connection_t* connection, xcb_screen_t* screen, xcb_window_t game,
    xcb_window_t backdrop)
{
    send_state(connection, screen, game, "_NET_WM_STATE_FULLSCREEN", NULL);
    xcb_unmap_window(connection, backdrop);
    const uint32_t managed = 0;
    xcb_change_window_attributes(connection, backdrop, XCB_CW_OVERRIDE_REDIRECT, &managed);
    xcb_map_window(connection, backdrop);
    send_state(connection, screen, backdrop, "_NET_WM_STATE_FULLSCREEN", NULL);
    send_state(connection, screen, backdrop, "_NET_WM_STATE_SKIP_TASKBAR", "_NET_WM_STATE_SKIP_PAGER");
    send_state(connection, screen, backdrop, "_NET_WM_STATE_BELOW", NULL);
    xcb_flush(connection);
}

struct xdnd {
    xcb_atom_t position, status, drop, finished, copy;
};

// Accepts XDND drops on the window. Set before the pointer reaches it.
static struct xdnd xdnd_accept(xcb_connection_t *connection, xcb_window_t window)
{
    const uint32_t version = 5;
    xcb_change_property(
        connection, XCB_PROP_MODE_REPLACE, window, atom(connection, "XdndAware"), XCB_ATOM_ATOM, 32, 1, &version);
    xcb_flush(connection);
    return (struct xdnd) {
        .position = atom(connection, "XdndPosition"),
        .status = atom(connection, "XdndStatus"),
        .drop = atom(connection, "XdndDrop"),
        .finished = atom(connection, "XdndFinished"),
        .copy = atom(connection, "XdndActionCopy"),
    };
}

static void xdnd_message(
    xcb_connection_t *connection, const struct xdnd *xdnd, const xcb_client_message_event_t *message)
{
    xcb_client_message_event_t reply = { 0 };
    reply.response_type = XCB_CLIENT_MESSAGE;
    reply.format = 32;
    reply.window = message->data.data32[0]; // the source
    reply.data.data32[0] = message->window;
    reply.data.data32[1] = 1; // accepted
    if (message->type == xdnd->position) {
        reply.type = xdnd->status;
        reply.data.data32[4] = xdnd->copy;
    } else if (message->type == xdnd->drop) {
        fprintf(stderr, "vela-x11: drop\n");
        reply.type = xdnd->finished;
        reply.data.data32[2] = xdnd->copy;
    } else {
        return;
    }
    xcb_send_event(connection, 0, reply.window, XCB_EVENT_MASK_NO_EVENT, (const char *)&reply);
    xcb_flush(connection);
}

int main(int argc, char** argv)
{
    int width = 300;
    int height = 200;
    int menu = 0;
    int menuOwner = 0;
    int menuX = 0;
    int menuY = 0;
    const char* idFile = NULL;
    const char* backdropIdFile = NULL;
    uint32_t wineStyle = 0;
    int hasWineStyle = 0;
    int startFullscreen = 0;
    int wineBackdrop = 0;
    int checker = 0;
    int askSize = 0;
    int overrideRedirectOnly = 0;
    int logKeys = 0;
    int titleLen = 0;
    int transientChildren = 0;
    const char* clicksFile = NULL;
    int dropTarget = 0;
    int dragSource = 0;
    int control =
        (argc == 4
            && (!strcmp(argv[1], "--fullscreen") || !strcmp(argv[1], "--wait-fullscreen")
                || !strcmp(argv[1], "--set-wine-style") || !strcmp(argv[1], "--override-redirect")
                || !strcmp(argv[1], "--urgency") || !strcmp(argv[1], "--map") || !strcmp(argv[1], "--decorations")))
        || ((argc == 5 || argc == 7) && !strcmp(argv[1], "--move"))
        || (argc == 5
            && (!strcmp(argv[1], "--state") || !strcmp(argv[1], "--drag-move") || !strcmp(argv[1], "--drag-resize")))
        || (argc == 3
            && (!strcmp(argv[1], "--delete-wine-style") || !strcmp(argv[1], "--geometry")
                || !strcmp(argv[1], "--activate") || !strcmp(argv[1], "--iconify") || !strcmp(argv[1], "--wm-state")
                || !strcmp(argv[1], "--request-iconify") || !strcmp(argv[1], "--initial-fullscreen")))
        || (argc == 2 && !strcmp(argv[1], "--root-size"));
    int arg = 1;
    if (!control) {
        while (arg < argc) {
            if (!strcmp(argv[arg], "--start-fullscreen")) {
                startFullscreen = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--wine-backdrop")) {
                wineBackdrop = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--checker")) {
                checker = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--ask-size")) {
                askSize = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--override-redirect-only")) {
                overrideRedirectOnly = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--drop-target")) {
                dropTarget = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--menu-owner")) {
                menuOwner = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--drag-source")) {
                dragSource = 1;
                ++arg;
                continue;
            }
            if (!strcmp(argv[arg], "--log-keys")) {
                logKeys = 1;
                ++arg;
                continue;
            }
            if (arg + 1 >= argc) {
                break;
            }
            if (!strcmp(argv[arg], "--menu")
                && sscanf(argv[arg + 1], "%d,%d", &menuX, &menuY) == 2) {
                menu = 1;
            } else if (!strcmp(argv[arg], "--title-len")) {
                titleLen = atoi(argv[arg + 1]);
            } else if (!strcmp(argv[arg], "--transient-children")) {
                transientChildren = atoi(argv[arg + 1]);
            } else if (!strcmp(argv[arg], "--id-file")) {
                idFile = argv[arg + 1];
            } else if (!strcmp(argv[arg], "--backdrop-id-file")) {
                backdropIdFile = argv[arg + 1];
            } else if (!strcmp(argv[arg], "--clicks")) {
                clicksFile = argv[arg + 1];
            } else if (!strcmp(argv[arg], "--wine-style")) {
                wineStyle = (uint32_t)strtoul(argv[arg + 1], NULL, 0);
                hasWineStyle = 1;
            } else {
                break;
            }
            arg += 2;
        }
        if (arg + 1 < argc) {
            width = atoi(argv[arg]);
            height = atoi(argv[arg + 1]);
        }
    }
    xcb_connection_t* connection = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(connection)) {
        fprintf(stderr, "vela-x11: no X display (DISPLAY)\n");
        return 1;
    }
    xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    if (control) {
        if (!strcmp(argv[1], "--root-size")) {
            xcb_get_geometry_reply_t* geometry =
                xcb_get_geometry_reply(connection, xcb_get_geometry(connection, screen->root), NULL);
            if (!geometry) {
                fprintf(stderr, "vela-x11: cannot query root geometry\n");
                xcb_disconnect(connection);
                return 1;
            }
            printf("%u %u\n", (unsigned)geometry->width, (unsigned)geometry->height);
            free(geometry);
            xcb_disconnect(connection);
            return 0;
        }
        xcb_window_t target = (xcb_window_t)strtoul(argv[2], NULL, 0);
        if (!strcmp(argv[1], "--geometry")) {
            xcb_get_geometry_reply_t* geometry =
                xcb_get_geometry_reply(connection, xcb_get_geometry(connection, target), NULL);
            xcb_translate_coordinates_reply_t* location = xcb_translate_coordinates_reply(connection,
                xcb_translate_coordinates(connection, target, screen->root, 0, 0), NULL);
            if (!geometry || !location) {
                fprintf(stderr, "vela-x11: cannot query X11 window geometry\n");
                free(geometry);
                free(location);
                xcb_disconnect(connection);
                return 1;
            }
            printf("%d %d %u %u\n", location->dst_x, location->dst_y,
                (unsigned)geometry->width, (unsigned)geometry->height);
            free(geometry);
            free(location);
            xcb_disconnect(connection);
            return 0;
        }
        if (!strcmp(argv[1], "--wm-state")) {
            xcb_get_property_reply_t *wmState = xcb_get_property_reply(connection,
                xcb_get_property(connection, 0, target, atom(connection, "WM_STATE"), XCB_GET_PROPERTY_TYPE_ANY, 0, 2),
                NULL);
            const char *name = "none";
            if (wmState && wmState->format == 32 && xcb_get_property_value_length(wmState) >= 4) {
                const uint32_t value = *(const uint32_t *)xcb_get_property_value(wmState);
                name = value == 0 ? "withdrawn" : value == 1 ? "normal" : value == 3 ? "iconic" : "other";
            }
            free(wmState);
            xcb_get_property_reply_t *netState = xcb_get_property_reply(connection,
                xcb_get_property(connection, 0, target, atom(connection, "_NET_WM_STATE"), XCB_ATOM_ATOM, 0, 32), NULL);
            int hidden = 0;
            if (netState && netState->format == 32) {
                const xcb_atom_t hiddenAtom = atom(connection, "_NET_WM_STATE_HIDDEN");
                const xcb_atom_t *atoms = xcb_get_property_value(netState);
                for (int i = 0; i < xcb_get_property_value_length(netState) / 4; ++i) {
                    hidden = hidden || atoms[i] == hiddenAtom;
                }
            }
            free(netState);
            printf(hidden ? "%s hidden\n" : "%s\n", name);
            xcb_disconnect(connection);
            return 0;
        }
        // Checked, and waited for: the server must have handled the request
        // before we disconnect (Xwayland can drop the last request of a client
        // that closes right after sending it), and a rejected one is a failure.
        xcb_void_cookie_t cookie;
        const char *answer = !strcmp(argv[1], "--iconify") ? "WM_STATE"
            : !strcmp(argv[1], "--wait-fullscreen")        ? "_NET_WM_STATE"
                                                           : NULL;
        if (answer) {
            const uint32_t watch = XCB_EVENT_MASK_PROPERTY_CHANGE;
            xcb_change_window_attributes(connection, target, XCB_CW_EVENT_MASK, &watch);
        }
        if (!strcmp(argv[1], "--set-wine-style")) {
            uint32_t style = (uint32_t)strtoul(argv[3], NULL, 0);
            cookie = xcb_change_property_checked(connection, XCB_PROP_MODE_REPLACE, target,
                atom(connection, "_WINE_HWND_STYLE"), XCB_ATOM_CARDINAL, 32, 1, &style);
        } else if (!strcmp(argv[1], "--delete-wine-style")) {
            cookie = xcb_delete_property_checked(connection, target, atom(connection, "_WINE_HWND_STYLE"));
        } else if (!strcmp(argv[1], "--decorations")) {
            if (strcmp(argv[3], "on") && strcmp(argv[3], "off")) {
                fprintf(stderr, "vela-x11: expected on or off\n");
                xcb_disconnect(connection);
                return 2;
            }
            const xcb_atom_t motif = atom(connection, "_MOTIF_WM_HINTS");
            // MWM_HINTS_DECORATIONS, with MWM_DECOR_ALL or no decorations.
            const uint32_t hints[5] = { 1u << 1, 0, !strcmp(argv[3], "on") };
            cookie = xcb_change_property_checked(connection, XCB_PROP_MODE_REPLACE, target, motif, motif, 32, 5, hints);
        } else if (!strcmp(argv[1], "--activate")) {
            xcb_client_message_event_t event = { 0 };
            event.response_type = XCB_CLIENT_MESSAGE;
            event.window = target;
            event.type = atom(connection, "_NET_ACTIVE_WINDOW");
            event.format = 32;
            event.data.data32[0] = 1; // application source
            cookie = xcb_send_event_checked(connection, 0, screen->root,
                XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                (const char*)&event);
        } else if (!strcmp(argv[1], "--drag-move") || !strcmp(argv[1], "--drag-resize")) {
            xcb_client_message_event_t event = { 0 };
            event.response_type = XCB_CLIENT_MESSAGE;
            event.window = target;
            event.type = atom(connection, "_NET_WM_MOVERESIZE");
            event.format = 32;
            event.data.data32[0] = (uint32_t)atoi(argv[3]);
            event.data.data32[1] = (uint32_t)atoi(argv[4]);
            event.data.data32[2] = !strcmp(argv[1], "--drag-move") ? 8 : 3; // move or resize right
            event.data.data32[3] = 1; // left button
            event.data.data32[4] = 1; // application source
            cookie = xcb_send_event_checked(connection, 0, screen->root,
                XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char *)&event);
        } else if (!strcmp(argv[1], "--iconify") || !strcmp(argv[1], "--request-iconify")) {
            // What XIconifyWindow sends (ICCCM 4.1.4).
            xcb_client_message_event_t event = { 0 };
            event.response_type = XCB_CLIENT_MESSAGE;
            event.window = target;
            event.type = atom(connection, "WM_CHANGE_STATE");
            event.format = 32;
            event.data.data32[0] = 3; // IconicState
            cookie = xcb_send_event_checked(connection, 0, screen->root,
                XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char *)&event);
        } else if (!strcmp(argv[1], "--initial-fullscreen")) {
            const xcb_atom_t fullscreen = atom(connection, "_NET_WM_STATE_FULLSCREEN");
            cookie = xcb_change_property_checked(connection, XCB_PROP_MODE_REPLACE, target,
                atom(connection, "_NET_WM_STATE"), XCB_ATOM_ATOM, 32, 1, &fullscreen);
        } else if (!strcmp(argv[1], "--map")) {
            if (strcmp(argv[3], "on") && strcmp(argv[3], "off")) {
                fprintf(stderr, "vela-x11: expected on or off\n");
                xcb_disconnect(connection);
                return 2;
            }
            cookie = !strcmp(argv[3], "on") ? xcb_map_window_checked(connection, target)
                                            : xcb_unmap_window_checked(connection, target);
        } else if (!strcmp(argv[1], "--urgency")) {
            if (strcmp(argv[3], "on") && strcmp(argv[3], "off")) {
                fprintf(stderr, "vela-x11: expected on or off\n");
                xcb_disconnect(connection);
                return 2;
            }
            // WM_HINTS is nine 32-bit fields. XUrgencyHint is bit 8 of flags:
            // only that bit changes, the window's other hints stay.
            uint32_t hints[9] = { 0 };
            xcb_get_property_reply_t *current = xcb_get_property_reply(connection,
                xcb_get_property(connection, 0, target, XCB_ATOM_WM_HINTS, XCB_GET_PROPERTY_TYPE_ANY, 0, 9), NULL);
            if (current && current->format == 32) {
                int length = xcb_get_property_value_length(current) / 4;
                memcpy(hints, xcb_get_property_value(current), (size_t)(length < 9 ? length : 9) * 4);
            }
            free(current);
            if (!strcmp(argv[3], "on")) {
                hints[0] |= 1u << 8;
            } else {
                hints[0] &= ~(1u << 8);
            }
            cookie = xcb_change_property_checked(
                connection, XCB_PROP_MODE_REPLACE, target, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 32, 9, hints);
        } else if (!strcmp(argv[1], "--move")) {
            uint16_t mask = XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y;
            uint32_t geometry[4] = { (uint32_t)atoi(argv[3]), (uint32_t)atoi(argv[4]) };
            if (argc == 7) {
                mask |= XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT;
                geometry[2] = (uint32_t)atoi(argv[5]);
                geometry[3] = (uint32_t)atoi(argv[6]);
            }
            cookie = xcb_configure_window_checked(connection, target, mask, geometry);
        } else if (!strcmp(argv[1], "--override-redirect")) {
            if (strcmp(argv[3], "on") && strcmp(argv[3], "off")) {
                fprintf(stderr, "vela-x11: expected on or off\n");
                xcb_disconnect(connection);
                return 2;
            }
            uint32_t redirect = !strcmp(argv[3], "on");
            cookie = xcb_change_window_attributes_checked(connection, target, XCB_CW_OVERRIDE_REDIRECT, &redirect);
        } else {
            const int setState = !strcmp(argv[1], "--state");
            const char* requested = setState ? argv[3] : "fullscreen";
            const char* desired = setState ? argv[4] : argv[3];
            if ((strcmp(requested, "fullscreen") && strcmp(requested, "below")
                    && strcmp(requested, "skip-taskbar"))
                || (strcmp(desired, "on") && strcmp(desired, "off"))) {
                fprintf(stderr, "vela-x11: invalid state (expected fullscreen, below or skip-taskbar; on/off)\n");
                xcb_disconnect(connection);
                return 2;
            }
            const char* name = !strcmp(requested, "below") ? "_NET_WM_STATE_BELOW"
                : !strcmp(requested, "skip-taskbar") ? "_NET_WM_STATE_SKIP_TASKBAR"
                : "_NET_WM_STATE_FULLSCREEN";
            xcb_client_message_event_t event = { 0 };
            event.response_type = XCB_CLIENT_MESSAGE;
            event.window = target;
            event.type = atom(connection, "_NET_WM_STATE");
            event.format = 32;
            event.data.data32[0] = !strcmp(desired, "on") ? 1 : 0;
            event.data.data32[1] = atom(connection, name);
            event.data.data32[3] = 1; // application source
            cookie = xcb_send_event_checked(connection, 0, screen->root,
                XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                (const char*)&event);
        }
        int failed = xcb_connection_has_error(connection);
        xcb_generic_error_t* error = xcb_request_check(connection, cookie);
        if (error) {
            fprintf(stderr, "vela-x11: %s failed (X11 error %d)\n", argv[1], error->error_code);
            free(error);
            failed = 1;
        }
        if (!failed && answer && !wait_for_wm_state(connection, target, atom(connection, answer), cookie, 2000)) {
            fprintf(stderr, "vela-x11: no %s answer to %s\n", answer, argv[1]);
            failed = 1;
        }
        if (!failed && !strcmp(argv[1], "--override-redirect")) {
            // ChangeWindowAttributes doesn't itself send an X11 notification
            // to the window manager. wlroots learns the new override-redirect
            // value from ConfigureNotify or MapNotify. Exercise a *mapped*
            // transition by issuing a real ConfigureWindow, without an X11
            // unmap/remap or a fabricated event. Restore the original size.
            xcb_get_geometry_reply_t* geometry =
                xcb_get_geometry_reply(connection, xcb_get_geometry(connection, target), NULL);
            if (!geometry || !geometry->width || geometry->width == UINT16_MAX) {
                fprintf(stderr, "vela-x11: cannot configure target after override-redirect change\n");
                failed = 1;
            } else {
                const uint32_t widths[] = { (uint32_t)geometry->width + 1, geometry->width };
                for (size_t i = 0; i < 2; ++i) {
                    xcb_void_cookie_t configure = xcb_configure_window_checked(
                        connection, target, XCB_CONFIG_WINDOW_WIDTH, &widths[i]);
                    xcb_generic_error_t* configure_error = xcb_request_check(connection, configure);
                    if (configure_error) {
                        fprintf(stderr, "vela-x11: override-redirect configure failed (X11 error %d)\n",
                            configure_error->error_code);
                        free(configure_error);
                        failed = 1;
                        break;
                    }
                }
            }
            free(geometry);
        }
        xcb_disconnect(connection);
        return failed;
    }
    xcb_window_t window = create(connection, screen, 0, 0, width, height, 0xff8000, overrideRedirectOnly);
    if (idFile && write_xid_file(idFile, window) != 0) {
        xcb_disconnect(connection);
        return 1;
    }
    FILE* clicks = NULL;
    if (clicksFile) {
        int fd = open(clicksFile, O_WRONLY | O_CREAT | O_EXCL, 0600);
        clicks = fd >= 0 ? fdopen(fd, "w") : NULL;
        if (!clicks) {
            perror("vela-x11: create clicks file");
            if (fd >= 0) {
                // Only the file made here: O_EXCL never opens another.
                close(fd);
                unlink(clicksFile);
            }
            xcb_disconnect(connection);
            return 1;
        }
    }
    if (hasWineStyle) {
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window,
            atom(connection, "_WINE_HWND_STYLE"), XCB_ATOM_CARDINAL, 32, 1, &wineStyle);
    }
    if (startFullscreen) {
        xcb_atom_t fullscreen = atom(connection, "_NET_WM_STATE_FULLSCREEN");
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window,
            atom(connection, "_NET_WM_STATE"), XCB_ATOM_ATOM, 32, 1, &fullscreen);
    }
    const char title[] = "vela-x11";
    const char wmClass[] = "vela-x11\0vela.x11"; // instance and class
    if (titleLen > 0) {
        char *bigTitle = malloc((size_t)titleLen);
        if (!bigTitle) {
            xcb_disconnect(connection);
            return 1;
        }
        memset(bigTitle, 'A', (size_t)titleLen);
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
            (uint32_t)titleLen, bigTitle);
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, atom(connection, "_NET_WM_NAME"),
            atom(connection, "UTF8_STRING"), 8, (uint32_t)titleLen, bigTitle);
        free(bigTitle);
    } else {
        xcb_change_property(
            connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, sizeof(title) - 1, title);
    }
    xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8,
        sizeof(wmClass), wmClass);
    xcb_atom_t protocols = atom(connection, "WM_PROTOCOLS");
    xcb_atom_t deleteWindow = atom(connection, "WM_DELETE_WINDOW");
    xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, protocols, XCB_ATOM_ATOM, 32, 1, &deleteWindow);
    if (askSize) {
        const uint32_t size[] = { (uint32_t)width, (uint32_t)height };
        xcb_configure_window(connection, window, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
    }
    xcb_map_window(connection, window);
    for (int i = 0; i < transientChildren; ++i) {
        xcb_window_t child = create(connection, screen, 20 + i * 20, 20 + i * 20, 160, 120, 0x00c000, 0);
        xcb_change_property(
            connection, XCB_PROP_MODE_REPLACE, child, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 32, 1, &window);
        xcb_change_property(
            connection, XCB_PROP_MODE_REPLACE, child, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8, sizeof(wmClass), wmClass);
        xcb_map_window(connection, child);
    }
    if (menu) {
        const xcb_window_t menuWindow = create(connection, screen, menuX, menuY, 120, 80, 0x00c000, 1);
        if (menuOwner) {
            xcb_change_property(connection, XCB_PROP_MODE_REPLACE, menuWindow, XCB_ATOM_WM_TRANSIENT_FOR,
                XCB_ATOM_WINDOW, 32, 1, &window);
        }
        xcb_map_window(connection, menuWindow);
    }
    xcb_window_t backdrop = XCB_NONE;
    if (wineBackdrop) {
        backdrop = create(connection, screen, 0, 0, screen->width_in_pixels, screen->height_in_pixels, 0x000000, 1);
        if (backdropIdFile && write_xid_file(backdropIdFile, backdrop) != 0) {
            xcb_disconnect(connection);
            return 1;
        }
        xcb_change_property(connection, XCB_PROP_MODE_REPLACE, backdrop, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8,
            sizeof(wmClass), wmClass);
        xcb_map_window(connection, backdrop);
    }
    xcb_flush(connection);

    xcb_window_t dragIcon = XCB_NONE; // while dragging
    if (dragSource) {
        const uint32_t events = XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE
            | XCB_EVENT_MASK_BUTTON_1_MOTION | XCB_EVENT_MASK_KEY_PRESS;
        xcb_change_window_attributes(connection, window, XCB_CW_EVENT_MASK, &events);
        xcb_flush(connection);
    }
    struct xdnd xdnd = { 0 };
    if (dropTarget) {
        xdnd = xdnd_accept(connection, window);
    }

    // One graphics context per color, made on first use.
    xcb_gcontext_t orange = XCB_NONE;
    xcb_gcontext_t green = XCB_NONE;
    xcb_generic_event_t* event;
    while ((event = xcb_wait_for_event(connection))) {
        int type = event->response_type & 0x7f;
        if (type == XCB_EXPOSE && backdrop != XCB_NONE
            && ((const xcb_expose_event_t*)event)->window == backdrop) {
            // Black is its background. Shown as an override-redirect window
            // once: give the compositor time to show it, then make it managed.
            if (wineBackdrop) {
                wineBackdrop = 0;
                usleep(200000);
                wine_backdrop_managed(connection, screen, window, backdrop);
            }
        } else if (type == XCB_EXPOSE) {
            const xcb_expose_event_t* expose = (const xcb_expose_event_t*)event;
            xcb_gcontext_t* gc = expose->window == window ? &orange : &green;
            if (*gc == XCB_NONE && checker && expose->window == window) {
                *gc = checker_gc(connection, screen, window);
            } else if (*gc == XCB_NONE) {
                uint32_t color = expose->window == window ? 0xff8000 : 0x00c000;
                *gc = xcb_generate_id(connection);
                xcb_create_gc(connection, *gc, expose->window, XCB_GC_FOREGROUND, &color);
            }
            const xcb_rectangle_t area = { (int16_t)expose->x, (int16_t)expose->y, expose->width, expose->height };
            xcb_poly_fill_rectangle(connection, expose->window, *gc, 1, &area);
            xcb_flush(connection);
            if (overrideRedirectOnly && logKeys) {
                fprintf(stderr, "vela-x11: mapped\n");
                fflush(stderr);
            }
        } else if (type == XCB_KEY_PRESS && logKeys) {
            const xcb_key_press_event_t *key = (const xcb_key_press_event_t *)event;
            fprintf(stderr, "vela-x11: key %u\n", key->detail);
            fflush(stderr);
        } else if (type == XCB_MOTION_NOTIFY && dragSource) {
            const xcb_motion_notify_event_t *motion = (const xcb_motion_notify_event_t *)event;
            const int16_t x = (int16_t)(motion->root_x - 16), y = (int16_t)(motion->root_y - 16);
            if (dragIcon == XCB_NONE) {
                xcb_set_selection_owner(connection, window, atom(connection, "XdndSelection"), motion->time);
                dragIcon = create(connection, screen, x, y, 32, 32, 0x00c000, 1);
                const xcb_atom_t dnd = atom(connection, "_NET_WM_WINDOW_TYPE_DND");
                xcb_change_property(connection, XCB_PROP_MODE_REPLACE, dragIcon,
                    atom(connection, "_NET_WM_WINDOW_TYPE"), XCB_ATOM_ATOM, 32, 1, &dnd);
                xcb_map_window(connection, dragIcon);
                fprintf(stderr, "vela-x11: drag-start\n");
            } else {
                const uint32_t position[] = { (uint32_t)x, (uint32_t)y };
                xcb_configure_window(connection, dragIcon, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, position);
            }
            xcb_flush(connection);
        } else if (type == XCB_BUTTON_RELEASE && dragIcon != XCB_NONE) {
            xcb_destroy_window(connection, dragIcon);
            dragIcon = XCB_NONE;
            xcb_flush(connection);
            fprintf(stderr, "vela-x11: drag-end\n");
        } else if ((type == XCB_BUTTON_PRESS || type == XCB_BUTTON_RELEASE) && clicks) {
            // A release has the same layout.
            const xcb_button_press_event_t* press = (const xcb_button_press_event_t*)event;
            fprintf(clicks, "%d %d %d %d\n", press->event_x, press->event_y, press->root_x, press->root_y);
            fflush(clicks);
        } else if (type == XCB_CLIENT_MESSAGE) {
            const xcb_client_message_event_t* message = (const xcb_client_message_event_t*)event;
            if (message->type == protocols && message->data.data32[0] == deleteWindow) {
                free(event);
                break;
            }
            if (dropTarget) {
                xdnd_message(connection, &xdnd, message);
            }
        }
        free(event);
    }
    if (clicks) {
        fclose(clicks);
    }
    xcb_disconnect(connection);
    return 0;
}

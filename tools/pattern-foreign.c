// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pattern-foreign.h"

#include "xdg-foreign-unstable-v1-client-protocol.h"
#include "xdg-foreign-unstable-v2-client-protocol.h"

#include <stdio.h>
#include <string.h>

// The test driver uses one independent connection for each end of the
// relationship. The FIFO lets it retire either object without losing a window.
static struct zxdg_exporter_v1 *exporter1;
static struct zxdg_exporter_v2 *exporter2;
static struct zxdg_importer_v2 *importer;
static struct zxdg_exported_v1 *export1;
static struct zxdg_exported_v2 *export2;
static struct zxdg_imported_v2 *imported;

void foreign_bind(struct wl_registry *registry, uint32_t name, const char *interface)
{
    if (!strcmp(interface, zxdg_exporter_v1_interface.name)) {
        exporter1 = wl_registry_bind(registry, name, &zxdg_exporter_v1_interface, 1);
    } else if (!strcmp(interface, zxdg_exporter_v2_interface.name)) {
        exporter2 = wl_registry_bind(registry, name, &zxdg_exporter_v2_interface, 1);
    } else if (!strcmp(interface, zxdg_importer_v2_interface.name)) {
        importer = wl_registry_bind(registry, name, &zxdg_importer_v2_interface, 1);
    } else if (!strcmp(interface, "xdg_wm_dialog_v1")) {
        fprintf(stderr, "advertised %s\n", interface);
    }
}

static void handle1(void *data, struct zxdg_exported_v1 *object, const char *handle)
{
    fprintf(stderr, "exported-v1 %s\n", handle);
}

static void handle2(void *data, struct zxdg_exported_v2 *object, const char *handle)
{
    fprintf(stderr, "exported-v2 %s\n", handle);
}

static void release_import(void)
{
    if (imported) {
        zxdg_imported_v2_destroy(imported);
        imported = NULL;
    }
}

static void retired(void *data, struct zxdg_imported_v2 *object)
{
    release_import();
    fprintf(stderr, "import retired\n");
}

bool foreign_parent(struct wl_surface *surface, const char *handle)
{
    if (!importer || imported) {
        return false;
    }
    static const struct zxdg_imported_v2_listener listener = { .destroyed = retired };
    imported = zxdg_importer_v2_import_toplevel(importer, handle);
    zxdg_imported_v2_add_listener(imported, &listener, NULL);
    zxdg_imported_v2_set_parent_of(imported, surface);
    return true;
}

bool foreign_command(struct wl_display *display, struct wl_surface *surface, const char *command)
{
    if (!strcmp(command, "export1") && exporter1 && !export1) {
        static const struct zxdg_exported_v1_listener listener = { .handle = handle1 };
        export1 = zxdg_exporter_v1_export(exporter1, surface);
        zxdg_exported_v1_add_listener(export1, &listener, NULL);
    } else if (!strcmp(command, "export2") && exporter2 && !export2) {
        static const struct zxdg_exported_v2_listener listener = { .handle = handle2 };
        export2 = zxdg_exporter_v2_export_toplevel(exporter2, surface);
        zxdg_exported_v2_add_listener(export2, &listener, NULL);
    } else if (!strcmp(command, "revoke")) {
        if (export1) {
            zxdg_exported_v1_destroy(export1);
            export1 = NULL;
        }
        if (export2) {
            zxdg_exported_v2_destroy(export2);
            export2 = NULL;
        }
    } else if (!strncmp(command, "import ", 7)) {
        if (!foreign_parent(surface, command + 7)) {
            return false;
        }
    } else if (!strcmp(command, "release")) {
        release_import();
    } else if (!strcmp(command, "unmap")) {
        wl_surface_attach(surface, NULL, 0, 0);
        wl_surface_commit(surface);
    } else if (!strcmp(command, "remap")) {
        // Start another configure cycle on the same xdg_toplevel.
        wl_surface_commit(surface);
    } else {
        return false;
    }
    if (wl_display_roundtrip(display) < 0) {
        return false;
    }
    fprintf(stderr, "done %.6s\n", command);
    return true;
}

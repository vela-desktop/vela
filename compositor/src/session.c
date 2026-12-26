// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "session.h"

#include "alloc/alloc.h"
#include "cursor_config.h"
#include "kde_config.h"
#include "process.h"
#include "supervisor.h"
#include "util.h"

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wlr/util/log.h>

void vela_session_set_environment(void)
{
    // TEMPORARY: the outer session selects Vela:GNOME or Vela:KDE for
    // Chromium/Electron compatibility. On direct sessions without the
    // wrapper, the previous KDE default is retained. Plasma Login copies
    // DesktopNames literally (with ';'), while apps expect ':'.
    const char *current = getenv("XDG_CURRENT_DESKTOP");
    size_t size = vela_size_add(current ? strlen(current) : 0, 16);
    char *desktops = VELA_NEW_N(char, size);
    vela_desktop_names(current, desktops, size);
    if (!desktops[0] || strcmp(desktops, "Vela") == 0) {
        snprintf(desktops, size, "Vela:KDE");
    }
    setenv("XDG_CURRENT_DESKTOP", desktops, 1);
    free(desktops);
    // The outer vela-session selects the temporary credential backend once.
    // Never turn the GNOME choice back into KDE on compositor restarts.
    const char *backend = getenv("VELA_SECRET_BACKEND");
    if (backend && strcmp(backend, "gnome") == 0) {
        unsetenv("KDE_SESSION_VERSION");
    } else {
        setenv("KDE_SESSION_VERSION", "6", 0);
    }
    setenv("XDG_SESSION_DESKTOP", "vela", 0);
    setenv("XDG_SESSION_TYPE", "wayland", 1); // from a console it's "tty"
    // KDE apps with a Global Theme's choices (~/.config/kdedefaults), as
    // inside Plasma, whose session puts them first in XDG_CONFIG_DIRS
    // (docs/system-appearance.md §2).
    char *config_dirs =
        vela_kde_session_config_dirs(getenv("XDG_CONFIG_HOME"), getenv("HOME"), getenv("XDG_CONFIG_DIRS"));
    if (config_dirs) {
        setenv("XDG_CONFIG_DIRS", config_dirs, 1);
        free(config_dirs);
    }
    // Qt and KDE apps with the theme chosen in KDE (style, colors, fonts,
    // icons), as inside Plasma.
    if (vela_kde_platform_theme_installed(getenv("QT_PLUGIN_PATH"))) {
        setenv("QT_QPA_PLATFORMTHEME", "kde", 0);
    }
    // KDE's application menu: without it, Dolphin and the others don't know
    // what to open files with.
    if (access("/etc/xdg/menus/plasma-applications.menu", F_OK) == 0) {
        setenv("XDG_MENU_PREFIX", "plasma-", 0);
    }
}

void vela_session_run_hook(const char *action, const struct vela_cursor_config *cursor)
{
    char hook[PATH_MAX];
    if (!vela_session_hook_path(hook, sizeof(hook))) {
        // Without it, what D-Bus and systemd start (the portals, a password
        // manager) has no WAYLAND_DISPLAY or DISPLAY. Said once, at start.
        if (strcmp(action, "start") == 0) {
            vela_log_missing_program("vela-session-env");
            wlr_log(WLR_ERROR, "Session: no systemd integration: D-Bus services won't see the display");
        }
        return;
    }
    // Built before fork(): the child only calls what is safe there.
    extern char **environ;
    char *owned[2] = { NULL, NULL };
    char **environment = cursor ? vela_cursor_environment(environ, cursor, owned) : environ;
    char *const arguments[] = { hook, (char *)action, NULL };
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGPIPE, SIG_DFL);
        execve(hook, arguments, environment);
        _exit(127);
    }
    if (cursor) {
        free(owned[0]);
        free(owned[1]);
        free(environment);
    }
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
        wlr_log(WLR_INFO, "Session: %s %s (%s)", hook, action,
            WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "done" : "failed");
    }
}

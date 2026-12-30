// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "error_screen.h"
#include "session.h"

#undef NDEBUG
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/util/log.h>

// Check the missing-hook diagnostic without loading wlroots and its GL
// dispatch libraries just to print a message in this CPU test.
static bool logged_error;

void _wlr_log(enum wlr_log_importance importance, const char *format, ...)
{
    if (importance == WLR_ERROR && format && *format) logged_error = true;
}

// Never run a real login hook. Exercise the fork/exec and exit status path.
static const char *hook;

bool __wrap_vela_session_hook_path(char *out, size_t size)
{
    if (!hook) {
        return false;
    }
    assert(strlen(hook) < size);
    memcpy(out, hook, strlen(hook) + 1);
    return true;
}

static void check_backend(const char *backend, const char *desktop, const char *inherited, const char *expected)
{
    assert(setenv("VELA_SECRET_BACKEND", backend, 1) == 0);
    assert(setenv("XDG_CURRENT_DESKTOP", desktop, 1) == 0);
    if (inherited) {
        assert(setenv("KDE_SESSION_VERSION", inherited, 1) == 0);
    } else {
        assert(unsetenv("KDE_SESSION_VERSION") == 0);
    }
    vela_session_set_environment();

    const char *current = getenv("XDG_CURRENT_DESKTOP");
    const char *version = getenv("KDE_SESSION_VERSION");
    assert(current && strcmp(current, desktop) == 0);
    if (expected) {
        assert(version && strcmp(version, expected) == 0);
    } else {
        assert(!version);
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "start") == 0) return VELA_EXIT_SECRETS_UNAVAILABLE;
    // Keep the test independent of the user's KDE and Qt configuration.
    unsetenv("HOME");
    unsetenv("XDG_CONFIG_HOME");
    unsetenv("QT_PLUGIN_PATH");

    // Secret Service logins must neither add a KDE marker nor retain a stale one.
    check_backend("oo7", "Vela:GNOME", NULL, NULL);
    check_backend("oo7", "Vela:GNOME", "6", NULL);
    check_backend("gnome", "Vela:GNOME", NULL, NULL);
    check_backend("gnome", "Vela:GNOME", "6", NULL);
    check_backend("kwallet", "Vela:KDE", NULL, "6");
    check_backend("kwallet", "Vela:KDE", "6", "6");
    assert(setenv("VELA_LOGIN_ID", "test", 1) == 0);
    for (int failure = 0; failure < 3; ++failure) {
        hook = failure == 0 ? NULL : failure == 1 ? "/bin/false" : "/nonexistent/vela-session-env";
        assert(setenv("VELA_SECRET_BACKEND", "gnome", 1) == 0);
        assert(vela_session_start(true, true, NULL));
        if (!hook) assert(logged_error);
        assert(vela_session_start(false, true, NULL));
        assert(setenv("VELA_SECRET_BACKEND", "oo7", 1) == 0);
        assert(!vela_session_start(true, true, NULL));
        assert(!vela_session_start(false, true, NULL));
        assert(vela_session_start(false, false, NULL));
        vela_session_stop();
    }
    hook = "/bin/true";
    assert(vela_session_start(true, true, NULL));
    assert(!vela_session_start(false, true, NULL));
    // Under Valgrind, execve("/proc/self/exe") launches the tool itself.
    // Resolve the test program before forking so its "start" branch runs.
    char self[PATH_MAX];
    const ssize_t length = readlink("/proc/self/exe", self, sizeof(self));
    assert(length > 0 && (size_t)length < sizeof(self));
    self[length] = '\0';
    hook = self;
    assert(setenv("VELA_SECRET_BACKEND", "gnome", 1) == 0);
    assert(!vela_session_start(true, true, NULL));
    return 0;
}

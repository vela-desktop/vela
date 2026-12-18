// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// vela_login_check against a fake logind: no sd-login, no real sessions.

#include "login_watch.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// One login: its id, and the type and state sd-login reports, or a
// negative errno for either (0 when the field holds a string).
struct fake_login {
    const char *id;
    const char *type;
    int type_error;
    const char *state;
    int state_error;
};

struct fake_logind {
    const struct fake_login *logins;
    int count;
    int list_error;
};

static char *copy(const char *text)
{
    size_t size = strlen(text) + 1;
    char *result = malloc(size);
    if (result == NULL) {
        abort();
    }
    memcpy(result, text, size);
    return result;
}

static const struct fake_login *find(const struct fake_logind *logind, const char *id)
{
    for (int i = 0; i < logind->count; i++) {
        if (strcmp(logind->logins[i].id, id) == 0) {
            return &logind->logins[i];
        }
    }
    return NULL;
}

static int fake_sessions(void *data, char ***ids)
{
    const struct fake_logind *logind = data;
    if (logind->list_error < 0) {
        return logind->list_error;
    }
    char **list = calloc((size_t)logind->count + 1, sizeof(*list));
    if (list == NULL) {
        abort();
    }
    for (int i = 0; i < logind->count; i++) {
        list[i] = copy(logind->logins[i].id);
    }
    *ids = list;
    return logind->count;
}

static int fake_field(const struct fake_login *login, const char *value, int error, char **out)
{
    if (login == NULL) {
        return -ENXIO;
    }
    if (error < 0) {
        return error;
    }
    // As sd-login reports a field the login does not have.
    if (value == NULL) {
        return -ENODATA;
    }
    *out = copy(value);
    return 0;
}

static int fake_type(void *data, const char *id, char **type)
{
    const struct fake_login *login = find(data, id);
    return fake_field(login, login ? login->type : NULL, login ? login->type_error : 0, type);
}

static int fake_state(void *data, const char *id, char **state)
{
    const struct fake_login *login = find(data, id);
    return fake_field(login, login ? login->state : NULL, login ? login->state_error : 0, state);
}

static int failures;

static void expect(
    const char *name, const struct fake_login *logins, int count, int list_error, enum vela_login_verdict expected)
{
    struct fake_logind logind = { logins, count, list_error };
    const struct vela_login_source source = { fake_sessions, fake_type, fake_state, &logind };
    enum vela_login_verdict verdict = vela_login_check(&source, "c2");
    if (verdict != expected) {
        fprintf(stderr, "%s: got %d, expected %d\n", name, (int)verdict, (int)expected);
        failures++;
    }
}

#define LOGINS(...) ((const struct fake_login[]) { __VA_ARGS__ })
#define COUNT(...) ((int)(sizeof(LOGINS(__VA_ARGS__)) / sizeof(struct fake_login)))
#define CASE(name, expected, ...) expect(name, LOGINS(__VA_ARGS__), COUNT(__VA_ARGS__), 0, expected)

int main(void)
{
    const struct fake_login vela = { "c2", "wayland", 0, "active", 0 };

    CASE("alone", VELA_LOGIN_ALONE, vela);
    CASE("GNOME on Wayland", VELA_LOGIN_OTHER, vela, { "c3", "wayland", 0, "online", 0 });
    CASE("Plasma on X11", VELA_LOGIN_OTHER, vela, { "c3", "x11", 0, "active", 0 });
    CASE("Mir", VELA_LOGIN_OTHER, vela, { "c3", "mir", 0, "online", 0 });
    // A text console, a desktop logging out, or a login that ended meanwhile.
    CASE("tty", VELA_LOGIN_ALONE, vela, { "c3", "tty", 0, "active", 0 });
    CASE("unspecified", VELA_LOGIN_ALONE, vela, { "c3", "unspecified", 0, "active", 0 });
    CASE("closing", VELA_LOGIN_ALONE, vela, { "c3", "wayland", 0, "closing", 0 });
    CASE("ended type", VELA_LOGIN_ALONE, vela, { "c3", NULL, -ENXIO, NULL, 0 });
    CASE("ended state", VELA_LOGIN_ALONE, vela, { "c3", "x11", 0, NULL, -ENXIO });
    // A login that cannot be read counts as another desktop.
    CASE("no type", VELA_LOGIN_OTHER, vela, { "c3", NULL, -ENODATA, NULL, 0 });
    CASE("unreadable state", VELA_LOGIN_OTHER, vela, { "c3", "wayland", 0, NULL, -EIO });
    expect("unreadable list", LOGINS(vela), 1, -EIO, VELA_LOGIN_OTHER);
    // Every login is checked, not only the first other one.
    CASE("second other", VELA_LOGIN_OTHER, vela, { "c3", "tty", 0, "active", 0 }, { "c4", "wayland", 0, "opening", 0 });
    // Vela's own login ending ends the watch.
    CASE("own closing", VELA_LOGIN_ENDED, { "c2", "wayland", 0, "closing", 0 }, { "c3", "wayland", 0, "active", 0 });
    CASE("own gone", VELA_LOGIN_ENDED, { "c3", "wayland", 0, "active", 0 });
    CASE("own unreadable", VELA_LOGIN_OTHER, { "c2", "wayland", 0, NULL, -EIO });

    if (failures == 0) {
        puts("login-watch: ok");
    }
    return failures == 0 ? 0 : 1;
}

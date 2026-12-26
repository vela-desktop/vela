// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_LOGIN_WATCH_H
#define VELA_LOGIN_WATCH_H

// Whether the user has another graphical login besides Vela's, as the
// credential compatibility shim needs to know (session/credential-compat).
// The same rules as vela_credential_other_graphical in ensure-backend: a
// Wayland, X11 or Mir login that is not closing counts, and so does one
// whose type cannot be read. A login that disappeared meanwhile does not.

enum vela_login_verdict {
    VELA_LOGIN_ALONE, // No other graphical login.
    VELA_LOGIN_OTHER, // Another graphical login, or the answer is unknown.
    VELA_LOGIN_ENDED, // Vela's own login is closing or gone.
};

// logind as seen by sd-login; replaced by a fake in the tests. Each call
// returns 0 or more on success, or a negative errno. Strings and the
// session list are allocated by the callee and freed with free().
struct vela_login_source {
    int (*sessions)(void *data, char ***ids);
    int (*type)(void *data, const char *id, char **type);
    int (*state)(void *data, const char *id, char **state);
    void *data;
};

enum vela_login_verdict vela_login_check(const struct vela_login_source *source, const char *own);

#endif

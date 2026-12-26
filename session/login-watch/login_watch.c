// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "login_watch.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static bool is_graphical(const char *type)
{
    return strcmp(type, "wayland") == 0 || strcmp(type, "x11") == 0 || strcmp(type, "mir") == 0;
}

// Whether one login of the user, other than Vela's, is a graphical one.
// -ENXIO: it ended between the listing and this query.
static enum vela_login_verdict check_other(const struct vela_login_source *source, const char *id)
{
    char *type = NULL;
    int r = source->type(source->data, id, &type);
    if (r == -ENXIO) {
        return VELA_LOGIN_ALONE;
    }
    if (r < 0 || type == NULL) {
        return VELA_LOGIN_OTHER;
    }
    bool graphical = is_graphical(type);
    free(type);
    if (!graphical) {
        return VELA_LOGIN_ALONE;
    }
    char *state = NULL;
    r = source->state(source->data, id, &state);
    if (r == -ENXIO) {
        return VELA_LOGIN_ALONE;
    }
    if (r < 0 || state == NULL) {
        return VELA_LOGIN_OTHER;
    }
    bool closing = strcmp(state, "closing") == 0;
    free(state);
    return closing ? VELA_LOGIN_ALONE : VELA_LOGIN_OTHER;
}

enum vela_login_verdict vela_login_check(const struct vela_login_source *source, const char *own)
{
    char *own_state = NULL;
    int r = source->state(source->data, own, &own_state);
    if (r == -ENXIO) {
        return VELA_LOGIN_ENDED;
    }
    if (r < 0 || own_state == NULL) {
        return VELA_LOGIN_OTHER;
    }
    bool closing = strcmp(own_state, "closing") == 0;
    free(own_state);
    if (closing) {
        return VELA_LOGIN_ENDED;
    }
    char **ids = NULL;
    r = source->sessions(source->data, &ids);
    if (r < 0) {
        return VELA_LOGIN_OTHER;
    }
    enum vela_login_verdict verdict = VELA_LOGIN_ALONE;
    for (int i = 0; ids != NULL && ids[i] != NULL; i++) {
        if (verdict == VELA_LOGIN_ALONE && strcmp(ids[i], own) != 0) {
            verdict = check_other(source, ids[i]);
        }
        free(ids[i]);
    }
    free(ids);
    return verdict;
}

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_RECOVERY_LANGUAGE_H
#define VELA_RECOVERY_LANGUAGE_H

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static inline bool vela_recovery_italian(const char *configured, const char *codes)
{
    // Like common/src/language.h, accept only an exact catalog suffix.
    // A valid choice without panel labels uses English.
    configured += strspn(configured, " \t");
    size_t length = strlen(configured);
    while (length && (configured[length - 1] == ' ' || configured[length - 1] == '\t')) {
        --length;
    }
    for (const char *code = codes; *code;) {
        size_t n = strcspn(code, ",");
        if (n == length && memcmp(code, configured, n) == 0) {
            return n == 2 && memcmp(code, "it", 2) == 0;
        }
        code += n;
        code += *code ? 1 : 0;
    }

    const char *keys[] = { "LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG" };
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i) {
        const char *language = getenv(keys[i]);
        if (language && *language) {
            return strncmp(language, "it", 2) == 0 && strchr("_-.@:", language[2]);
        }
    }
    return false;
}

#endif

// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_WINE_RECOVERY_H
#define VELA_WINE_RECOVERY_H

#include <stdbool.h>
#include <stdint.h>

#define VELA_WINE_EXIT_MS 250

// Issue reads when the event arrives. Zero rejects the event. Otherwise
// coalesce changes before the first poll, unless the exit is nearly over.
static inline int vela_wine_first_poll_ms(int64_t remaining_ns)
{
    if (remaining_ns <= 0) {
        return 0;
    }
    const int coalesce_ms = 12;
    return remaining_ns <= coalesce_ms * 1000000LL ? 1 : coalesce_ms;
}

// Only an outstanding pair of reads can finish after the event deadline.
static inline bool vela_wine_can_poll(bool pending, int64_t remaining_ns)
{
    const int grace_ms = 20;
    return pending && remaining_ns > -grace_ms * 1000000LL;
}

#endif

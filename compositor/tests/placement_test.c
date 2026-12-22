// SPDX-License-Identifier: GPL-3.0-or-later
#include "placement.h"

#include <stdio.h>
#include <stdlib.h>

static void check(struct vela_place_rect area, const struct vela_place_obstacle *o, size_t n, int w, int h, int gap,
    bool ltr, int margin, int x, int y)
{
    struct vela_place_rect result;
    if (!vela_smart_place(area, o, n, w, h, gap, ltr, margin, &result) || result.x != x || result.y != y
        || result.width != w || result.height != h) {
        fputs("Unexpected placement\n", stderr);
        exit(1);
    }
}

int main(void)
{
    struct vela_place_rect area = { 0, 0, 100, 100 };
    check(area, NULL, 0, 20, 20, 16, true, 16, 16, 16);
    check(area, NULL, 0, 20, 20, 16, false, 16, 64, 16);
    const struct vela_place_obstacle first[] = { { { 16, 16, 20, 20 }, 110 } };
    check(area, first, 1, 20, 20, 16, true, 16, 52, 16);

    // When the desired gaps cannot fit, keep the non-overlapping placement
    // rather than let gap refinement penetrate either obstacle.
    const struct vela_place_obstacle narrow[] = {
        { { 0, 0, 40, 100 }, 110 },
        { { 70, 0, 30, 100 }, 110 },
    };
    check(area, narrow, 2, 20, 100, 16, true, 0, 40, 0);
    check(area, narrow, 2, 20, 100, 16, false, 0, 50, 0);

    // When overlap is unavoidable, do not trade a larger weighted overlap
    // for a smaller gap deficit.
    const struct vela_place_obstacle tight[] = {
        { { 0, 0, 40, 100 }, 120 },
        { { 60, 0, 40, 100 }, 110 },
    };
    check(area, tight, 2, 30, 100, 16, true, 0, 40, 0);

    // In a fully occupied area, the less recent window takes the overlap.
    struct vela_place_obstacle halves[] = {
        { { 0, 0, 50, 100 }, 120 },
        { { 50, 0, 50, 100 }, 110 },
    };
    check(area, halves, 2, 40, 40, 0, true, 0, 50, 0);
    halves[0].weight = 110;
    halves[1].weight = 120;
    check(area, halves, 2, 40, 40, 0, true, 0, 0, 0);

    // A completely hidden, high-MRU view must not contribute cost.
    const struct vela_place_obstacle covered[] = {
        { { 0, 0, 50, 100 }, 110 },
        { { 0, 0, 50, 100 }, 500 },
        { { 50, 0, 50, 100 }, 120 },
    };
    check(area, covered, 3, 40, 40, 0, true, 0, 0, 0);
    check((struct vela_place_rect) { -1400, -20, 1000, 800 }, NULL, 0, 980, 790, 16, true, 16, -1390, -15);

    // Vela passes an already inset area, so it must not double the margin.
    const struct vela_place_obstacle column[] = { { { 16, 16, 300, 1008 }, 100 } };
    check((struct vela_place_rect) { 16, 16, 1888, 1008 }, column, 1, 300, 200, 16, true, 0, 332, 16);
    struct vela_place_rect result;
    if (vela_smart_place(area, NULL, 0, 101, 100, 16, true, 16, &result)) {
        return 1;
    }
    // Floating policy clamps each oversized dimension before scoring.
    // The full 16px gap remains even for a frame just one pixel too wide.
    struct vela_place_rect offset = { -100, 50, 1000, 800 };
    if (!vela_place_floating(offset, NULL, 0, 969, 200, 16, 50, VELA_PLACE_AUTO, &result) || result.x != -84
        || result.y != 66 || result.width != 968 || result.height != 200) {
        return 1;
    }
    const struct vela_place_obstacle top[] = { { { -84, 66, 968, 200 }, 110 } };
    if (!vela_place_floating(offset, top, 1, 1200, 200, 16, 50, VELA_PLACE_AUTO, &result) || result.x != -84
        || result.y != 282 || result.width != 968 || result.height != 200) {
        return 1;
    }
    // A too-tall window is explicitly top-left, independent of obstacles.
    if (!vela_place_floating(offset, top, 1, 200, 900, 16, 50, VELA_PLACE_AUTO, &result) || result.x != -84
        || result.y != 66 || result.width != 200 || result.height != 768) {
        return 1;
    }
    if (!vela_place_floating(offset, top, 1, 1200, 900, 16, 50, VELA_PLACE_AUTO, &result) || result.x != -84
        || result.y != 66 || result.width != 968 || result.height != 768) {
        return 1;
    }
    if (!vela_place_floating(offset, top, 1, 200, 100, 16, 50, VELA_PLACE_CENTER, &result) || result.x != 300
        || result.y != 400 || result.width != 200 || result.height != 100) {
        return 1;
    }
    if (!vela_place_floating(
            (struct vela_place_rect) { 0, 0, 20, 10 }, NULL, 0, 500, 300, 16, 50, VELA_PLACE_AUTO, &result)
        || result.x != 9 || result.y != 4 || result.width != 2 || result.height != 2) {
        return 1;
    }
    // A window covering more than half of the inset work area centers only
    // automatically. Manual smart placement must choose a scored position.
    if (!vela_place_floating(offset, NULL, 0, 800, 600, 16, 50, VELA_PLACE_AUTO, &result) || result.x != 0
        || result.y != 150) {
        return 1;
    }
    if (!vela_place_floating(offset, NULL, 0, 800, 600, 16, 50, VELA_PLACE_SMART, &result) || result.x != -84
        || result.y != 66 || result.width != 800 || result.height != 600) {
        return 1;
    }
    const struct vela_place_obstacle left[] = { { { -84, 66, 100, 768 }, 110 } };
    if (!vela_place_floating(offset, left, 1, 800, 600, 16, 50, VELA_PLACE_SMART, &result) || result.x != 32
        || result.y != 66) {
        return 1;
    }
    if (!vela_place_floating(offset, NULL, 0, 800, 600, 16, 50, VELA_PLACE_CENTER, &result) || result.x != 0
        || result.y != 150) {
        return 1;
    }
    // Configurable threshold endpoints: 0 centers all automatic arrivals
    // on an empty workspace; 100 only centers a full-area frame.
    if (!vela_place_floating(offset, NULL, 0, 200, 100, 8, 0, VELA_PLACE_AUTO, &result) || result.x != 300
        || result.y != 400) {
        return 1;
    }
    if (!vela_place_floating(offset, NULL, 0, 800, 600, 8, 100, VELA_PLACE_AUTO, &result) || result.x != -92
        || result.y != 58) {
        return 1;
    }
    // A crowded workspace must not monopolize the compositor; centering
    // remains inside the requested margin when the exact search is bounded.
    struct vela_place_obstacle crowded[65];
    for (size_t i = 0; i < 65; ++i) {
        crowded[i] = (struct vela_place_obstacle) { { (int64_t)i * 10, 80, 100, 100 }, 110 };
    }
    if (vela_smart_place(offset, crowded, 65, 200, 100, 16, true, 16, &result)
        || !vela_place_floating(offset, crowded, 65, 200, 100, 16, 50, VELA_PLACE_SMART, &result) || result.x != 300
        || result.y != 400) {
        return 1;
    }
    // Many distinct candidate coordinates can also exhaust the score
    // budget even with fewer than 65 windows.
    for (size_t i = 0; i < 64; ++i) {
        crowded[i] = (struct vela_place_obstacle) { { (int64_t)i * 11, 80 + (int64_t)i * 11, 7, 7 }, 110 };
    }
    if (vela_smart_place(offset, crowded, 64, 34, 36, 32, true, 0, &result)
        || !vela_place_floating(offset, crowded, 64, 34, 36, 32, 50, VELA_PLACE_AUTO, &result) || result.x != 383
        || result.y != 432) {
        return 1;
    }
    if (vela_smart_place(area, NULL, 0, 20, 20, 33, true, 16, &result)
        || vela_place_floating(area, NULL, 0, 20, 20, 16, -1, VELA_PLACE_AUTO, &result)) {
        return 1;
    }
    puts("placement fixtures passed");
    return 0;
}

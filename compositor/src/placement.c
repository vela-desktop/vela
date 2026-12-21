// SPDX-License-Identifier: GPL-3.0-or-later
// Window Tricks floating placement: weighted visible union,
// followed by local gap refinement. No compositor or toolkit dependencies.

#include "placement.h"
#include "alloc/alloc.h"

#include <math.h>
#include <stdlib.h>

typedef struct vela_place_rect rect;

// Placement runs on the compositor event loop. Bound the exact search on
// unusually crowded workspaces rather than delaying input indefinitely.
enum {
    MAX_OBSTACLES = 64,
    MAX_CELLS = 8192,
    SCORE_BUDGET = 4 * 1024 * 1024,
    MAX_GAP = 32,
};

struct cell {
    rect box;
    double weight;
    unsigned edges;
};

struct interval {
    int64_t lo, hi;
};

static int64_t min(int64_t a, int64_t b)
{
    return a < b ? a : b;
}
static int64_t max(int64_t a, int64_t b)
{
    return a > b ? a : b;
}
static int64_t clamp(int64_t n, int64_t lo, int64_t hi)
{
    return min(hi, max(lo, n));
}
static int64_t right(rect r)
{
    return r.x + r.width;
}
static int64_t bottom(rect r)
{
    return r.y + r.height;
}
static bool valid(rect r)
{
    return r.width > 0 && r.height > 0;
}

// The compositor supplies wlr_box coordinates. Intermediate geometry uses
// int64_t so edges and differences of signed logical coordinates are safe.
static bool valid_input(rect r)
{
    return valid(r) && r.x >= INT32_MIN && r.x <= INT32_MAX && r.y >= INT32_MIN && r.y <= INT32_MAX
        && r.width <= INT32_MAX && r.height <= INT32_MAX;
}

static rect intersect(rect a, rect b)
{
    int64_t x = max(a.x, b.x), y = max(a.y, b.y);
    return (rect) { x, y, min(right(a), right(b)) - x, min(bottom(a), bottom(b)) - y };
}

static int cmp_int(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_interval(const void *a, const void *b)
{
    const struct interval *x = a, *y = b;
    return (x->lo > y->lo) - (x->lo < y->lo);
}

static size_t unique(int64_t *a, size_t n)
{
    qsort(a, n, sizeof(*a), cmp_int);
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!k || a[i] != a[k - 1]) {
            a[k++] = a[i];
        }
    }
    return k;
}

// Subtract all already covered regions in horizontal bands, coalescing
// adjacent bands only when the entire list of horizontal intervals matches.
// This preserves the real-edge flags used by the original gap refinement.
static struct cell *visible_cells(
    rect area, const struct vela_place_obstacle *obstacles, size_t count, size_t *cell_count, bool *limit_hit)
{
    struct cell *cells = NULL;
    size_t capacity = 0;
    *cell_count = 0;
    if (!count) {
        return NULL;
    }
    rect *covered = VELA_NEW_N(rect, count);
    rect *hits = VELA_NEW_N(rect, count);
    int64_t *ys = VELA_NEW_N(int64_t, vela_size_add(vela_size_mul(count, 2), 2));
    struct interval *intervals = VELA_NEW_N(struct interval, count);
    struct interval *free_spans = VELA_NEW_N(struct interval, vela_size_add(count, 1));
    struct interval *previous = VELA_NEW_N(struct interval, vela_size_add(count, 1));
    size_t covered_count = 0;
    for (size_t i = 0; i < count; ++i) {
        rect original = obstacles[i].rect;
        if (!valid_input(original)) {
            continue;
        }
        rect r = intersect(area, original);
        if (!valid(r)) {
            continue;
        }
        size_t owner_start = *cell_count;
        size_t ny = 0, nh = 0;
        ys[ny++] = r.y;
        ys[ny++] = bottom(r);
        for (size_t j = 0; j < covered_count; ++j) {
            rect hit = intersect(r, covered[j]);
            if (valid(hit)) {
                hits[nh++] = hit;
                ys[ny++] = hit.y;
                ys[ny++] = bottom(hit);
            }
        }
        ny = unique(ys, ny);
        size_t prev_count = 0, last = *cell_count;
        for (size_t j = 0; j + 1 < ny; ++j) {
            int64_t y = ys[j], end = ys[j + 1];
            size_t ni = 0, nf = 0;
            for (size_t k = 0; k < nh; ++k) {
                if (hits[k].y < end && bottom(hits[k]) > y) {
                    intervals[ni++] = (struct interval) { hits[k].x, right(hits[k]) };
                }
            }
            qsort(intervals, ni, sizeof(*intervals), cmp_interval);
            int64_t x = r.x;
            for (size_t k = 0; k < ni; ++k) {
                if (intervals[k].lo > x) {
                    free_spans[nf++] = (struct interval) { x, intervals[k].lo };
                }
                x = max(x, intervals[k].hi);
            }
            if (x < right(r)) {
                free_spans[nf++] = (struct interval) { x, right(r) };
            }
            bool same = nf == prev_count;
            for (size_t k = 0; same && k < nf; ++k) {
                same = free_spans[k].lo == previous[k].lo && free_spans[k].hi == previous[k].hi;
            }
            if (same) {
                for (size_t k = 0; k < nf; ++k) {
                    cells[last + k].box.height += end - y;
                }
            } else {
                last = *cell_count;
                for (size_t k = 0; k < nf; ++k) {
                    if (*cell_count == MAX_CELLS) {
                        *limit_hit = true;
                        goto cleanup;
                    }
                    cells = vela_grow(cells, &capacity, *cell_count + 1, sizeof(*cells));
                    cells[(*cell_count)++] = (struct cell) {
                        .box = { free_spans[k].lo, y, free_spans[k].hi - free_spans[k].lo, end - y },
                        .weight = obstacles[i].weight,
                    };
                }
            }
            for (size_t k = 0; k < nf; ++k) {
                previous[k] = free_spans[k];
            }
            prev_count = nf;
        }
        // Real outer edges only, not boundaries caused by occlusion.
        for (size_t k = owner_start; k < *cell_count; ++k) {
            rect b = cells[k].box;
            cells[k].edges = (right(b) == right(original) ? 1u : 0u) | (b.x == original.x ? 2u : 0u)
                | (bottom(b) == bottom(original) ? 4u : 0u) | (b.y == original.y ? 8u : 0u);
        }
        covered[covered_count++] = r;
    }
cleanup:
    free(previous);
    free(free_spans);
    free(intervals);
    free(ys);
    free(hits);
    free(covered);
    return cells;
}

static double overlap(const struct cell *cells, size_t count, rect r)
{
    double cost = 0;
    for (size_t i = 0; i < count; ++i) {
        rect hit = intersect(r, cells[i].box);
        if (valid(hit)) {
            cost += (double)hit.width * (double)hit.height * cells[i].weight;
        }
    }
    return cost;
}

static void clearances(rect a, rect b, int64_t d[4])
{
    d[0] = a.x - right(b);
    d[1] = b.x - right(a);
    d[2] = a.y - bottom(b);
    d[3] = b.y - bottom(a);
}

static double gap_deficit(const struct cell *cells, size_t count, int gap, rect anchor, rect candidate)
{
    int64_t deficits[4] = { 0 };
    for (size_t i = 0; i < count; ++i) {
        rect b = cells[i].box;
        int64_t before[4], after[4];
        clearances(anchor, b, before);
        clearances(candidate, b, after);
        if (max(max(before[0], before[1]), max(before[2], before[3])) >= -gap
            && max(max(after[0], after[1]), max(after[2], after[3])) < -gap) {
            return INFINITY;
        }
        rect hit = intersect(candidate, b);
        for (int side = 0; side < 4; ++side) {
            if ((cells[i].edges & (1u << side)) && before[side] >= -gap && (side < 2 ? hit.height : hit.width) > 0) {
                deficits[side] = max(deficits[side], clamp(gap - after[side], 0, gap));
            }
        }
    }
    return deficits[0] + deficits[1] + deficits[2] + deficits[3];
}

static void axis_candidates(int64_t *a, size_t *n, int64_t start, int64_t end, int64_t size, int64_t low, int64_t high)
{
    a[(*n)++] = clamp(start - size, low, high);
    a[(*n)++] = clamp(start, low, high);
    a[(*n)++] = clamp(end - size, low, high);
    a[(*n)++] = clamp(end, low, high);
}

bool vela_smart_place(rect area, const struct vela_place_obstacle *obstacles, size_t count, int64_t width,
    int64_t height, int gap, bool ltr, int outer_margin, rect *result)
{
    if (!valid_input(area) || width <= 0 || height <= 0 || width > area.width || height > area.height || gap < 0
        || gap > MAX_GAP || outer_margin < 0 || outer_margin > MAX_GAP || !result || (count && !obstacles)
        || count > MAX_OBSTACLES) {
        return false;
    }
    int64_t gx = min(outer_margin, (area.width - width) / 2);
    int64_t gy = min(outer_margin, (area.height - height) / 2);
    int64_t min_x = area.x + gx, max_x = right(area) - width - gx;
    int64_t min_y = area.y + gy, max_y = bottom(area) - height - gy;
    size_t n = 0;
    bool limit_hit = false;
    struct cell *cells = visible_cells(area, obstacles, count, &n, &limit_hit);
    if (limit_hit) {
        free(cells);
        return false;
    }
    size_t cap = vela_size_add(vela_size_mul(n, 4), 2);
    int64_t *xs = VELA_NEW_N(int64_t, cap), *ys = VELA_NEW_N(int64_t, cap);
    size_t nx = 0, ny = 0;
    xs[nx++] = min_x;
    xs[nx++] = max_x;
    ys[ny++] = min_y;
    ys[ny++] = max_y;
    for (size_t i = 0; i < n; ++i) {
        rect b = cells[i].box;
        axis_candidates(xs, &nx, b.x, right(b), width, min_x, max_x);
        axis_candidates(ys, &ny, b.y, bottom(b), height, min_y, max_y);
    }
    nx = unique(xs, nx);
    ny = unique(ys, ny);
    // Each candidate scans the visible cells. Reserve work for the local
    // gap search too (overlap and deficit), including the initial deficit.
    size_t refine = 2 * (size_t)(2 * gap + 1) * (2 * gap + 1) + 1;
    if (n && (nx > SCORE_BUDGET / n / ny || refine > SCORE_BUDGET / n - nx * ny)) {
        free(xs);
        free(ys);
        free(cells);
        return false;
    }
    rect best = { min_x, min_y, width, height };
    double best_cost = INFINITY;
    for (size_t i = 0; i < nx; ++i) {
        for (size_t j = 0; j < ny; ++j) {
            rect r = { xs[i], ys[j], width, height };
            double cost = overlap(cells, n, r);
            if (cost < best_cost
                || (cost == best_cost && (r.y < best.y || (r.y == best.y && (ltr ? r.x < best.x : r.x > best.x))))) {
                best = r;
                best_cost = cost;
            }
        }
    }
    rect anchor = best;
    double deficit = gap_deficit(cells, n, gap, anchor, anchor);
    int64_t distance = 0;
    if (deficit > 0) {
        for (int64_t y = max(min_y, anchor.y - gap); y <= min(max_y, anchor.y + gap); ++y) {
            for (int64_t x = max(min_x, anchor.x - gap); x <= min(max_x, anchor.x + gap); ++x) {
                rect r = { x, y, width, height };
                // Gaps are secondary to weighted overlap. Never introduce
                // extra overlap merely to improve spacing.
                double cost = overlap(cells, n, r);
                if (cost > best_cost) {
                    continue;
                }
                double d = gap_deficit(cells, n, gap, anchor, r);
                int64_t dist = llabs(x - anchor.x) + llabs(y - anchor.y);
                if (isfinite(d) && (cost < best_cost || d < deficit || (d == deficit && dist < distance))) {
                    best = r;
                    best_cost = cost;
                    deficit = d;
                    distance = dist;
                }
            }
        }
    }
    free(xs);
    free(ys);
    free(cells);
    *result = best;
    return true;
}

bool vela_place_floating(rect area, const struct vela_place_obstacle *obstacles, size_t count, int64_t width,
    int64_t height, int gap, int center_threshold, enum vela_place_mode mode, rect *result)
{
    if (!valid_input(area) || width <= 0 || height <= 0 || gap < 0 || gap > MAX_GAP || !result || (count && !obstacles)
        || center_threshold < 0 || center_threshold > 100) {
        return false;
    }
    // Preserve the full margin unless the entire work area is unusually tiny.
    int64_t gx = min(gap, (area.width - 1) / 2);
    int64_t gy = min(gap, (area.height - 1) / 2);
    rect inset = { area.x + gx, area.y + gy, area.width - 2 * gx, area.height - 2 * gy };
    bool too_tall = height > inset.height;
    width = min(width, inset.width);
    height = min(height, inset.height);
    if (mode != VELA_PLACE_CENTER && too_tall) {
        *result = (rect) { inset.x, inset.y, width, height };
        return true;
    }
    // Only automatic placement retains Window Tricks' empty-desktop
    // centering. An explicit smart request always scores the candidates.
    if (mode != VELA_PLACE_CENTER
        && !(mode == VELA_PLACE_AUTO && !count
            && 100.0 * width * height >= (double)center_threshold * inset.width * inset.height)
        && vela_smart_place(inset, obstacles, count, width, height, gap, true, 0, result)) {
        return true;
    }
    // Explicit center, automatic large-window centering, or a search above
    // the work limit. Preserve the requested inset even on fallback.
    *result =
        (rect) { inset.x + (inset.width - width + 1) / 2, inset.y + (inset.height - height + 1) / 2, width, height };
    return true;
}

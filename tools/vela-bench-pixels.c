// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Private ABI for benchmarks/vela_bench/native_pixels.py. All buffers are
// caller-owned. Never parse archives, paths or compressed streams here.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool valid_rgb(const uint8_t *rgb, size_t length, uint32_t w, uint32_t h)
{
    return rgb && w && h && w <= 8192 && h <= 8192 && w * h <= 16777216 && length == 3 * w * h;
}

static int paeth(int a, int b, int c)
{
    const int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

int vela_pixels_decode_v1(
    const uint8_t *src, size_t length, uint32_t w, uint32_t h, uint32_t channels, uint8_t *rgb, size_t size)
{
    if (!valid_rgb(rgb, size, w, h) || !src || (channels != 3 && channels != 4) || length != (w * channels + 1) * h)
        return -1;

    // PNG predicts each channel independently. Use the packed destination
    // as history, advancing past each alpha byte without storing it.
    for (uint32_t y = 0; y < h; ++y) {
        const unsigned mode = *src++;
        if (mode > 4) return -1;
        uint8_t *row = rgb + y * w * 3;
        const uint8_t *above = y ? row - w * 3 : NULL;
        if (!mode && channels == 3) {
            memcpy(row, src, w * 3);
            src += w * 3;
            continue;
        }
        for (uint32_t x = 0; x < w; ++x, src += channels) {
            for (unsigned k = 0; k < 3; ++k) {
                unsigned i = x * 3 + k;
                const int a = x ? row[i - 3] : 0;
                const int b = y ? above[i] : 0;
                int predictor = 0;
                switch (mode) {
                case 1: predictor = a; break;
                case 2: predictor = b; break;
                case 3: predictor = (a + b) / 2; break;
                case 4: predictor = paeth(a, b, x && y ? above[i - 3] : 0); break;
                }
                row[i] = (uint8_t)(src[k] + predictor);
            }
        }
    }
    return 0;
}

static uint32_t packed(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

// The corpus oracle only counts byte-exact, pixel-aligned candidates.
// Component connectivity and geometry remain in corpus.py.
int vela_pixels_points_v1(
    const uint8_t *rgb, size_t length, uint32_t w, uint32_t h, uint32_t color, uint32_t *out, size_t capacity)
{
    if (!valid_rgb(rgb, length, w, h) || !out || capacity != 65536) return -1;
    unsigned count = 0;
    const uint8_t *p = rgb, *end = rgb + length;
    while (p < end) {
        p = memchr(p, (int)(color >> 16), (size_t)(end - p));
        if (!p) break;
        const uint32_t index = (uint32_t)(p - rgb) / 3;
        if (p == rgb + 3 * index && packed(p) == color) {
            if (count == capacity) return -2;
            out[count++] = index;
        }
        // Even a hit on green or blue cannot rule out the next red byte.
        p = rgb + 3 * (index + 1);
    }
    return (int)count;
}

struct marker {
    uint32_t x, y, frame;
};

struct evidence {
    struct marker markers[16];
    int32_t rectangles[2][4];
    uint32_t tiles[32 * 18];
};

static bool near(const uint8_t *p, int r, int g, int b)
{
    return abs(p[0] - r) <= 20 && abs(p[1] - g) <= 20 && abs(p[2] - b) <= 20;
}

static bool marker_id(const uint8_t *p, unsigned w, unsigned remaining, uint32_t *id)
{
    static const unsigned strides[] = { 17, 8 };
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned stride = strides[i];
        const unsigned tail = 48 + 32 * stride;
        if (tail + 16 > remaining || !near(p + (tail - 16) * 3, 32, 64, 224) || !near(p + tail * 3, 224, 128, 32)
            || !near(p + (31 * w + tail) * 3, 224, 128, 32))
            continue;
        uint32_t frame = 0;
        unsigned bit = 0;
        for (; bit < 32; ++bit) {
            const uint8_t *sample = p + (16 * w + 32 + bit * stride + stride / 2) * 3;
            if (sample[0] > 200 && sample[1] > 200 && sample[2] > 200)
                frame |= UINT32_C(1) << bit;
            else if (!near(sample, 32, 40, 48))
                break;
        }
        if (bit == 32) {
            *id = frame;
            return true;
        }
    }
    return false;
}

static void rectangle(const uint8_t *rgb, unsigned w, unsigned h, struct evidence *out, unsigned count, unsigned index)
{
    const struct marker *header = NULL;
    const unsigned id = index ? 0x715002 : 0x715000;
    const int green = index ? 120 : 80, blue = index ? 80 : 120;
    for (unsigned i = 0; i < count; ++i) {
        if (out->markers[i].frame != id) continue;
        if (header) return;
        header = out->markers + i;
    }
    if (!header) return;
    unsigned cx = 0, cy = 0;
    for (unsigned y = header->y + 32; y + 16 <= h; ++y) {
        for (unsigned x = header->x; x + 16 <= w; ++x) {
            const uint8_t *p = rgb + (w * y + x) * 3;
            if (!near(p, 200, green, blue) || (x && near(p - 3, 200, green, blue)) || near(p - w * 3, 200, green, blue)
                || !near(p + 15 * 3, 200, green, blue) || !near(p + w * 15 * 3, 200, green, blue)
                || !near(p + (w * 15 + 15) * 3, 200, green, blue) || !near(p + (w * 8 + 8) * 3, 200, green, blue))
                continue;
            if (cx) return; // Ambiguous resize grip.
            cx = x + 8;
            cy = y + 8;
        }
    }
    if (cx) {
        int32_t *rect = out->rectangles[index];
        rect[0] = (int32_t)header->x - 16;
        rect[1] = (int32_t)header->y - 16;
        rect[2] = (int32_t)cx - rect[0] + 16;
        rect[3] = (int32_t)cy - rect[1] + 16;
    }
}

int vela_pixels_desktop_v2(const uint8_t *rgb, size_t length, uint32_t w, uint32_t h, struct evidence *out, size_t size)
{
    if (!valid_rgb(rgb, length, w, h) || !out || size != sizeof *out) return -1;
    memset(out, 0, sizeof *out);
    unsigned count = 0;
    for (unsigned y = 0; y + 32 <= h; ++y) {
        for (unsigned x = 0; x + 320 <= w; ++x) {
            const uint8_t *p = rgb + (w * y + x) * 3;
            if (!near(p, 208, 32, 208) || !near(p + 15 * 3, 208, 32, 208) || !near(p + 16 * 3, 32, 208, 32)
                || !near(p + 31 * 3, 32, 208, 32) || (y && near(p - w * 3, 208, 32, 208))
                || !near(p + 31 * w * 3, 208, 32, 208))
                continue;
            uint32_t id;
            if (!marker_id(p, w, w - x, &id)) continue;
            if (count == 16) return -2;
            out->markers[count++] = (struct marker) { x, y, id };
        }
    }
    for (unsigned i = 0; i < 2; ++i) rectangle(rgb, w, h, out, count, i);
    for (unsigned y = 0; y < 18; ++y) {
        for (unsigned x = 0; x < 32; ++x) {
            unsigned px = (2 * x + 1) * w / 64;
            unsigned py = (2 * y + 1) * h / 36;
            out->tiles[y * 32 + x] = packed(rgb + (py * w + px) * 3);
        }
    }
    return (int)count;
}

static bool valid_pattern(const uint8_t *rgb, size_t length, int w, int h, int bw, int bh)
{
    return w > 0 && h > 0 && valid_rgb(rgb, length, (uint32_t)w, (uint32_t)h) && bw > 0 && bh > 0 && bw <= w + 2
        && bh <= h + 2;
}

// Keep raster order so Counter's first-seen tie breaking is unchanged.
// The +2 bias covers the two-pixel tolerance at the top and left edges.
int vela_pixels_votes_v1(
    const uint8_t *rgb, size_t length, int w, int h, int bw, int bh, uint32_t *votes, size_t capacity)
{
    if (!valid_pattern(rgb, length, w, h, bw, bh) || !votes
        || capacity != (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4))
        return -1;

    int n = 0;
    for (int y = 0; y < h; y += 4) {
        for (int x = 0; x < w; x += 4) {
            const uint8_t *p = rgb + (w * y + x) * 3;
            const int px = p[0] + 256 * (p[2] >> 4), py = p[1] + 256 * (p[2] & 15);
            const int ox = x - px, oy = y - py;
            if (px < bw && py < bh && ox >= -2 && ox <= w - bw + 2 && oy >= -2 && oy <= h - bh + 2)
                votes[n++] = ((uint32_t)(ox + 2) << 16) | (uint32_t)(oy + 2);
        }
    }
    return n;
}

struct comparison {
    int32_t bad, checked, offscreen;
    int32_t left, top, right, bottom;
};

int vela_pixels_compare_v1(const uint8_t *rgb, size_t length, int w, int h, int bw, int bh, int ox, int oy, int corner,
    struct comparison *out, size_t size)
{
    if (!valid_pattern(rgb, length, w, h, bw, bh) || !out || size != sizeof *out || ox < -2 || ox > w - bw + 2
        || oy < -2 || oy > h - bh + 2 || corner < 0)
        return -1;

    *out = (struct comparison) { .left = bw, .top = bh, .right = -1, .bottom = -1 };
    for (int y = 0; y < bh; ++y) {
        for (int x = 0; x < bw; ++x) {
            if ((x < corner || x >= bw - corner) && (y < corner || y >= bh - corner)) continue;
            out->checked++;
            if (x + ox < 0 || x + ox >= w || y + oy < 0 || y + oy >= h) {
                out->offscreen++;
                continue;
            }
            const uint8_t *p = rgb + ((y + oy) * w + x + ox) * 3;
            if (p[0] != (x & 255) || p[1] != (y & 255) || p[2] != ((x >> 8) & 15) * 16 + ((y >> 8) & 15)) {
                out->bad++;
                continue;
            }
            if (x < out->left) out->left = x;
            if (y < out->top) out->top = y;
            if (x > out->right) out->right = x;
            if (y > out->bottom) out->bottom = y;
        }
    }
    return 0;
}

// Keep long runs of flat UI colours intact. On detailed rows, Sub makes
// neighbouring shades cheaper to compress. An exact repeat always uses Up.
// The threshold affects compressed size only, never the reconstructed RGB.
int vela_pixels_filter_v1(const uint8_t *rgb, size_t length, uint32_t w, uint32_t h, uint8_t *out, size_t size)
{
    if (!valid_rgb(rgb, length, w, h) || !out || size != length + h) return -1;
    const unsigned stride = w * 3;
    for (unsigned y = 0; y < h; ++y) {
        const uint8_t *row = rgb + y * stride;
        const uint8_t *above = y ? row - stride : row;
        uint8_t *dst = out + y * (stride + 1);
        if (y && !memcmp(row, above, stride)) {
            *dst = 2;
            memset(dst + 1, 0, stride);
            continue;
        }
        unsigned changes = 0;
        for (unsigned i = 3; i < stride; ++i) changes += row[i] != row[i - 3];
        if (changes * 5 >= stride) {
            *dst++ = 1;
            memcpy(dst, row, 3);
            for (unsigned i = 3; i < stride; ++i) dst[i] = (uint8_t)(row[i] - row[i - 3]);
        } else {
            *dst = 0;
            memcpy(dst + 1, row, stride);
        }
    }
    return 0;
}

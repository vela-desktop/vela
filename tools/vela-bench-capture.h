// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct bench_capture;

// One connection per action, one independent ext-image-copy job per sample.
struct bench_capture *bench_capture_open(const char *connector);
bool bench_capture_next(struct bench_capture *capture, uint32_t *width, uint32_t *height);
// Copies the most recent upright frame into caller-owned RGB888 storage.
bool bench_capture_rgb(struct bench_capture *capture, uint8_t *pixels, size_t stride, size_t length);
void bench_capture_close(struct bench_capture *capture);

#ifdef __cplusplus
}
#endif

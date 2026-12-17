/*
 * snow_patch.h — direct front-buffer BGRA snow stamper with exact reverse-order
 * pixel save/restore (zero full-screen EW invalidation, zero heap allocations).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef SNOW_PATCH_H
#define SNOW_PATCH_H

#include <stdint.h>

#include "snow_sim.h"

#define SNOW_PATCH_MAX_PX 131072 /* 128K pixels (~1 MB static log), plenty for drifts + blizzard */

typedef struct snow_saved_px {
    uint32_t offset; /* y * stride + x */
    uint32_t orig;   /* exact clean BGRA pixel prior to blend */
} snow_saved_px;

typedef struct snow_patch_state {
    uint32_t *fb;    /* framebuffer where pixels are currently stamped (NULL if clean) */
    int w;
    int h;
    int stride;
    uint32_t count;
    snow_saved_px saved[SNOW_PATCH_MAX_PX];
} snow_patch_state;

void snow_patch_init(snow_patch_state *st);

/* Restore every stamped pixel in reverse order so overlapping draws recover
 * the exact original clean framebuffer pixels bit-for-bit. */
void snow_patch_restore(snow_patch_state *st);

/* Save original pixels and alpha-blend current drifts + snowflakes directly
 * into `fb` (1920x1080 BGRA, premultiplied or opaque background).
 * Automatically restores any previously stamped pixels first.
 * Returns number of pixels stamped. */
uint32_t snow_patch_stamp(snow_patch_state *st, const snow_sim *sim,
                          uint32_t *fb, int w, int h, int stride);

#endif /* SNOW_PATCH_H */

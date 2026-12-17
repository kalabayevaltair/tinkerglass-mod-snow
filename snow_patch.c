/*
 * snow_patch.c — bounded save/blend/reverse-restore direct BGRA snow stamper.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_patch.h"

#include <string.h>

static inline uint32_t premul_argb(uint32_t a, uint32_t r, uint32_t g, uint32_t b) {
    uint32_t pr = (r * a + 127u) / 255u;
    uint32_t pg = (g * a + 127u) / 255u;
    uint32_t pb = (b * a + 127u) / 255u;
    return (a << 24) | (pr << 16) | (pg << 8) | pb;
}

static inline uint32_t blend_over(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0) return dst;
    if (sa == 255u) return src;
    uint32_t inv = 255u - sa;
    uint32_t da = dst >> 24;
    uint32_t dr = (dst >> 16) & 255u;
    uint32_t dg = (dst >> 8) & 255u;
    uint32_t db = dst & 255u;

    uint32_t oa = sa + ((da * inv + 127u) / 255u);
    uint32_t or_ = ((src >> 16) & 255u) + ((dr * inv + 127u) / 255u);
    uint32_t og = ((src >> 8) & 255u) + ((dg * inv + 127u) / 255u);
    uint32_t ob = (src & 255u) + ((db * inv + 127u) / 255u);
    if (oa > 255u) oa = 255u;
    if (or_ > oa) or_ = oa;
    if (og > oa) og = oa;
    if (ob > oa) ob = oa;
    return (oa << 24) | (or_ << 16) | (og << 8) | ob;
}

static inline void stamp_px(snow_patch_state *st, int x, int y, uint32_t src) {
    if (x < 0 || y < 0 || x >= st->w || y >= st->h) return;
    if (st->count >= SNOW_PATCH_MAX_PX) return;
    uint32_t off = (uint32_t)y * (uint32_t)st->stride + (uint32_t)x;
    uint32_t orig = st->fb[off];
    st->saved[st->count].offset = off;
    st->saved[st->count].orig = orig;
    st->count++;
    st->fb[off] = blend_over(orig, src);
}

static inline int fp_to_screen(int32_t fp, int scale) {
    int64_t v = (int64_t)fp * (int64_t)scale;
    if (v >= 0) return (int)(v >> SNOW_FP_SHIFT);
    return -(int)((-v + SNOW_FP_ONE - 1) >> SNOW_FP_SHIFT);
}

void snow_patch_init(snow_patch_state *st) {
    if (!st) return;
    st->fb = NULL;
    st->w = 0;
    st->h = 0;
    st->stride = 0;
    st->count = 0;
}

void snow_patch_restore(snow_patch_state *st) {
    if (!st || !st->fb || st->count == 0) {
        if (st) { st->fb = NULL; st->count = 0; }
        return;
    }
    uint32_t *fb = st->fb;
    for (uint32_t i = st->count; i > 0; i--) {
        const snow_saved_px *p = &st->saved[i - 1];
        fb[p->offset] = p->orig;
    }
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    st->count = 0;
    st->fb = NULL;
}

static void stamp_drift(snow_patch_state *st, const snow_shelf *s) {
    const uint32_t col_crest = premul_argb(246, 255, 255, 255);
    const uint32_t col_body  = premul_argb(232, 238, 248, 255);
    const uint32_t col_base  = premul_argb(214, 198, 220, 242);
    const uint32_t col_soft  = premul_argb(140, 238, 248, 255);

    int base_py = (int)s->y * SNOW_GRID_SCALE;
    for (int gx = s->x0; gx < s->x1; gx++) {
        uint8_t hq = s->h[gx];
        if (hq == 0) continue;
        int h_px = ((int)hq * SNOW_GRID_SCALE + 2) >> SNOW_H_SHIFT;
        if (h_px < 1) h_px = 1;

        int px0 = gx * SNOW_GRID_SCALE;
        int top_py = base_py - h_px;
        int bot_py = base_py + 1;

        stamp_px(st, px0, top_py - 1, col_soft);
        stamp_px(st, px0 + 1, top_py - 1, col_soft);

        for (int py = top_py; py < bot_py; py++) {
            uint32_t c;
            int from_top = py - top_py;
            int from_bot = bot_py - 1 - py;
            if (from_top < 2) c = col_crest;
            else if (from_bot < 2 && h_px >= 4) c = col_base;
            else c = col_body;
            stamp_px(st, px0, py, c);
            stamp_px(st, px0 + 1, py, c);
        }
    }
}

static void stamp_flake(snow_patch_state *st, const snow_flake *f) {
    int cx = fp_to_screen(f->x, SNOW_GRID_SCALE);
    int cy = fp_to_screen(f->y, SNOW_GRID_SCALE);
    if (cx < -4 || cy < -4 || cx >= st->w + 4 || cy >= st->h + 4) return;

    int rad;
    uint32_t core, halo;
    if (f->kind == SNOW_FLAKE_SHED) {
        rad = f->layer >= 2 ? 3 : 2;
        core = premul_argb(245, 255, 255, 255);
        halo = premul_argb(150, 224, 240, 255);
    } else if (f->layer == 0) {
        rad = 1;
        core = premul_argb(150, 232, 244, 255);
        halo = premul_argb(72, 216, 234, 255);
    } else if (f->layer == 1) {
        rad = 2;
        core = premul_argb(218, 248, 252, 255);
        halo = premul_argb(105, 224, 240, 255);
    } else {
        rad = 3;
        core = premul_argb(248, 255, 255, 255);
        halo = premul_argb(128, 230, 244, 255);
    }

    int r2 = rad * rad;
    int core_r2 = rad > 1 ? (rad - 1) * (rad - 1) : 0;
    for (int dy = -rad; dy <= rad; dy++) {
        for (int dx = -rad; dx <= rad; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 > r2 + (rad > 1 ? 1 : 0)) continue;
            stamp_px(st, cx + dx, cy + dy, d2 <= core_r2 ? core : halo);
        }
    }
}

uint32_t snow_patch_stamp(snow_patch_state *st, const snow_sim *sim,
                          uint32_t *fb, int w, int h, int stride) {
    if (!st) return 0;
    snow_patch_restore(st);
    if (!sim || !sim->cfg.enabled || !fb || w <= 0 || h <= 0 || stride < w) return 0;

    st->fb = fb;
    st->w = w;
    st->h = h;
    st->stride = stride;
    st->count = 0;

    /* Stamp flakes first (limited budget), then drifts so drifts always have room.
     * Actually stamp drifts first so drifts are never truncated, then flakes on top! */
    for (int i = 0; i < SNOW_MAX_SHELVES; i++) {
        const snow_shelf *s = &sim->shelves[i];
        if (!s->active || s->max_h_q == 0) continue;
        stamp_drift(st, s);
    }

    for (uint8_t pass = 0; pass < 3; pass++) {
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            const snow_flake *f = &sim->flakes[i];
            if (f->kind == SNOW_FLAKE_INACTIVE || f->layer != pass) continue;
            stamp_flake(st, f);
        }
    }

#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    return st->count;
}

/*
 * snow_patch.c — bounded save/blend/reverse-restore direct BGRA snow stamper.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_patch.h"
#include "snow_sprites.h"

#include <string.h>

/* Division-free exact SWAR source-over for strictly premultiplied 0xAARRGGBB src
 * (where src_r, src_g, src_b <= src_a). Zero integer divisions, zero branch
 * mispredicts inside pixel loops, and guaranteed zero cross-lane carry. */
static inline uint32_t blend_over(uint32_t dst, uint32_t src) {
    uint32_t sa = src >> 24;
    if (sa == 0) return dst;
    if (sa == 255u) return src;
    uint32_t inv = 255u - sa;
    uint32_t rb = (dst & 0x00FF00FFu) * inv + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    uint32_t ag = ((dst >> 8) & 0x00FF00FFu) * inv + 0x00800080u;
    ag = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
    return src + (rb | ag);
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
    const snow_saved_px *saved = st->saved;
    for (uint32_t i = st->count; i > 0; i--) {
        const snow_saved_px *p = &saved[i - 1];
        fb[p->offset] = p->orig;
    }
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    st->count = 0;
    st->fb = NULL;
}

/* Row-major drift stamper: marches strictly sequentially along each scanline
 * so ARM64 write-combining merges consecutive dmabuf stores into burst writes. */
static void stamp_drift(snow_patch_state *st, const snow_shelf *s) {
    static const uint32_t col_crest = SNOW_PREMUL(246, 255, 255, 255);
    static const uint32_t col_body  = SNOW_PREMUL(232, 238, 248, 255);
    static const uint32_t col_base  = SNOW_PREMUL(214, 198, 220, 242);
    static const uint32_t col_soft  = SNOW_PREMUL(140, 238, 248, 255);

    int base_py = (int)s->y * SNOW_GRID_SCALE;
    int max_h_px = ((int)s->max_h_q * SNOW_GRID_SCALE + 2) >> SNOW_H_SHIFT;
    if (max_h_px < 1) max_h_px = 1;

    int y_lo = base_py - max_h_px - 1;
    int y_hi = base_py + 1;
    if (y_lo < 0) y_lo = 0;
    if (y_hi > st->h) y_hi = st->h;
    if (y_lo >= y_hi) return;

    int gx_lo = s->x0;
    int gx_hi = s->x1;
    if (gx_lo < 0) gx_lo = 0;
    if (gx_hi * SNOW_GRID_SCALE > st->w) gx_hi = st->w / SNOW_GRID_SCALE;
    if (gx_lo >= gx_hi) return;

    uint32_t *fb = st->fb;
    snow_saved_px *saved = st->saved;
    uint32_t count = st->count;
    uint32_t stride = (uint32_t)st->stride;

    for (int py = y_lo; py < y_hi; py++) {
        uint32_t row_off = (uint32_t)py * stride;
        for (int gx = gx_lo; gx < gx_hi; gx++) {
            uint8_t hq = s->h[gx];
            if (hq == 0) continue;
            int h_px = ((int)hq * SNOW_GRID_SCALE + 2) >> SNOW_H_SHIFT;
            if (h_px < 1) h_px = 1;
            int top_py = base_py - h_px;
            if (py < top_py - 1) continue;

            uint32_t c;
            if (py == top_py - 1) c = col_soft;
            else if (py - top_py < 2) c = col_crest;
            else if (base_py - py < 2 && h_px >= 4) c = col_base;
            else c = col_body;

            if (count + 2u > SNOW_PATCH_MAX_PX) {
                st->count = count;
                return;
            }
            uint32_t off0 = row_off + (uint32_t)(gx * SNOW_GRID_SCALE);
            uint32_t orig0 = fb[off0];
            uint32_t orig1 = fb[off0 + 1u];
            saved[count].offset = off0;
            saved[count].orig = orig0;
            saved[count + 1u].offset = off0 + 1u;
            saved[count + 1u].orig = orig1;
            count += 2u;
            fb[off0] = blend_over(orig0, c);
            fb[off0 + 1u] = blend_over(orig1, c);
        }
    }
    st->count = count;
}

static void stamp_sprite(snow_patch_state *st, const snow_flake *f, int cx, int cy) {
    int x0 = cx - SNOW_SPRITE_W;
    int y0 = cy - SNOW_SPRITE_H;
    int w = st->w;
    int h = st->h;
    if (x0 + SNOW_SPRITE_W * 2 <= 0 || y0 + SNOW_SPRITE_H * 2 <= 0 || x0 >= w || y0 >= h) return;

    const uint8_t (*bmp)[SNOW_SPRITE_W] = SNOW_SPRITES[f->sprite - 1u];
    uint32_t *fb = st->fb;
    snow_saved_px *saved = st->saved;
    uint32_t count = st->count;
    uint32_t stride = (uint32_t)st->stride;

    for (int sy = 0; sy < SNOW_SPRITE_H; sy++) {
        for (int rep = 0; rep < 2; rep++) {
            int py = y0 + sy * 2 + rep;
            if (py < 0 || py >= h) continue;
            uint32_t row_off = (uint32_t)py * stride;
            for (int sx = 0; sx < SNOW_SPRITE_W; sx++) {
                uint8_t idx = bmp[sy][sx];
                if (idx == 0) continue;
                uint32_t c = SNOW_SPRITE_PAL[idx];
                int px = x0 + sx * 2;
                if (px >= 0 && px < w) {
                    if (count >= SNOW_PATCH_MAX_PX) { st->count = count; return; }
                    uint32_t off = row_off + (uint32_t)px;
                    uint32_t orig = fb[off];
                    saved[count].offset = off;
                    saved[count].orig = orig;
                    count++;
                    fb[off] = blend_over(orig, c);
                }
                if (px + 1 >= 0 && px + 1 < w) {
                    if (count >= SNOW_PATCH_MAX_PX) { st->count = count; return; }
                    uint32_t off = row_off + (uint32_t)(px + 1);
                    uint32_t orig = fb[off];
                    saved[count].offset = off;
                    saved[count].orig = orig;
                    count++;
                    fb[off] = blend_over(orig, c);
                }
            }
        }
    }
    st->count = count;
}

static void stamp_flake(snow_patch_state *st, const snow_flake *f) {
    int cx = fp_to_screen(f->x, SNOW_GRID_SCALE);
    int cy = fp_to_screen(f->y, SNOW_GRID_SCALE);
    if (f->sprite >= 1u && f->sprite <= SNOW_SPRITE_COUNT) {
        stamp_sprite(st, f, cx, cy);
        return;
    }
    int w = st->w;
    int h = st->h;
    if (cx < -4 || cy < -4 || cx >= w + 4 || cy >= h + 4) return;

    int rad;
    uint32_t core, halo;
    if (f->kind == SNOW_FLAKE_SHED) {
        rad = f->layer >= 2 ? 3 : 2;
        core = SNOW_PREMUL(245, 255, 255, 255);
        halo = SNOW_PREMUL(150, 224, 240, 255);
    } else if (f->layer == 0) {
        rad = 1;
        core = SNOW_PREMUL(150, 232, 244, 255);
        halo = SNOW_PREMUL(72, 216, 234, 255);
    } else if (f->layer == 1) {
        rad = 2;
        core = SNOW_PREMUL(218, 248, 252, 255);
        halo = SNOW_PREMUL(105, 224, 240, 255);
    } else {
        rad = 3;
        core = SNOW_PREMUL(248, 255, 255, 255);
        halo = SNOW_PREMUL(128, 230, 244, 255);
    }

    int r2 = rad * rad + (rad > 1 ? 1 : 0);
    int core_r2 = rad > 1 ? (rad - 1) * (rad - 1) : 0;
    uint32_t *fb = st->fb;
    snow_saved_px *saved = st->saved;
    uint32_t count = st->count;
    uint32_t stride = (uint32_t)st->stride;

    for (int dy = -rad; dy <= rad; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= h) continue;
        uint32_t row_off = (uint32_t)py * stride;
        int dy2 = dy * dy;
        for (int dx = -rad; dx <= rad; dx++) {
            int d2 = dx * dx + dy2;
            if (d2 > r2) continue;
            int px = cx + dx;
            if (px < 0 || px >= w) continue;
            if (count >= SNOW_PATCH_MAX_PX) { st->count = count; return; }
            uint32_t off = row_off + (uint32_t)px;
            uint32_t orig = fb[off];
            saved[count].offset = off;
            saved[count].orig = orig;
            count++;
            fb[off] = blend_over(orig, d2 <= core_r2 ? core : halo);
        }
    }
    st->count = count;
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

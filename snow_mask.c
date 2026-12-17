/*
 * snow_mask.c — alpha + luminance horizontal top-edge shelf detector for
 * clean UI buffers (tg_ui popups, overlay cards, and host previews).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "snow_mask.h"

#include <string.h>

#define ALPHA_EMPTY_MAX   32u
#define ALPHA_SOLID_MIN   96u
#define ALPHA_PANEL_MIN   128u

#define LUMA_TEXT_MIN     108u
#define LUMA_STEP_MIN     38

#define MIN_WIN_RUN       14   /* >= 28 px wide (ignores tiny rounded-corner steps) */
#define MIN_TEXT_RUN      10   /* >= 20 px wide */
#define TEXT_GAP_BRIDGE   12   /* bridge up to 24 px between glyphs/words on a line */
#define WIN_GAP_BRIDGE    4    /* bridge rounded-corner AA gaps */
#define VERT_SUPPRESS_WIN 8    /* grid rows (16 px) */
#define VERT_SUPPRESS_TXT 9    /* grid rows (18 px) to suppress mid-glyph strokes */

static inline uint8_t px_alpha(uint32_t p) {
    return (uint8_t)(p >> 24);
}

static inline uint8_t px_luma(uint32_t p, int premultiplied) {
    uint32_t a = p >> 24;
    if (a == 0) return 0;
    uint32_t r = (p >> 16) & 255u;
    uint32_t g = (p >> 8) & 255u;
    uint32_t b = p & 255u;
    if (premultiplied && a < 255u) {
        r = (r * 255u) / a;
        g = (g * 255u) / a;
        b = (b * 255u) / a;
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
    }
    return (uint8_t)((77u * r + 150u * g + 29u * b) >> 8);
}

static int overlaps_recent(const snow_shelf_rect *out, int n, int x0, int x1, int y, int max_dy) {
    int w = x1 - x0;
    if (w <= 0) return 1;
    for (int i = 0; i < n; i++) {
        int dy = y - out[i].y;
        if (dy < -max_dy || dy > max_dy) continue;
        int ov0 = x0 > out[i].x0 ? x0 : out[i].x0;
        int ov1 = x1 < out[i].x1 ? x1 : out[i].x1;
        int ov = ov1 - ov0;
        if (ov <= 0) continue;
        int min_w = w < (out[i].x1 - out[i].x0) ? w : (out[i].x1 - out[i].x0);
        if (ov * 2 >= min_w) return 1;
    }
    return 0;
}

static void emit_runs(const uint8_t *edge, int gx_lo, int gx_hi, int gy,
                      int gap_bridge, int min_run, uint8_t kind, int vert_suppress,
                      snow_shelf_rect *out, int *nout, int max_out) {
    int x = gx_lo;
    while (x < gx_hi && *nout < max_out) {
        while (x < gx_hi && !edge[x]) x++;
        if (x >= gx_hi) break;
        int start = x;
        int last = x;
        x++;
        while (x < gx_hi) {
            if (edge[x]) {
                last = x;
                x++;
            } else if (x - last <= gap_bridge) {
                x++;
            } else {
                break;
            }
        }
        int end = last + 1;
        if (end - start >= min_run) {
            if (!overlaps_recent(out, *nout, start, end, gy, vert_suppress)) {
                out[*nout].x0 = (int16_t)start;
                out[*nout].x1 = (int16_t)end;
                out[*nout].y = (int16_t)gy;
                out[*nout].kind = kind;
                out[*nout].pad = 0;
                (*nout)++;
            }
        }
    }
}

int snow_mask_scan_bgra(const uint32_t *bgra, int img_w, int img_h, int stride,
                        int offset_x, int offset_y, int premultiplied,
                        snow_shelf_rect *out, int max_out) {
    if (!bgra || !out || max_out <= 0 || img_w <= 0 || img_h <= 0 || stride < img_w) {
        return 0;
    }

    int gx_lo = offset_x / SNOW_GRID_SCALE;
    int gx_hi = (offset_x + img_w) / SNOW_GRID_SCALE;
    int gy_lo = offset_y / SNOW_GRID_SCALE;
    int gy_hi = (offset_y + img_h) / SNOW_GRID_SCALE;

    if (gx_lo < 0) gx_lo = 0;
    if (gx_hi > SNOW_GRID_W) gx_hi = SNOW_GRID_W;
    if (gy_lo < 2) gy_lo = 2;
    if (gy_hi > SNOW_GRID_H) gy_hi = SNOW_GRID_H;
    if (gx_lo >= gx_hi || gy_lo >= gy_hi) return 0;

    uint8_t prev_a[SNOW_GRID_W];
    uint8_t prev_l[SNOW_GRID_W];
    uint8_t curr_a[SNOW_GRID_W];
    uint8_t curr_l[SNOW_GRID_W];
    uint8_t win_edge[SNOW_GRID_W];
    uint8_t txt_edge[SNOW_GRID_W];

    memset(prev_a, 0, sizeof prev_a);
    memset(prev_l, 0, sizeof prev_l);

    int nout = 0;

    for (int gy = gy_lo; gy < gy_hi && nout < max_out; gy++) {
        int sy0 = gy * SNOW_GRID_SCALE - offset_y;
        int sy1 = sy0 + 1;
        if (sy0 < 0) sy0 = 0;
        if (sy1 >= img_h) sy1 = img_h - 1;
        const uint32_t *r0 = bgra + (size_t)sy0 * (size_t)stride;
        const uint32_t *r1 = bgra + (size_t)sy1 * (size_t)stride;

        int any_win = 0;
        int any_txt = 0;

        for (int gx = gx_lo; gx < gx_hi; gx++) {
            int sx0 = gx * SNOW_GRID_SCALE - offset_x;
            int sx1 = sx0 + 1;
            if (sx0 < 0) sx0 = 0;
            if (sx1 >= img_w) sx1 = img_w - 1;

            /* Fast path: skip transparent pixels completely. */
            uint32_t p00 = r0[sx0];
            uint32_t p01 = r0[sx1];
            uint32_t p10 = r1[sx0];
            uint32_t p11 = r1[sx1];
            if ((p00 | p01 | p10 | p11) == 0u) {
                curr_a[gx] = 0u;
                curr_l[gx] = 0u;
                win_edge[gx] = 0u;
                txt_edge[gx] = 0u;
                continue;
            }

            /* Max alpha and max luminance over the 2x2 block preserves thin text strokes. */
            uint8_t a = px_alpha(p00);
            uint8_t a1 = px_alpha(p01); if (a1 > a) a = a1;
            uint8_t a2 = px_alpha(p10); if (a2 > a) a = a2;
            uint8_t a3 = px_alpha(p11); if (a3 > a) a = a3;
            curr_a[gx] = a;

            uint8_t is_win = (a >= ALPHA_SOLID_MIN && prev_a[gx] < ALPHA_EMPTY_MAX) ? 1u : 0u;
            uint8_t is_txt = 0u;
            if (a >= ALPHA_PANEL_MIN) {
                uint8_t l = px_luma(p00, premultiplied);
                uint8_t l1 = px_luma(p01, premultiplied); if (l1 > l) l = l1;
                uint8_t l2 = px_luma(p10, premultiplied); if (l2 > l) l = l2;
                uint8_t l3 = px_luma(p11, premultiplied); if (l3 > l) l = l3;
                curr_l[gx] = l;
                if (!is_win && prev_a[gx] >= ALPHA_PANEL_MIN) {
                    int dl = (int)l - (int)prev_l[gx];
                    if (l >= LUMA_TEXT_MIN && dl >= LUMA_STEP_MIN) {
                        is_txt = 1u;
                    }
                }
            } else {
                curr_l[gx] = 0u;
            }

            win_edge[gx] = is_win;
            txt_edge[gx] = is_txt;
            any_win |= is_win;
            any_txt |= is_txt;
        }

        if (any_win) {
            emit_runs(win_edge, gx_lo, gx_hi, gy, WIN_GAP_BRIDGE, MIN_WIN_RUN,
                      SNOW_SHELF_WINDOW, VERT_SUPPRESS_WIN, out, &nout, max_out);
        }
        if (any_txt && nout < max_out) {
            emit_runs(txt_edge, gx_lo, gx_hi, gy, TEXT_GAP_BRIDGE, MIN_TEXT_RUN,
                      SNOW_SHELF_TEXT, VERT_SUPPRESS_TXT, out, &nout, max_out);
        }

        memcpy(prev_a + gx_lo, curr_a + gx_lo, (size_t)(gx_hi - gx_lo));
        memcpy(prev_l + gx_lo, curr_l + gx_lo, (size_t)(gx_hi - gx_lo));
    }

    return nout;
}

void snow_mask_merge(snow_shelf_rect *dst, int *ndst, int max_dst,
                     const snow_shelf_rect *src, int nsrc) {
    if (!dst || !ndst || !src || nsrc <= 0 || max_dst <= 0) return;
    for (int i = 0; i < nsrc && *ndst < max_dst; i++) {
        int x0 = src[i].x0;
        int x1 = src[i].x1;
        int y = src[i].y;
        if (x0 < 0) x0 = 0;
        if (x1 > SNOW_GRID_W) x1 = SNOW_GRID_W;
        if (x1 - x0 < 4 || y < 2 || y >= SNOW_GRID_H) continue;
        int suppress = src[i].kind == SNOW_SHELF_TEXT ? 4 : 3;
        if (overlaps_recent(dst, *ndst, x0, x1, y, suppress)) continue;
        dst[*ndst].x0 = (int16_t)x0;
        dst[*ndst].x1 = (int16_t)x1;
        dst[*ndst].y = (int16_t)y;
        dst[*ndst].kind = src[i].kind == SNOW_SHELF_TEXT ? SNOW_SHELF_TEXT : SNOW_SHELF_WINDOW;
        dst[*ndst].pad = 0;
        (*ndst)++;
    }
}

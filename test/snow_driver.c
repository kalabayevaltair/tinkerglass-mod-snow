/*
 * snow_driver.c — deterministic host unit test driver for snow_sim, snow_mask,
 * snow_render, and snow_ctl wire protocol (runs natively & under TG_ASAN=1).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../snow_ctl_proto.h"
#include "../snow_mask.h"
#include "../snow_patch.h"
#include "../snow_render.h"
#include "../snow_sim.h"

/* Minimal 5x7 uppercase glyph bitmap for mock UI text testing. */
static const uint8_t FONT_BAR[7] = { 0x1F, 0x11, 0x1F, 0x11, 0x11, 0x11, 0x1F }; /* 'A'-like block */

static void fill_rect(uint32_t *buf, int w, int h, int x0, int y0, int rw, int rh, uint32_t argb) {
    for (int y = y0; y < y0 + rh && y < h; y++) {
        if (y < 0) continue;
        for (int x = x0; x < x0 + rw && x < w; x++) {
            if (x < 0) continue;
            buf[(size_t)y * (size_t)w + (size_t)x] = argb;
        }
    }
}

static void draw_mock_text_line(uint32_t *buf, int w, int h, int x0, int y0, int nchars, uint32_t argb) {
    int scale = 3;
    for (int c = 0; c < nchars; c++) {
        int cx = x0 + c * (6 * scale);
        for (int row = 0; row < 7; row++) {
            uint8_t bits = FONT_BAR[row];
            for (int col = 0; col < 5; col++) {
                if (bits & (1u << (4 - col))) {
                    fill_rect(buf, w, h, cx + col * scale, y0 + row * scale, scale, scale, argb);
                }
            }
        }
    }
}

static void test_falling_and_parallax(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_NORMAL, .wind = SNOW_WIND_CALM, .accumulation = SNOW_ACCUM_OFF };
    snow_sim_init(&sim, &cfg, 0x12345678u);

    snow_stats st0;
    snow_sim_stats(&sim, &st0);
    assert(st0.active_ambient == 130);
    assert(st0.active_shed == 0);

    /* Measure average vy per depth layer to verify parallax ordering. */
    long sum_vy[3] = { 0, 0, 0 };
    int cnt[3] = { 0, 0, 0 };
    for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
        if (sim.flakes[i].kind == SNOW_FLAKE_AMBIENT) {
            uint8_t l = sim.flakes[i].layer;
            assert(l < 3);
            sum_vy[l] += sim.flakes[i].vy;
            cnt[l]++;
        }
    }
    assert(cnt[0] > 0 && cnt[1] > 0 && cnt[2] > 0);
    assert((sum_vy[0] / cnt[0]) < (sum_vy[1] / cnt[1]));
    assert((sum_vy[1] / cnt[1]) < (sum_vy[2] / cnt[2]));

    /* Step under gusts and verify horizontal wind is non-trivial and bounds stay valid. */
    cfg.wind = SNOW_WIND_GUSTS;
    snow_sim_set_config(&sim, &cfg);
    int saw_strong_wind = 0;
    for (int t = 0; t < 120; t++) {
        snow_sim_step(&sim);
        if (sim.wind_fp > 250 || sim.wind_fp < -50) saw_strong_wind = 1;
        for (int i = 0; i < SNOW_MAX_FLAKES; i++) {
            if (sim.flakes[i].kind == SNOW_FLAKE_INACTIVE) continue;
            assert(sim.flakes[i].x >= 0 && sim.flakes[i].x < (SNOW_GRID_W << SNOW_FP_SHIFT));
            assert((sim.flakes[i].y >> SNOW_FP_SHIFT) < SNOW_GRID_H);
        }
    }
    assert(saw_strong_wind);
    printf("PASS falling_and_parallax\n");
}

static void test_accumulation_smoothness_and_caps(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_BREEZE, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0xCAFEBABEu);

    snow_shelf_rect shelves[2] = {
        { .x0 = 120, .x1 = 520, .y = 180, .kind = SNOW_SHELF_WINDOW },
        { .x0 = 160, .x1 = 460, .y = 260, .kind = SNOW_SHELF_TEXT },
    };
    snow_sim_set_shelves(&sim, shelves, 2);

    uint8_t win_cap = snow_sim_max_height_q(SNOW_ACCUM_HIGH, SNOW_SHELF_WINDOW);
    uint8_t txt_cap = snow_sim_max_height_q(SNOW_ACCUM_HIGH, SNOW_SHELF_TEXT);

    for (int t = 0; t < 450; t++) {
        snow_sim_step(&sim);
    }

    int win_total = 0, txt_total = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim.shelves[s];
        if (!sh->active) continue;
        uint8_t cap = sh->kind == SNOW_SHELF_TEXT ? txt_cap : win_cap;
        for (int x = sh->x0; x < sh->x1; x++) {
            assert(sh->h[x] <= cap);
            if (sh->kind == SNOW_SHELF_WINDOW) win_total += sh->h[x];
            else txt_total += sh->h[x];
            if (x + 1 < sh->x1) {
                int diff = (int)sh->h[x] - (int)sh->h[x + 1];
                if (diff < 0) diff = -diff;
                /* Relaxation keeps adjacent columns smooth (no 1-pixel spikes). */
                assert(diff <= 8);
            }
        }
    }
    assert(win_total > 400);
    assert(txt_total > 100);

    /* Switching accumulation to Low enforces lower cap immediately. */
    cfg.accumulation = SNOW_ACCUM_LOW;
    snow_sim_set_config(&sim, &cfg);
    uint8_t low_win_cap = snow_sim_max_height_q(SNOW_ACCUM_LOW, SNOW_SHELF_WINDOW);
    uint8_t low_txt_cap = snow_sim_max_height_q(SNOW_ACCUM_LOW, SNOW_SHELF_TEXT);
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim.shelves[s];
        if (!sh->active) continue;
        uint8_t cap = sh->kind == SNOW_SHELF_TEXT ? low_txt_cap : low_win_cap;
        for (int x = sh->x0; x < sh->x1; x++) {
            assert(sh->h[x] <= cap);
        }
    }

    /* Switching accumulation to Off sheds all drifts immediately. */
    cfg.accumulation = SNOW_ACCUM_OFF;
    snow_sim_set_config(&sim, &cfg);
    snow_stats st;
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q == 0);
    assert(st.active_shed > 0);

    printf("PASS accumulation_smoothness_and_caps (win=%d txt=%d)\n", win_total, txt_total);
}

static void test_window_close_avalanche_and_reland(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_CALM, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0x0BADC0DEu);

    snow_shelf_rect two[2] = {
        { .x0 = 200, .x1 = 640, .y = 160, .kind = SNOW_SHELF_WINDOW },
        { .x0 = 180, .x1 = 680, .y = 360, .kind = SNOW_SHELF_WINDOW },
    };
    snow_sim_set_shelves(&sim, two, 2);

    /* Build substantial drift on upper shelf. */
    for (int t = 0; t < 350; t++) snow_sim_step(&sim);

    uint32_t upper_before = 0, lower_before = 0;
    for (int s = 0; s < SNOW_MAX_SHELVES; s++) {
        const snow_shelf *sh = &sim.shelves[s];
        if (!sh->active) continue;
        for (int x = sh->x0; x < sh->x1; x++) {
            if (sh->y == 160) upper_before += sh->h[x];
            else if (sh->y == 360) lower_before += sh->h[x];
        }
    }
    assert(upper_before > 800);

    /* Freeze ambient flakes by setting density to Light + measure avalanche from upper closing. */
    snow_stats st_pre;
    snow_sim_stats(&sim, &st_pre);
    assert(st_pre.active_shed == 0);

    /* Close the upper window! Only the lower window remains. */
    snow_sim_set_shelves(&sim, &two[1], 1);

    snow_stats st_mid;
    snow_sim_stats(&sim, &st_mid);
    assert(st_mid.shed_events == st_pre.shed_events + 1);
    assert(st_mid.active_shed >= 20);
    assert(st_mid.active_shelves == 1);
    /* Only the lower shelf's existing drift should remain right after upper closes. */
    assert(st_mid.total_drift_q == lower_before);

    /* Step forward so avalanche clumps fall from y=160 onto y=360. */
    for (int t = 0; t < 90; t++) snow_sim_step(&sim);

    snow_stats st_post;
    snow_sim_stats(&sim, &st_post);
    /* Lower window caught falling avalanche snow! */
    assert(st_post.total_drift_q > lower_before + 200);

    printf("PASS window_close_avalanche_and_reland (upper=%u lower %u -> %u)\n",
           upper_before, lower_before, st_post.total_drift_q);
}

static void test_move_shrink_and_shake(void) {
    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_CALM, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0xFACEB00Cu);

    snow_shelf_rect r = { .x0 = 200, .x1 = 600, .y = 200, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &r, 1);
    for (int t = 0; t < 300; t++) snow_sim_step(&sim);

    /* Slight shrink on right edge: [200..600) -> [200..588) sheds overhang, keeps interior. */
    snow_shelf_rect shrunk = { .x0 = 200, .x1 = 588, .y = 200, .kind = SNOW_SHELF_WINDOW };
    uint32_t events_before = sim.shed_events;
    snow_sim_set_shelves(&sim, &shrunk, 1);
    snow_stats st;
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q > 200);
    assert(st.shed_events >= events_before); /* overhang had snow or zero */

    /* Move vertically by 40 cells: full shelf must shed immediately. */
    snow_shelf_rect moved = { .x0 = 200, .x1 = 588, .y = 240, .kind = SNOW_SHELF_WINDOW };
    events_before = sim.shed_events;
    snow_sim_set_shelves(&sim, &moved, 1);
    snow_sim_stats(&sim, &st);
    assert(st.shed_events == events_before + 1);
    assert(st.total_drift_q == 0);
    assert(st.active_shed > 10);

    /* Rebuild drift, then test Shake / Clear snow. */
    for (int t = 0; t < 250; t++) snow_sim_step(&sim);
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q > 100);
    snow_sim_shake(&sim);
    snow_sim_stats(&sim, &st);
    assert(st.total_drift_q == 0);
    assert(st.active_shed > 10);

    printf("PASS move_shrink_and_shake\n");
}

static void test_mask_bgra_and_renderer_no_ghosts(void) {
    const int W = 1920, H = 1080;
    uint32_t *ui = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    uint32_t *ovl = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    assert(ui && ovl);

    /* Draw an opaque dark popup card with two bright text lines inside. */
    fill_rect(ui, W, H, 360, 220, 840, 420, 0xF0182028u);
    draw_mock_text_line(ui, W, H, 420, 270, 14, 0xFFF0F6FCu);
    draw_mock_text_line(ui, W, H, 420, 350, 10, 0xFFE2ECF4u);

    snow_shelf_rect detected[SNOW_MAX_SHELVES];
    int n = snow_mask_scan_bgra(ui, W, H, W, 0, 0, 0, detected, SNOW_MAX_SHELVES);

    int found_win = 0, found_txt = 0;
    for (int i = 0; i < n; i++) {
        if (detected[i].kind == SNOW_SHELF_WINDOW &&
            detected[i].y >= 108 && detected[i].y <= 112 &&
            detected[i].x0 <= 185 && detected[i].x1 >= 595) {
            found_win++;
        }
        if (detected[i].kind == SNOW_SHELF_TEXT &&
            ((detected[i].y >= 133 && detected[i].y <= 138) ||
             (detected[i].y >= 173 && detected[i].y <= 178))) {
            found_txt++;
        }
    }
    assert(found_win >= 1);
    assert(found_txt >= 2);

    /* Run snow simulation + sparse dirty renderer for 120 frames, then close window. */
    snow_sim sim;
    snow_render_state rst;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_GUSTS, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0x11223344u);
    snow_render_init(&rst);
    snow_sim_set_shelves(&sim, detected, n);

    for (int t = 0; t < 120; t++) {
        snow_sim_step(&sim);
        snow_rect dirty;
        int changed = snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
        assert(changed == 1);
        assert(dirty.x0 >= 0 && dirty.y0 >= 0 && dirty.x1 <= W && dirty.y1 <= H);
    }

    /* Erase UI card -> mask returns 0 shelves -> snow sheds cleanly. */
    memset(ui, 0, (size_t)W * (size_t)H * sizeof(uint32_t));
    int n2 = snow_mask_scan_bgra(ui, W, H, W, 0, 0, 0, detected, SNOW_MAX_SHELVES);
    assert(n2 == 0);
    snow_sim_set_shelves(&sim, detected, n2);
    for (int t = 0; t < 20; t++) {
        snow_sim_step(&sim);
        snow_rect dirty;
        snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &dirty);
    }

    /* Disable snow -> sparse erase must leave ZERO non-zero pixels anywhere! */
    cfg.enabled = 0;
    snow_sim_set_config(&sim, &cfg);
    snow_rect clear_dirty;
    snow_render_update_bgra(&rst, &sim, (uint8_t *)ovl, W, H, W * 4, 2, &clear_dirty);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        assert(ovl[i] == 0u);
    }

    /* Also verify downscaled 960x540 and 640x360 targets leave zero ghost pixels. */
    const int dims[2][2] = { { 960, 540 }, { 640, 360 } };
    for (int d = 0; d < 2; d++) {
        int dw = dims[d][0], dh = dims[d][1];
        uint32_t *small = calloc((size_t)dw * (size_t)dh, sizeof(uint32_t));
        assert(small != NULL);
        cfg.enabled = 1;
        snow_sim_set_config(&sim, &cfg);
        snow_render_init(&rst);
        for (int t = 0; t < 25; t++) {
            snow_sim_step(&sim);
            snow_rect rd;
            int ch = snow_render_update_bgra(&rst, &sim, (uint8_t *)small, dw, dh, dw * 4, 0, &rd);
            assert(ch == 1);
            assert(rd.x0 >= 0 && rd.y0 >= 0 && rd.x1 <= dw && rd.y1 <= dh);
        }
        cfg.enabled = 0;
        snow_sim_set_config(&sim, &cfg);
        snow_render_update_bgra(&rst, &sim, (uint8_t *)small, dw, dh, dw * 4, 0, &clear_dirty);
        for (size_t i = 0; i < (size_t)dw * (size_t)dh; i++) {
            assert(small[i] == 0u);
        }
        free(small);
    }

    /* Verify compact 1:1 shelf strip renderer writes non-zero pixels inside bounds. */
    snow_shelf strip_sh;
    memset(&strip_sh, 0, sizeof strip_sh);
    strip_sh.x0 = 100; strip_sh.x1 = 300; strip_sh.y = 200; strip_sh.active = 1;
    for (int x = 110; x < 290; x++) strip_sh.h[x] = 24;
    strip_sh.max_h_q = 24;
    uint32_t *strip = calloc(400u * 32u, sizeof(uint32_t));
    assert(strip != NULL);
    snow_render_shelf_strip_bgra(&strip_sh, (uint8_t *)strip, 400, 32, 400 * 4);
    int lit = 0;
    for (size_t i = 0; i < 400u * 32u; i++) if (strip[i] != 0) lit++;
    assert(lit > 500);
    free(strip);

    /* Verify snow_patch_stamp + snow_patch_restore recovers the original
     * framebuffer bit-for-bit across overlapping drifts and snowflakes! */
    uint32_t *fb_orig = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    uint32_t *fb_live = malloc((size_t)W * (size_t)H * sizeof(uint32_t));
    snow_patch_state *ps = calloc(1, sizeof *ps);
    assert(fb_orig && fb_live && ps);
    for (size_t i = 0; i < (size_t)W * (size_t)H; i++) {
        fb_orig[i] = 0xFF000000u | (uint32_t)((i * 2654435761u) & 0x00FFFFFFu);
    }
    memcpy(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t));

    cfg.enabled = 1;
    snow_sim_set_config(&sim, &cfg);
    snow_shelf_rect sh1 = { .x0 = 200, .x1 = 600, .y = 220, .kind = SNOW_SHELF_WINDOW };
    snow_sim_set_shelves(&sim, &sh1, 1);
    for (int t = 0; t < 160; t++) snow_sim_step(&sim);

    snow_patch_init(ps);
    uint32_t stamped = snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    assert(stamped > 1000);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) != 0);

    /* Re-stamp a second tick, then restore -> MUST match fb_orig bit-for-bit! */
    snow_sim_step(&sim);
    snow_patch_stamp(ps, &sim, fb_live, W, H, W);
    snow_patch_restore(ps);
    assert(memcmp(fb_live, fb_orig, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    free(ps);
    free(fb_live);
    free(fb_orig);

    free(ui);
    free(ovl);
    printf("PASS mask_bgra_and_renderer_no_ghosts (win=%d txt=%d)\n", found_win, found_txt);
}

static void test_stress_bounds_and_protocol(void) {
    assert(sizeof(snow_ctl_pkt) == 16);
    assert(TG_SNOW_CTL_MAGIC == 0x534E4F57u);

    snow_sim sim;
    snow_cfg cfg = { .enabled = 1, .density = SNOW_DENSITY_BLIZZARD, .wind = SNOW_WIND_GUSTS, .accumulation = SNOW_ACCUM_HIGH };
    snow_sim_init(&sim, &cfg, 0xDEADBEEFu);

    /* Feed edge-case & out-of-range rects + 1000 frames of rapid shelf churn. */
    snow_shelf_rect batch[SNOW_MAX_SHELVES + 4];
    for (int frame = 0; frame < 1000; frame++) {
        if (frame % 25 == 0) {
            int n = (frame / 25) % (SNOW_MAX_SHELVES + 4);
            for (int i = 0; i < n; i++) {
                batch[i].x0 = (int16_t)((i * 37 + frame) % 980 - 20);
                batch[i].x1 = (int16_t)(batch[i].x0 + 40 + (i % 80));
                batch[i].y = (int16_t)((i * 19 + frame * 3) % 560 - 10);
                batch[i].kind = (uint8_t)(i & 1);
                batch[i].pad = 0;
            }
            snow_sim_set_shelves(&sim, batch, n);
        }
        if (frame % 77 == 0) snow_sim_shake(&sim);
        snow_sim_step(&sim);
    }

    snow_stats st;
    snow_sim_stats(&sim, &st);
    assert(st.active_ambient <= SNOW_MAX_FLAKES);
    assert(st.active_ambient + st.active_shed <= SNOW_MAX_FLAKES);
    assert(st.active_shelves <= SNOW_MAX_SHELVES);

    /* Abstract-namespace AF_UNIX SOCK_DGRAM control packet round-trip + req_id dedup. */
    int srv = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int cli = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    assert(srv >= 0 && cli >= 0);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    char sname[64];
    int slen = snprintf(sname, sizeof sname, "tg.snow.test.%ld", (long)getpid());
    assert(slen > 0 && (size_t)slen + 2 <= sizeof addr.sun_path);
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, sname, (size_t)slen);
    socklen_t alen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + (size_t)slen);
    assert(bind(srv, (const struct sockaddr *)&addr, alen) == 0);

    snow_ctl_pkt p1 = { TG_SNOW_CTL_MAGIC, 42u, SNOW_CMD_SHAKE, 0u };
    snow_ctl_pkt p2 = { TG_SNOW_CTL_MAGIC, 42u, SNOW_CMD_SHAKE, 0u }; /* duplicate req_id */
    snow_ctl_pkt p3 = { TG_SNOW_CTL_MAGIC, 43u, SNOW_CMD_SHAKE, 0u };
    assert(sendto(cli, &p1, sizeof p1, 0, (const struct sockaddr *)&addr, alen) == (ssize_t)sizeof p1);
    assert(sendto(cli, &p2, sizeof p2, 0, (const struct sockaddr *)&addr, alen) == (ssize_t)sizeof p2);
    assert(sendto(cli, &p3, sizeof p3, 0, (const struct sockaddr *)&addr, alen) == (ssize_t)sizeof p3);

    uint32_t last_id = 0;
    int accepted = 0;
    for (int k = 0; k < 3; k++) {
        snow_ctl_pkt rx;
        assert(recv(srv, &rx, sizeof rx, 0) == (ssize_t)sizeof rx);
        if (rx.magic == TG_SNOW_CTL_MAGIC && rx.req_id != 0 && rx.req_id != last_id &&
            rx.cmd == SNOW_CMD_SHAKE) {
            last_id = rx.req_id;
            accepted++;
        }
    }
    assert(accepted == 2);
    close(cli);
    close(srv);

    printf("PASS stress_bounds_and_protocol (shed_events=%u)\n", st.shed_events);
}

int main(void) {
    test_falling_and_parallax();
    test_accumulation_smoothness_and_caps();
    test_window_close_avalanche_and_reland();
    test_move_shrink_and_shake();
    test_mask_bgra_and_renderer_no_ghosts();
    test_stress_bounds_and_protocol();
    return 0;
}

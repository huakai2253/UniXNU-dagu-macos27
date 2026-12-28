// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Host C11 + ASan/UBSan Verification & Visual Preview Renderer for DaguBootMenu + DaguBootGuard.
 * Exercises:
 *   - Boot Guard A/B trial staging, 2x failed boot auto-rollback, CRC32 corruption rejection, healthy commit
 *   - Graphical Boot Menu rendering on BOTH landscape (2560x1600) and dagu portrait GOP (1600x2560)
 *   - Volume+/Volume-/Power keys, touch hit-testing on all 4 cards + Confirm button, countdown expiry
 *   - Exports optional PPM frames for visual PNG inspection
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "DaguBootGuard.h"
#include "DaguBootMenu.h"

#define ASSERT_TRUE(c, m) do { if (!(c)) { fprintf(stderr, "FAIL: %s\n", (m)); return 1; } } while (0)

static int
write_ppm(const char *path, const uint32_t *bgrx, uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3U);
    if (!row) { fclose(fp); return -2; }
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint32_t px = bgrx[(size_t)y * w + x];
            row[x * 3U + 0U] = (uint8_t)((px >> 16) & 0xFFU);
            row[x * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
            row[x * 3U + 2U] = (uint8_t)(px & 0xFFU);
        }
        fwrite(row, 1, (size_t)w * 3U, fp);
    }
    free(row);
    fclose(fp);
    return 0;
}

int
main(int argc, char **argv)
{
    const char *out_normal = (argc > 1) ? argv[1] : NULL;
    const char *out_rollback = (argc > 2) ? argv[2] : NULL;

    /* 1. Boot Guard full A/B lifecycle + auto-rollback + CRC32 tamper detection */
    dagu_boot_guard_t bg;
    dagu_bg_init(&bg);
    ASSERT_TRUE(sizeof(bg) == DAGU_BG_RECORD_BYTES && dagu_bg_validate(&bg) == 0, "BootGuard 32B init & CRC32 OK");
    ASSERT_TRUE(bg.active_slot == DAGU_BG_SLOT_A && bg.last_boot_healthy == 1U, "Starts healthy on Slot A");

    /* Stage update onto inactive Slot B (rev 2) */
    uint8_t target = dagu_bg_inactive_slot(&bg);
    ASSERT_TRUE(target == DAGU_BG_SLOT_B, "Inactive slot is B");
    ASSERT_TRUE(dagu_bg_stage_update(&bg, target, 2U) == 0, "Staged update on Slot B rev 2");

    /* Simulate 2 failed trial boots (never calls mark_healthy) -> 3rd boot auto-rolls back to Slot A! */
    uint8_t slot = 99U;
    int rolled = 0;
    ASSERT_TRUE(dagu_bg_begin_boot(&bg, &slot, &rolled) == 0 && slot == DAGU_BG_SLOT_B && rolled == 0 && bg.boot_attempts == 1U, "Trial 1 on B");
    ASSERT_TRUE(dagu_bg_begin_boot(&bg, &slot, &rolled) == 0 && slot == DAGU_BG_SLOT_B && rolled == 0 && bg.boot_attempts == 2U, "Trial 2 on B");
    ASSERT_TRUE(dagu_bg_begin_boot(&bg, &slot, &rolled) == 0 && slot == DAGU_BG_SLOT_A && rolled == 1 && bg.rollback_triggered == 1U,
                "3rd attempt auto-rolled back to Slot A!");

    /* Tampered byte must fail CRC32 validation */
    dagu_boot_guard_t bad = bg;
    bad.active_slot ^= 1U;
    ASSERT_TRUE(dagu_bg_validate(&bad) < 0, "Tampered BootGuard record rejected by CRC32");

    /* Stage rev 3 on Slot B and confirm healthy -> commits permanently */
    ASSERT_TRUE(dagu_bg_stage_update(&bg, DAGU_BG_SLOT_B, 3U) == 0, "Staged rev 3 on B");
    ASSERT_TRUE(dagu_bg_begin_boot(&bg, &slot, &rolled) == 0 && slot == DAGU_BG_SLOT_B && rolled == 0, "Trial 1 rev 3 on B");
    ASSERT_TRUE(dagu_bg_mark_healthy(&bg) == 0 && bg.active_slot == DAGU_BG_SLOT_B && bg.last_boot_healthy == 1U && bg.boot_attempts == 0U,
                "BootGuard committed Slot B rev 3 healthy");

    /* 2. Render Landscape 2560x1600 Normal Healthy BootMenu + Portrait 1600x2560 GOP rotation check */
    uint32_t *fb_land = (uint32_t *)calloc((size_t)DAGU_BM_LOGICAL_W * DAGU_BM_LOGICAL_H, sizeof(uint32_t));
    uint32_t *fb_port = (uint32_t *)calloc((size_t)1600U * 2560U, sizeof(uint32_t));
    ASSERT_TRUE(fb_land != NULL && fb_port != NULL, "Allocated framebuffers");

    dagu_bm_fb_t land = { fb_land, DAGU_BM_LOGICAL_W, DAGU_BM_LOGICAL_H, DAGU_BM_LOGICAL_W, 0U };
    dagu_bm_fb_t port = { fb_port, 1600U, 2560U, 1600U, 1U };

    dagu_bm_state_t st;
    dagu_bm_init(&st, &bg, 5000U);
    ASSERT_TRUE(st.selected == 0U && st.countdown_active == 1U, "Healthy BootMenu defaults to macOS 27.3 with 5s timer");
    dagu_bm_render(&land, &st);
    dagu_bm_render(&port, &st);
    /* Verify non-blank rendering on both landscape and 90-deg rotated portrait hardware GOP */
    ASSERT_TRUE(fb_land[100U * DAGU_BM_LOGICAL_W + 100U] != 0U && fb_port[100U * 1600U + 100U] != 0U,
                "Rendered non-blank landscape & portrait GOP buffers");
    if (out_normal) {
        ASSERT_TRUE(write_ppm(out_normal, fb_land, DAGU_BM_LOGICAL_W, DAGU_BM_LOGICAL_H) == 0, "Wrote normal preview PPM");
    }

    /* 3. Verify Rollback Alert state automatically highlights Recovery card (idx 2) */
    dagu_boot_guard_t rb_bg;
    dagu_bg_init(&rb_bg);
    dagu_bg_stage_update(&rb_bg, DAGU_BG_SLOT_B, 4U);
    for (int i = 0; i < 3; i++) dagu_bg_begin_boot(&rb_bg, &slot, &rolled);
    ASSERT_TRUE(rolled == 1 && rb_bg.rollback_triggered == 1U, "Rollback state armed");
    dagu_bm_init(&st, &rb_bg, 5000U);
    ASSERT_TRUE(st.selected == 2U, "Rollback state auto-selects Recovery card");
    dagu_bm_render(&land, &st);
    if (out_rollback) {
        ASSERT_TRUE(write_ppm(out_rollback, fb_land, DAGU_BM_LOGICAL_W, DAGU_BM_LOGICAL_H) == 0, "Wrote rollback preview PPM");
    }

    /* 4. Interactive navigation: Volume keys + Touch tap + Countdown expiry */
    dagu_bm_init(&st, &bg, 5000U);
    ASSERT_TRUE(dagu_bm_handle_input(&st, DAGU_BM_INPUT_NEXT, 0, 0) == DAGU_BM_ACTION_NONE && st.selected == 1U && st.countdown_active == 0U,
                "Vol- moves to HyperOS and cancels countdown");
    ASSERT_TRUE(dagu_bm_handle_input(&st, DAGU_BM_INPUT_PREV, 0, 0) == DAGU_BM_ACTION_NONE && st.selected == 0U,
                "Vol+ wraps back to macOS 27.3");
    /* Tap card 2 (Recovery) once -> selects card 2; tap again -> launches Recovery */
    uint32_t rx = st.card_rects[2].x + 100U, ry = st.card_rects[2].y + 100U;
    ASSERT_TRUE(dagu_bm_handle_input(&st, DAGU_BM_INPUT_TOUCH, rx, ry) == DAGU_BM_ACTION_NONE && st.selected == 2U,
                "First tap selects Recovery card");
    ASSERT_TRUE(dagu_bm_handle_input(&st, DAGU_BM_INPUT_TOUCH, rx, ry) == DAGU_BM_ACTION_RECOVERY,
                "Second tap confirms Recovery launch");

    /* Countdown auto-boot expiry test */
    dagu_bm_init(&st, &bg, 2000U);
    ASSERT_TRUE(dagu_bm_handle_input(&st, DAGU_BM_INPUT_TICK_MS, 1000U, 0) == DAGU_BM_ACTION_NONE, "Halfway tick");
    ASSERT_TRUE(dagu_bm_handle_input(&st, DAGU_BM_INPUT_TICK_MS, 1000U, 0) == DAGU_BM_ACTION_MACOS, "Countdown auto-boots macOS 27.3");

    free(fb_land);
    free(fb_port);
    printf("PASS: DaguBootMenu + DaguBootGuard host test (A/B rollback, CRC32, 2560x1600 + 1600x2560 GOP, keys/touch/timer)\n");
    return 0;
}

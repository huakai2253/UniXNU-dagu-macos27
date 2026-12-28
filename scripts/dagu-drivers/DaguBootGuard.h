// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Anti-Brick Boot Guard & A/B Slot Auto-Rollback State Machine
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Shared identically across:
 *   - UEFI DaguBootMenu (reads/writes EFI\DAGU\boot-guard.bin before boot)
 *   - macOS root LaunchDaemon (dagu-boot-healthy marks slot healthy once desktop/IOKit is up)
 *   - Offline A/B updater (dagu-updater stages inactive slot for 2-attempt trial)
 *   - Touch Recovery UI (inspects slot revisions & triggers manual rollback)
 *
 * Zero OS/libc dependencies beyond <stdint.h>, <stddef.h>, <string.h>.
 */
#ifndef DAGU_BOOT_GUARD_H
#define DAGU_BOOT_GUARD_H

#if !defined(DAGU_UEFI_BUILD)
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define DAGU_BG_MAGIC_0           'D'
#define DAGU_BG_MAGIC_1           'A'
#define DAGU_BG_MAGIC_2           'G'
#define DAGU_BG_MAGIC_3           'U'
#define DAGU_BG_MAGIC_4           'B'
#define DAGU_BG_MAGIC_5           'G'
#define DAGU_BG_MAGIC_6           'D'
#define DAGU_BG_MAGIC_7           '1'
#define DAGU_BG_VERSION           1U
#define DAGU_BG_RECORD_BYTES      32U
#define DAGU_BG_DEFAULT_MAX_TRIES 2U
#define DAGU_BG_SLOT_A            0U
#define DAGU_BG_SLOT_B            1U
#define DAGU_BG_SLOT_NONE         0xFFU

/* One-shot next boot target override (consumed automatically on next boot) */
#define DAGU_BG_ONCE_NONE         0U
#define DAGU_BG_ONCE_MACOS        1U
#define DAGU_BG_ONCE_HYPEROS      2U
#define DAGU_BG_ONCE_RECOVERY     3U
#define DAGU_BG_ONCE_FASTBOOT     4U

typedef struct dagu_boot_guard {
    uint8_t  magic[8];           /* "DAGUBGD1" */
    uint8_t  version;            /* 1 */
    uint8_t  active_slot;        /* 0 = Slot A, 1 = Slot B */
    uint8_t  pending_slot;       /* 0/1 during trial update, 0xFF when committed */
    uint8_t  boot_attempts;      /* failed/in-progress trial attempts */
    uint8_t  max_attempts;       /* rollback threshold (default 2) */
    uint8_t  last_boot_healthy;  /* 1 = confirmed healthy, 0 = trial pending */
    uint8_t  rollback_triggered; /* 1 = auto-rolled back on last boot */
    uint8_t  next_boot_once;     /* DAGU_BG_ONCE_* */
    uint32_t slot_a_rev;         /* monotonic revision installed on Slot A */
    uint32_t slot_b_rev;         /* monotonic revision installed on Slot B */
    uint32_t last_panic_code;    /* 0 = clean */
    uint32_t crc32;              /* IEEE CRC32 over bytes [0..27] */
} dagu_boot_guard_t;

static inline uint32_t
dagu_bg_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8U; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1U));
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static inline void
dagu_bg_seal(dagu_boot_guard_t *bg)
{
    if (!bg) return;
    bg->crc32 = dagu_bg_crc32((const uint8_t *)bg, 28U);
}

static inline void
dagu_bg_init(dagu_boot_guard_t *bg)
{
    if (!bg) return;
    memset(bg, 0, sizeof(*bg));
    bg->magic[0] = DAGU_BG_MAGIC_0; bg->magic[1] = DAGU_BG_MAGIC_1;
    bg->magic[2] = DAGU_BG_MAGIC_2; bg->magic[3] = DAGU_BG_MAGIC_3;
    bg->magic[4] = DAGU_BG_MAGIC_4; bg->magic[5] = DAGU_BG_MAGIC_5;
    bg->magic[6] = DAGU_BG_MAGIC_6; bg->magic[7] = DAGU_BG_MAGIC_7;
    bg->version = DAGU_BG_VERSION;
    bg->active_slot = DAGU_BG_SLOT_A;
    bg->pending_slot = DAGU_BG_SLOT_NONE;
    bg->max_attempts = DAGU_BG_DEFAULT_MAX_TRIES;
    bg->last_boot_healthy = 1U;
    bg->slot_a_rev = 1U;
    dagu_bg_seal(bg);
}

static inline int
dagu_bg_validate(const dagu_boot_guard_t *bg)
{
    if (!bg) return -1;
    if (sizeof(dagu_boot_guard_t) != DAGU_BG_RECORD_BYTES) return -2;
    static const uint8_t kMagic[8] = { 'D','A','G','U','B','G','D','1' };
    if (memcmp(bg->magic, kMagic, 8U) != 0) return -3;
    if (bg->version != DAGU_BG_VERSION) return -4;
    if (bg->active_slot > DAGU_BG_SLOT_B) return -5;
    if (bg->pending_slot != DAGU_BG_SLOT_NONE && bg->pending_slot > DAGU_BG_SLOT_B) return -6;
    if (bg->max_attempts == 0U || bg->max_attempts > 10U) return -7;
    if (dagu_bg_crc32((const uint8_t *)bg, 28U) != bg->crc32) return -8;
    return 0;
}

static inline uint8_t
dagu_bg_inactive_slot(const dagu_boot_guard_t *bg)
{
    if (!bg) return DAGU_BG_SLOT_B;
    return (bg->active_slot == DAGU_BG_SLOT_A) ? DAGU_BG_SLOT_B : DAGU_BG_SLOT_A;
}

/* Arm a newly flashed inactive slot for trial boot (preserves previous healthy slot for rollback) */
static inline int
dagu_bg_stage_update(dagu_boot_guard_t *bg, uint8_t target_slot, uint32_t new_rev)
{
    if (!bg || target_slot > DAGU_BG_SLOT_B) return -1;
    if (dagu_bg_validate(bg) != 0) dagu_bg_init(bg);
    if (target_slot == DAGU_BG_SLOT_A) bg->slot_a_rev = new_rev;
    else                               bg->slot_b_rev = new_rev;
    bg->active_slot = target_slot;
    bg->pending_slot = target_slot;
    bg->boot_attempts = 0U;
    bg->last_boot_healthy = 0U;
    bg->rollback_triggered = 0U;
    bg->last_panic_code = 0U;
    dagu_bg_seal(bg);
    return 0;
}

/* Called by UEFI BootMenu right before launching macOS.
 * If an unconfirmed trial slot has exhausted max_attempts, automatically rolls back to the backup slot! */
static inline int
dagu_bg_begin_boot(dagu_boot_guard_t *bg, uint8_t *out_slot, int *out_rolled_back)
{
    if (!bg) return -1;
    if (dagu_bg_validate(bg) != 0) dagu_bg_init(bg);
    int rolled = 0;

    if (!bg->last_boot_healthy) {
        if (bg->boot_attempts >= bg->max_attempts) {
            /* Consecutive trial failures -> automatic anti-brick rollback to previous healthy slot */
            bg->active_slot = dagu_bg_inactive_slot(bg);
            bg->pending_slot = DAGU_BG_SLOT_NONE;
            bg->boot_attempts = 0U;
            bg->last_boot_healthy = 1U;
            bg->rollback_triggered = 1U;
            rolled = 1;
        } else {
            bg->boot_attempts++;
        }
    }
    dagu_bg_seal(bg);
    if (out_slot) *out_slot = bg->active_slot;
    if (out_rolled_back) *out_rolled_back = rolled;
    return 0;
}

/* Called by macOS LaunchDaemon (dagu-boot-healthy) after desktop/IOKit is confirmed healthy */
static inline int
dagu_bg_mark_healthy(dagu_boot_guard_t *bg)
{
    if (!bg) return -1;
    if (dagu_bg_validate(bg) != 0) dagu_bg_init(bg);
    bg->pending_slot = DAGU_BG_SLOT_NONE;
    bg->boot_attempts = 0U;
    bg->last_boot_healthy = 1U;
    bg->rollback_triggered = 0U;
    bg->last_panic_code = 0U;
    dagu_bg_seal(bg);
    return 0;
}

/* Manual slot flip (from Recovery UI or updater rollback command) */
static inline int
dagu_bg_manual_rollback(dagu_boot_guard_t *bg)
{
    if (!bg) return -1;
    if (dagu_bg_validate(bg) != 0) dagu_bg_init(bg);
    bg->active_slot = dagu_bg_inactive_slot(bg);
    bg->pending_slot = DAGU_BG_SLOT_NONE;
    bg->boot_attempts = 0U;
    bg->last_boot_healthy = 1U;
    bg->rollback_triggered = 1U;
    dagu_bg_seal(bg);
    return 0;
}

static inline uint8_t
dagu_bg_consume_next_once(dagu_boot_guard_t *bg)
{
    if (!bg || dagu_bg_validate(bg) != 0) return DAGU_BG_ONCE_NONE;
    uint8_t v = bg->next_boot_once;
    if (v != DAGU_BG_ONCE_NONE) {
        bg->next_boot_once = DAGU_BG_ONCE_NONE;
        dagu_bg_seal(bg);
    }
    return v;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_BOOT_GUARD_H */

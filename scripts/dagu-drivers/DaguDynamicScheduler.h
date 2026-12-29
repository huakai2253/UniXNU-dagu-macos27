// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Dynamic Performance & Native 120 Hz Display Scheduler
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Design principles (no hardcoded crippled profiles, full native experience):
 *   - Native L81A panel kept intact: 1600 x 2560 @ 120 Hz (8333 us VSync frame budget)
 *   - Adreno 650 closed-loop dynamic DVFS across all 7 OPP levels (305..670 MHz):
 *       * Immediate boost on 120 Hz frame-budget pressure (>75% of 8333 us) or high util
 *       * Input-boost coupling from Himax HX83121 touch (zero touch-to-frame micro-stutter)
 *       * Hysteresis step-down when idle (avoids frequency hunting & saves battery)
 *       * Automatic temperature-driven thermal ceiling (uncapped below 78 C)
 *   - SM8250-AC 3-cluster dynamic CPU frequency governor:
 *       * Cluster 0: 4x Cortex-A55 Silver     (300..1804 MHz)
 *       * Cluster 1: 3x Cortex-A77 Gold       (710..2419 MHz)
 *       * Cluster 2: 1x Cortex-A77 Gold Prime (844..3187 MHz)
 *   - Adaptive HX83121 touch cadence: 250 Hz (4 ms) active -> 120 Hz grace -> IRQ idle
 *
 * Zero XNU kernel dependencies: builds identically inside XNU IOKit and host tests.
 */
#ifndef DAGU_DYNAMIC_SCHEDULER_H
#define DAGU_DYNAMIC_SCHEDULER_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"
#include "DaguGpuAdreno650.h"
#include "DaguTlmmSm8250.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Native 1600x2560 @ 120 Hz Frame-Pacing Constants ---- */
#define DAGU_NATIVE_FRAME_BUDGET_US   8333U    /* 1,000,000 / 120 Hz */
#define DAGU_FRAME_BOOST_THRESH_US    6250U    /* 75% of 120 Hz VSync budget -> boost GPU */
#define DAGU_FRAME_RELAX_THRESH_US    4166U    /* 50% of 120 Hz VSync budget -> eligible to relax */
#define DAGU_INPUT_BOOST_DURATION_US  150000U  /* 150 ms touch-to-render responsiveness window */

/* Adaptive touch polling intervals */
#define DAGU_TOUCH_POLL_ACTIVE_US     4000U    /* 250 Hz (2x 120 Hz VSync) while finger down */
#define DAGU_TOUCH_POLL_GRACE_US      8333U    /* 120 Hz for 500 ms after lift-off */
#define DAGU_TOUCH_POLL_IDLE_US       50000U   /* 20 Hz fallback while sleeping on TLMM 39 IRQ */
#define DAGU_TOUCH_GRACE_WINDOW_US    500000U

/* Thermal thresholds in milli-Celsius & macOS OSThermalPressureLevel mapping */
#define DAGU_THERM_MOD_CAP_MC         70000
#define DAGU_THERM_SOFT_CAP_MC        78000
#define DAGU_THERM_MED_CAP_MC         85000
#define DAGU_THERM_HARD_CAP_MC        92000
#define DAGU_TEMP_READ_HW             (-1000000) /* sentinel: sample live SM8250 TSENS v2.4 */
#define DAGU_GPU_IDLE_COLLAPSE_US     4000000ULL /* 4.0 s idle at min OPP -> GX power-collapse */

/* macOS <libkern/OSThermalNotification.h> OSThermalPressureLevel values */
typedef enum dagu_thermal_pressure {
    DAGU_THERM_PRESSURE_NOMINAL  = 0,
    DAGU_THERM_PRESSURE_MODERATE = 1,
    DAGU_THERM_PRESSURE_HEAVY    = 2,
    DAGU_THERM_PRESSURE_TRAPPING = 3,
    DAGU_THERM_PRESSURE_SLEEPING = 4,
} dagu_thermal_pressure_t;

static inline dagu_thermal_pressure_t
dagu_thermal_pressure_from_mc(int32_t temp_mc)
{
    if (temp_mc >= DAGU_THERM_HARD_CAP_MC) return DAGU_THERM_PRESSURE_SLEEPING;
    if (temp_mc >= DAGU_THERM_MED_CAP_MC)  return DAGU_THERM_PRESSURE_TRAPPING;
    if (temp_mc >= DAGU_THERM_SOFT_CAP_MC) return DAGU_THERM_PRESSURE_HEAVY;
    if (temp_mc >= DAGU_THERM_MOD_CAP_MC)  return DAGU_THERM_PRESSURE_MODERATE;
    return DAGU_THERM_PRESSURE_NOMINAL;
}

/* ---- SM8250 EPSS CPUFreq HW Registers (qcom,cpufreq-hw-epss, verified in bootimg/dagu.dtb) ---- */
#define SM8250_EPSS_REG_ENABLE        0x000U
#define SM8250_EPSS_REG_FREQ_LUT      0x100U   /* 4-byte stride, up to 40 entries; [7:0] = lval (x19.2 MHz) */
#define SM8250_EPSS_REG_PERF_STATE    0x320U   /* write LUT index to actuate cluster frequency */
#define SM8250_EPSS_LUT_MAX_ENTRIES   40U
#define SM8250_EPSS_LUT_LVAL_MASK     0xFFU

/* ---- SM8250 TSENS v2.4 Registers (qcom,tsens24xx, verified in bootimg/dagu.dtb) ---- */
#define SM8250_TSENS_SN_STATUS_OFF    0x0A0U   /* 4-byte stride across up to 16 sensors */
#define SM8250_TSENS_MAX_SENSORS      16U
#define SM8250_TSENS_VALID_BIT        (1U << 21)
#define SM8250_TSENS_TEMP_MASK        0x0FFFU

/* ---- Adreno 650 KGSL Busy Counter & CP SQE Registers ---- */
#define A650_REG_RBBM_PERFCTR_GPU_BUSY_LO (0x0406U * 4U) /* 0x1018 */
#define A650_REG_CP_SQE_INSTR_BASE_LO     (0x0830U * 4U) /* 0x20C0 */
#define A650_REG_CP_SQE_INSTR_BASE_HI     (0x0831U * 4U) /* 0x20C4 */
#define A650_REG_CP_SQE_CNTL              (0x0838U * 4U) /* 0x20E0 */

/* ==================== 1. Adreno 650 Dynamic GPU DVFS Governor ==================== */
typedef struct dagu_gpu_dvfs {
    uint8_t  perf_index;          /* 1..7 (305..670 MHz) */
    uint8_t  thermal_cap_index;   /* 1..7 dynamic ceiling */
    uint8_t  idle_streak;         /* consecutive low-util windows before stepping down */
    uint8_t  boost_active;
    uint8_t  gx_collapsed;        /* 1 = GX powered off after 4 s sustained idle */
    uint8_t  low_power_mode;      /* macOS Low Power Mode dynamic cap */
    uint32_t current_freq_mhz;
    uint32_t last_util_pct;
    uint32_t last_frame_us;
    uint64_t boost_until_us;
    uint64_t idle_since_us;
    uint32_t transitions;
    uint32_t deadline_boosts;
    uint32_t input_boosts;
    uint32_t gx_collapses;
    uint32_t gx_wakes;
} dagu_gpu_dvfs_t;

static inline void
dagu_gpu_dvfs_init(dagu_gpu_dvfs_t *st, uint8_t initial_perf_idx)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (initial_perf_idx < 1U || initial_perf_idx > DAGU_GPU_OPP_LEVELS) initial_perf_idx = 4U; /* 490 MHz balanced start */
    st->perf_index = initial_perf_idx;
    st->thermal_cap_index = DAGU_GPU_OPP_LEVELS;
    st->current_freq_mhz = dagu_gpu_opp_table()[initial_perf_idx - 1U].freq_mhz;
}

/* Triggered automatically by Himax HX83121 touch or Nanosic keyboard for locked-smooth 120 Hz response */
static inline void
dagu_gpu_dvfs_notify_input(dagu_gpu_dvfs_t *st, uint64_t now_us)
{
    if (!st) return;
    if (st->gx_collapsed) {
        st->gx_collapsed = 0U;
        st->gx_wakes++;
    }
    st->idle_since_us = 0ULL;
    st->boost_until_us = now_us + DAGU_INPUT_BOOST_DURATION_US;
    st->boost_active = 1U;
    st->idle_streak = 0U;
    st->input_boosts++;
    uint8_t floor_idx = st->low_power_mode ? 4U : 6U; /* 587 MHz immediate touch floor (490 MHz in LPM) */
    if (floor_idx > st->thermal_cap_index) floor_idx = st->thermal_cap_index;
    if (st->perf_index < floor_idx) {
        st->perf_index = floor_idx;
        st->current_freq_mhz = dagu_gpu_opp_table()[st->perf_index - 1U].freq_mhz;
        st->transitions++;
    }
}

static inline uint8_t
dagu_gpu_dvfs_thermal_ceiling(int32_t temp_mc)
{
    if (temp_mc >= DAGU_THERM_HARD_CAP_MC) return 4U; /* 490 MHz */
    if (temp_mc >= DAGU_THERM_MED_CAP_MC)  return 5U; /* 525 MHz */
    if (temp_mc >= DAGU_THERM_SOFT_CAP_MC) return 6U; /* 587 MHz */
    return DAGU_GPU_OPP_LEVELS;                       /* 670 MHz uncapped */
}

/* Closed-loop DVFS evaluation tick: returns newly selected perf_index (1..7) */
static inline uint8_t
dagu_gpu_dvfs_tick(dagu_gpu_dvfs_t *st, uint64_t now_us,
                   uint32_t busy_us, uint32_t window_us,
                   uint32_t last_frame_us, int32_t temp_mc)
{
    if (!st) return 1U;
    uint32_t util = (window_us > 0U) ? (uint32_t)(((uint64_t)busy_us * 100ULL) / (uint64_t)window_us) : 0U;
    if (util > 100U) util = 100U;
    st->last_util_pct = util;
    st->last_frame_us = last_frame_us;
    st->thermal_cap_index = dagu_gpu_dvfs_thermal_ceiling(temp_mc);
    if (st->low_power_mode && st->thermal_cap_index > 4U) st->thermal_cap_index = 4U; /* 490 MHz LPM cap */
    st->boost_active = (now_us < st->boost_until_us) ? 1U : 0U;

    /* Wake from GX power-collapse immediately on any render work or input boost */
    if (st->gx_collapsed && (busy_us > 0U || last_frame_us > 0U || st->boost_active)) {
        st->gx_collapsed = 0U;
        st->idle_since_us = 0ULL;
        st->gx_wakes++;
    }

    uint8_t target = st->perf_index;

    /* 1. Native 120 Hz frame-budget deadline guard (8333 us budget) */
    if (last_frame_us >= DAGU_FRAME_BOOST_THRESH_US || util >= 90U) {
        target = (uint8_t)((target + 2U <= DAGU_GPU_OPP_LEVELS) ? (target + 2U) : DAGU_GPU_OPP_LEVELS);
        st->idle_streak = 0U;
        st->idle_since_us = 0ULL;
        if (last_frame_us >= DAGU_FRAME_BOOST_THRESH_US) st->deadline_boosts++;
    } else if (util >= 78U) {
        if (target < DAGU_GPU_OPP_LEVELS) target++;
        st->idle_streak = 0U;
        st->idle_since_us = 0ULL;
    } else if (util <= 35U && last_frame_us < DAGU_FRAME_RELAX_THRESH_US && !st->boost_active) {
        /* 2. Hysteresis step-down: 3 consecutive low-load windows before stepping down 1 level */
        if (st->idle_streak < 255U) st->idle_streak++;
        if (st->idle_streak >= 3U && target > 1U) {
            target--;
            st->idle_streak = 0U;
        }
    } else {
        st->idle_streak = 0U;
        st->idle_since_us = 0ULL;
    }

    /* 3. Enforce touch input-boost floor for 120 Hz UI responsiveness */
    if (st->boost_active) {
        uint8_t boost_floor = (last_frame_us >= DAGU_FRAME_RELAX_THRESH_US) ? DAGU_GPU_OPP_LEVELS : 6U;
        if (target < boost_floor) target = boost_floor;
    }

    /* 4. Apply thermal & LPM safety ceiling (auto-recovers to 670 MHz once cool) */
    if (target > st->thermal_cap_index) {
        target = st->thermal_cap_index;
    }

    if (target != st->perf_index) {
        st->perf_index = target;
        st->current_freq_mhz = dagu_gpu_opp_table()[target - 1U].freq_mhz;
        st->transitions++;
    }

    /* 5. 4-second deep idle GX power-collapse (inspired by onepluspad-2pro-macos 2 W idle) */
    if (st->perf_index == 1U && util < 5U && last_frame_us == 0U && !st->boost_active) {
        if (st->idle_since_us == 0ULL) {
            st->idle_since_us = now_us;
        } else if (!st->gx_collapsed && now_us >= st->idle_since_us &&
                   (now_us - st->idle_since_us) >= DAGU_GPU_IDLE_COLLAPSE_US) {
            st->gx_collapsed = 1U;
            st->gx_collapses++;
        }
    } else {
        st->idle_since_us = 0ULL;
    }
    return st->perf_index;
}

/* ==================== 2. SM8250-AC 3-Cluster Dynamic CPU Scheduler ==================== */
#define DAGU_CPU_OPPS_PER_CLUSTER 6U

typedef struct dagu_cpu_sched {
    uint8_t  silver_idx;      /* 0..5 -> 300..1804 MHz (4x A55) */
    uint8_t  gold_idx;        /* 0..5 -> 710..2419 MHz (3x A77) */
    uint8_t  prime_idx;       /* 0..5 -> 844..3187 MHz (1x A77 Prime) */
    uint8_t  low_power_mode;  /* macOS LPM cap */
    uint8_t  background_only; /* background-only task hint: keep Gold/Prime capped low */
    uint32_t silver_mhz;
    uint32_t gold_mhz;
    uint32_t prime_mhz;
    uint64_t boost_until_us;
} dagu_cpu_sched_t;

static inline const uint32_t *dagu_cpu_silver_opps(void) {
    static const uint32_t k[DAGU_CPU_OPPS_PER_CLUSTER] = { 300U, 691U, 1075U, 1382U, 1612U, 1804U };
    return k;
}
static inline const uint32_t *dagu_cpu_gold_opps(void) {
    static const uint32_t k[DAGU_CPU_OPPS_PER_CLUSTER] = { 710U, 1056U, 1478U, 1804U, 2112U, 2419U };
    return k;
}
static inline const uint32_t *dagu_cpu_prime_opps(void) {
    static const uint32_t k[DAGU_CPU_OPPS_PER_CLUSTER] = { 844U, 1286U, 1747U, 2227U, 2745U, 3187U };
    return k;
}

static inline void
dagu_cpu_sched_init(dagu_cpu_sched_t *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->silver_idx = 2U; c->silver_mhz = dagu_cpu_silver_opps()[2];
    c->gold_idx   = 2U; c->gold_mhz   = dagu_cpu_gold_opps()[2];
    c->prime_idx  = 2U; c->prime_mhz  = dagu_cpu_prime_opps()[2];
}

static inline uint8_t
dagu_cpu_pick_idx(uint32_t util_pct, uint8_t min_idx, uint8_t max_idx)
{
    /* Map 0..100% load with 25% headroom (schedutil formula: target = 1.25 * util) */
    uint32_t adj = (util_pct * 5U) / 4U;
    if (adj > 100U) adj = 100U;
    uint8_t idx = (uint8_t)((adj * (DAGU_CPU_OPPS_PER_CLUSTER - 1U) + 50U) / 100U);
    if (idx < min_idx) idx = min_idx;
    if (idx > max_idx) idx = max_idx;
    return idx;
}

static inline void
dagu_cpu_sched_notify_input(dagu_cpu_sched_t *c, uint64_t now_us)
{
    if (!c) return;
    c->boost_until_us = now_us + DAGU_INPUT_BOOST_DURATION_US;
}

static inline void
dagu_cpu_sched_tick(dagu_cpu_sched_t *c, uint64_t now_us,
                    uint32_t silver_util, uint32_t gold_util, uint32_t prime_util,
                    int32_t temp_mc)
{
    if (!c) return;
    int boosted = (now_us < c->boost_until_us) ? 1 : 0;
    uint8_t max_big = (temp_mc >= DAGU_THERM_HARD_CAP_MC) ? 3U :
                      (temp_mc >= DAGU_THERM_MED_CAP_MC)  ? 4U : 5U;
    if (c->low_power_mode && max_big > 3U) max_big = 3U; /* Gold <= 1804 MHz, Prime <= 2227 MHz in LPM */

    c->silver_idx = dagu_cpu_pick_idx(silver_util, boosted ? 2U : 0U, 5U);
    if (c->background_only && !boosted) {
        /* Keep background-only bursts on efficient 4x A55 Silver cores, idling Gold & Prime */
        c->gold_idx  = 0U;
        c->prime_idx = 0U;
    } else {
        c->gold_idx  = dagu_cpu_pick_idx(gold_util,   boosted ? 3U : 0U, max_big);
        c->prime_idx = dagu_cpu_pick_idx(prime_util,  boosted ? 3U : 0U, max_big);
    }

    c->silver_mhz = dagu_cpu_silver_opps()[c->silver_idx];
    c->gold_mhz   = dagu_cpu_gold_opps()[c->gold_idx];
    c->prime_mhz  = dagu_cpu_prime_opps()[c->prime_idx];
}

/* ==================== 3. Adaptive Touch Cadence for Native 120 Hz ==================== */
static inline uint32_t
dagu_touch_recommended_poll_us(uint8_t active_contacts, uint64_t now_us, uint64_t last_contact_us)
{
    if (active_contacts > 0U) return DAGU_TOUCH_POLL_ACTIVE_US;
    if (last_contact_us > 0U && now_us >= last_contact_us &&
        (now_us - last_contact_us) < DAGU_TOUCH_GRACE_WINDOW_US) {
        return DAGU_TOUCH_POLL_GRACE_US;
    }
    return DAGU_TOUCH_POLL_IDLE_US;
}

/* ==================== 4. SM8250 Hardware Silicon Sensors & Actuators ==================== */

/* Read peak junction temperature (milli-Celsius) across SM8250 TSENS0 (0x0C263000) & TSENS1 (0x0C265000).
 * Returns 0 on success with *temp_mc_out populated, or -1 if no valid sensor reading exists. */
static inline int
dagu_tsens_read_max_temp_mc(const dagu_mmio_ops_t *mmio, int32_t *temp_mc_out)
{
    if (!mmio || !mmio->read32 || !temp_mc_out) return -1;
    static const uint64_t kBases[2] = { DAGU_TSENS0_TM_BASE, DAGU_TSENS1_TM_BASE };
    int found = 0;
    int32_t max_mc = -100000;

    for (size_t b = 0; b < 2U; b++) {
        for (uint32_t s = 0; s < SM8250_TSENS_MAX_SENSORS; s++) {
            uint32_t raw = mmio->read32(mmio->ctx, kBases[b] + SM8250_TSENS_SN_STATUS_OFF + (uint64_t)s * 4ULL);
            if ((raw & SM8250_TSENS_VALID_BIT) == 0U) continue;
            int32_t deci_c = (int32_t)(raw & SM8250_TSENS_TEMP_MASK);
            if (deci_c & 0x0800) deci_c |= ~0x0FFF; /* sign-extend 12-bit two's complement */
            int32_t mc = deci_c * 100;
            if (mc < -40000 || mc > 125000) continue;
            if (!found || mc > max_mc) {
                max_mc = mc;
                found = 1;
            }
        }
    }
    if (!found) return -1;
    *temp_mc_out = max_mc;
    return 0;
}

/* Actuate a single SM8250 EPSS CPU cluster frequency domain (Silver/Gold/Prime) by scanning its
 * hardware LUT (0x100 + 4*i, lval * 19.2 MHz) and writing the matching LUT index to PERF_STATE (0x320). */
static inline int
dagu_epss_set_cluster_mhz(const dagu_mmio_ops_t *mmio, uint64_t domain_base,
                          uint32_t target_mhz, uint8_t fallback_idx, uint32_t *applied_idx_out)
{
    if (!mmio || !mmio->read32 || !mmio->write32) return -1;
    uint32_t chosen_idx = fallback_idx;
    uint32_t best_diff  = 0xFFFFFFFFU;
    uint32_t prev_lval  = 0U;
    int lut_valid = 0;

    for (uint32_t i = 0; i < SM8250_EPSS_LUT_MAX_ENTRIES; i++) {
        uint32_t entry = mmio->read32(mmio->ctx, domain_base + SM8250_EPSS_REG_FREQ_LUT + (uint64_t)i * 4ULL);
        uint32_t lval = entry & SM8250_EPSS_LUT_LVAL_MASK;
        if (lval == 0U || (i > 0U && lval == prev_lval)) break;
        prev_lval = lval;
        lut_valid = 1;
        /* Exact 19.2 MHz XO multiplier: freq_mhz = (lval * 192 + 5) / 10 */
        uint32_t freq_mhz = (lval * 192U + 5U) / 10U;
        uint32_t diff = (freq_mhz >= target_mhz) ? (freq_mhz - target_mhz) : (target_mhz - freq_mhz);
        if (diff < best_diff) {
            best_diff = diff;
            chosen_idx = i;
        }
    }
    if (!lut_valid) chosen_idx = fallback_idx;

    mmio->write32(mmio->ctx, domain_base + SM8250_EPSS_REG_PERF_STATE, chosen_idx);
    if (applied_idx_out) *applied_idx_out = chosen_idx;
    return 0;
}

/* Push all 3 SM8250-AC cluster targets (Silver 4xA55, Gold 3xA77, Prime 1xA77) into EPSS HW */
static inline int
dagu_cpu_sched_apply_hw(const dagu_mmio_ops_t *mmio, const dagu_cpu_sched_t *c,
                        uint32_t *s_idx, uint32_t *g_idx, uint32_t *p_idx)
{
    if (!mmio || !c) return -1;
    int r0 = dagu_epss_set_cluster_mhz(mmio, DAGU_EPSS_SILVER_BASE, c->silver_mhz, c->silver_idx, s_idx);
    int r1 = dagu_epss_set_cluster_mhz(mmio, DAGU_EPSS_GOLD_BASE,   c->gold_mhz,   c->gold_idx,   g_idx);
    int r2 = dagu_epss_set_cluster_mhz(mmio, DAGU_EPSS_PRIME_BASE,  c->prime_mhz,  c->prime_idx,  p_idx);
    return (r0 == 0 && r1 == 0 && r2 == 0) ? 0 : -2;
}

/* ---- Cached EPSS LUT & Dirty-Only PERF_STATE Actuator ----
 * SM8250 EPSS hardware frequency LUTs are immutable after boot. Caching them in RAM eliminates
 * up to 120 non-cacheable MMIO reads per 16 ms tick, and dirty-only PERF_STATE tracking avoids
 * redundant MMIO writes when a cluster's target OPP has not changed. */
#define DAGU_EPSS_CLUSTER_COUNT       3U
#define DAGU_EPSS_IDX_UNSET           0xFFFFFFFFU

typedef struct dagu_epss_lut_cache {
    uint16_t freq_mhz[DAGU_EPSS_CLUSTER_COUNT][SM8250_EPSS_LUT_MAX_ENTRIES];
    uint8_t  count[DAGU_EPSS_CLUSTER_COUNT];
    uint8_t  valid[DAGU_EPSS_CLUSTER_COUNT];
    uint32_t last_applied_idx[DAGU_EPSS_CLUSTER_COUNT];
    uint32_t lut_mmio_reads;
    uint32_t perf_state_writes;
    uint32_t perf_state_skipped;
} dagu_epss_lut_cache_t;

static inline void
dagu_epss_lut_cache_init(dagu_epss_lut_cache_t *cache)
{
    if (!cache) return;
    memset(cache, 0, sizeof(*cache));
    for (uint32_t i = 0; i < DAGU_EPSS_CLUSTER_COUNT; i++) {
        cache->last_applied_idx[i] = DAGU_EPSS_IDX_UNSET;
    }
}

static inline int
dagu_epss_set_cluster_mhz_cached(const dagu_mmio_ops_t *mmio, dagu_epss_lut_cache_t *cache,
                                 uint32_t cluster_id, uint64_t domain_base,
                                 uint32_t target_mhz, uint8_t fallback_idx,
                                 uint32_t *applied_idx_out)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !cache || cluster_id >= DAGU_EPSS_CLUSTER_COUNT) {
        return -1;
    }

    if (!cache->valid[cluster_id]) {
        uint32_t prev_lval = 0U;
        uint8_t cnt = 0U;
        for (uint32_t i = 0; i < SM8250_EPSS_LUT_MAX_ENTRIES; i++) {
            uint32_t entry = mmio->read32(mmio->ctx, domain_base + SM8250_EPSS_REG_FREQ_LUT + (uint64_t)i * 4ULL);
            cache->lut_mmio_reads++;
            uint32_t lval = entry & SM8250_EPSS_LUT_LVAL_MASK;
            if (lval == 0U || (i > 0U && lval == prev_lval)) break;
            prev_lval = lval;
            cache->freq_mhz[cluster_id][cnt++] = (uint16_t)((lval * 192U + 5U) / 10U);
        }
        cache->count[cluster_id] = cnt;
        cache->valid[cluster_id] = 1U;
    }

    uint32_t chosen_idx = fallback_idx;
    if (cache->count[cluster_id] > 0U) {
        uint32_t best_diff = 0xFFFFFFFFU;
        for (uint32_t i = 0; i < cache->count[cluster_id]; i++) {
            uint32_t f = cache->freq_mhz[cluster_id][i];
            uint32_t diff = (f >= target_mhz) ? (f - target_mhz) : (target_mhz - f);
            if (diff < best_diff) {
                best_diff = diff;
                chosen_idx = i;
            }
        }
    }

    if (cache->last_applied_idx[cluster_id] == chosen_idx) {
        cache->perf_state_skipped++;
    } else {
        mmio->write32(mmio->ctx, domain_base + SM8250_EPSS_REG_PERF_STATE, chosen_idx);
        cache->last_applied_idx[cluster_id] = chosen_idx;
        cache->perf_state_writes++;
    }
    if (applied_idx_out) *applied_idx_out = chosen_idx;
    return 0;
}

static inline int
dagu_cpu_sched_apply_hw_cached(const dagu_mmio_ops_t *mmio, dagu_epss_lut_cache_t *cache,
                               const dagu_cpu_sched_t *c,
                               uint32_t *s_idx, uint32_t *g_idx, uint32_t *p_idx)
{
    if (!mmio || !cache || !c) return -1;
    int r0 = dagu_epss_set_cluster_mhz_cached(mmio, cache, 0U, DAGU_EPSS_SILVER_BASE, c->silver_mhz, c->silver_idx, s_idx);
    int r1 = dagu_epss_set_cluster_mhz_cached(mmio, cache, 1U, DAGU_EPSS_GOLD_BASE,   c->gold_mhz,   c->gold_idx,   g_idx);
    int r2 = dagu_epss_set_cluster_mhz_cached(mmio, cache, 2U, DAGU_EPSS_PRIME_BASE,  c->prime_mhz,  c->prime_idx,  p_idx);
    return (r0 == 0 && r1 == 0 && r2 == 0) ? 0 : -2;
}

/* ---- Real Per-Cluster CPU Utilization Tracker (Decoupled from GPU Idle) ----
 * Converts monotonic (active_ticks, total_ticks) deltas per SM8250-AC cluster into smoothed
 * 0..100% utilization with fast ramp-up and gentle ramp-down (avoids starving pure CPU bursts). */
typedef struct dagu_cpu_load_tracker {
    uint64_t prev_active[DAGU_EPSS_CLUSTER_COUNT];
    uint64_t prev_total[DAGU_EPSS_CLUSTER_COUNT];
    uint32_t util_pct[DAGU_EPSS_CLUSTER_COUNT];
    uint8_t  primed;
} dagu_cpu_load_tracker_t;

static inline void
dagu_cpu_load_tracker_init(dagu_cpu_load_tracker_t *tr)
{
    if (!tr) return;
    memset(tr, 0, sizeof(*tr));
}

static inline void
dagu_cpu_load_tracker_sample(dagu_cpu_load_tracker_t *tr,
                             const uint64_t active_ticks[DAGU_EPSS_CLUSTER_COUNT],
                             const uint64_t total_ticks[DAGU_EPSS_CLUSTER_COUNT],
                             uint32_t util_out[DAGU_EPSS_CLUSTER_COUNT])
{
    if (!tr || !active_ticks || !total_ticks) return;
    for (uint32_t c = 0; c < DAGU_EPSS_CLUSTER_COUNT; c++) {
        uint32_t raw_pct = tr->util_pct[c];
        if (tr->primed && total_ticks[c] > tr->prev_total[c]) {
            uint64_t dt = total_ticks[c] - tr->prev_total[c];
            uint64_t da = (active_ticks[c] >= tr->prev_active[c]) ? (active_ticks[c] - tr->prev_active[c]) : 0ULL;
            if (da > dt) da = dt;
            raw_pct = (uint32_t)((da * 100ULL + (dt / 2ULL)) / dt);
            if (raw_pct > 100U) raw_pct = 100U;
            /* Asymmetric EWMA: instant ramp-up for snappy bursts, 3/4 decay for smooth ramp-down */
            if (raw_pct >= tr->util_pct[c]) {
                tr->util_pct[c] = raw_pct;
            } else {
                tr->util_pct[c] = (tr->util_pct[c] * 3U + raw_pct) / 4U;
            }
        }
        tr->prev_active[c] = active_ticks[c];
        tr->prev_total[c]  = total_ticks[c];
        if (util_out) util_out[c] = tr->util_pct[c];
    }
    tr->primed = 1U;
}

/* Sample Adreno 650 KGSL hardware busy-cycle counter (RBBM_PERFCTR_GPU_BUSY_MASKED @ +0x1018) */
static inline uint32_t
dagu_gpu_read_busy_cycles(const dagu_mmio_ops_t *mmio)
{
    if (!mmio || !mmio->read32) return 0U;
    return mmio->read32(mmio->ctx, DAGU_GPU_KGSL_BASE + A650_REG_RBBM_PERFCTR_GPU_BUSY_LO);
}

/* Convert Adreno 650 busy cycles to microseconds using the ACTUAL current GPU frequency (305..670 MHz)
 * instead of a hardcoded 500 MHz constant (which under-reported load by ~39% at 305 MHz). */
static inline uint32_t
dagu_gpu_cycles_to_busy_us(uint32_t delta_cycles, uint32_t current_freq_mhz, uint32_t window_us)
{
    uint32_t eff_mhz = (current_freq_mhz >= 200U && current_freq_mhz <= 1000U) ? current_freq_mhz : 490U;
    uint32_t busy_us = delta_cycles / eff_mhz;
    if (window_us > 0U && busy_us > window_us) busy_us = window_us;
    return busy_us;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_DYNAMIC_SCHEDULER_H */

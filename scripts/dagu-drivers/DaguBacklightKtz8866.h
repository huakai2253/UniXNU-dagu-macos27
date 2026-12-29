// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Synchronized Dual KTZ8866 Backlight Driver for Xiaomi Pad 5 Pro 12.4 (dagu).
 *
 * Hardware (dagu-sm8250.dtsi):
 *   - ktz8866a on qupv3_se11_i2c (0x00A8C000), I2C addr 0x11
 *   - ktz8866b on qupv3_se9_i2c  (0x00A84000), I2C addr 0x11
 *   - Shared hardware enable: ktz8866,hwen-gpio = <&tlmm 139 0x00>
 *
 * Both ICs drive half of the 12.4-inch L81A IPS backlight array; every brightness write
 * updates both ICs atomically to the same 11-bit code (0..2047) to prevent split-screen
 * luminance mismatch.
 */
#ifndef DAGU_BACKLIGHT_KTZ8866_H
#define DAGU_BACKLIGHT_KTZ8866_H

#include <stdint.h>
#include "DaguBoardHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* KTZ8866 I2C register map */
#define KTZ8866_REG_DEVICE_ID     0x01U
#define KTZ8866_REG_BL_CFG1       0x02U
#define KTZ8866_REG_BL_CFG2       0x03U
#define KTZ8866_REG_BL_BRT_LSB    0x04U  /* bits [2:0] of 11-bit brightness */
#define KTZ8866_REG_BL_BRT_MSB    0x05U  /* bits [10:3] of 11-bit brightness */
#define KTZ8866_REG_BL_EN         0x08U
#define KTZ8866_REG_LCD_BIAS_1    0x09U
#define KTZ8866_REG_LCD_BIAS_2    0x0AU
#define KTZ8866_REG_LCD_BIAS_3    0x0BU
#define KTZ8866_REG_LCD_BOOST     0x0CU
#define KTZ8866_REG_OUTP_CFG      0x0DU
#define KTZ8866_REG_OUTN_CFG      0x0EU
#define KTZ8866_REG_FLAGS         0x0FU
#define KTZ8866_REG_OPTION1       0x10U
#define KTZ8866_REG_OPTION2       0x11U
#define KTZ8866_REG_DIMMING       0x14U  /* Linux ktz8866.c BL_DIMMING = 0x14 */
#define KTZ8866_REG_PWM_RAMP_TIME 0x15U  /* Linux ktz8866.c PWM_RAMP_TIME = 0x15 */

#define KTZ8866_BL_MAX_LEVEL      2047U
#define KTZ8866_BL_EN_MASTER      0x40U  /* bit 6 = master BL_EN */
#define KTZ8866_BL_EN_ALL_CH      0x5FU  /* BL_EN + all LED strings enabled */
#define KTZ8866_BL_CFG1_DEFAULT   0x7AU  /* OVP 29V, exponential/linear mapping, 24kHz PWM */
#define KTZ8866_BL_CFG2_DEFAULT   0xCDU  /* 24 mA max current, smooth ramp */

/* Fault flag bits (REG 0x0F) */
#define KTZ8866_FLAG_OVP          (1U << 7)
#define KTZ8866_FLAG_OCP          (1U << 6)
#define KTZ8866_FLAG_TSD          (1U << 5)
#define KTZ8866_FLAG_LED_SHORT    (1U << 3)
#define KTZ8866_FLAG_LED_OPEN     (1U << 2)

typedef enum dagu_bl_bus {
    DAGU_BL_BUS_A_SE11 = 0,
    DAGU_BL_BUS_B_SE9  = 1,
} dagu_bl_bus_t;

typedef struct dagu_ktz_i2c_ops {
    void *ctx;
    int (*write_reg)(void *ctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t val);
    int (*read_reg)(void *ctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t *val);
    void (*set_hwen)(void *ctx, int high);
    void (*delay_ms)(void *ctx, uint32_t ms);
} dagu_ktz_i2c_ops_t;

typedef struct dagu_ktz_state {
    uint8_t  dev_id_a;
    uint8_t  dev_id_b;
    uint8_t  flags_a;
    uint8_t  flags_b;
    uint16_t level;     /* 0..2047 */
    uint8_t  enabled;
} dagu_ktz_state_t;

/* Perceptual ~gamma-2.0 integer curve mapping 0..100% -> 0..2047 (min lit level = 16 for 1%) */
static inline uint16_t
dagu_ktz_percent_to_level(uint32_t pct)
{
    if (pct == 0U) return 0U;
    if (pct >= 100U) return KTZ8866_BL_MAX_LEVEL;
    /* Blend linear floor + quadratic perceptual response: 16 + (pct * pct * 2031) / 10000 */
    uint32_t lv = 16U + (pct * pct * (KTZ8866_BL_MAX_LEVEL - 16U)) / 10000U;
    if (lv > KTZ8866_BL_MAX_LEVEL) lv = KTZ8866_BL_MAX_LEVEL;
    return (uint16_t)lv;
}

/* Inverse perceptual curve mapping live 11-bit level (0..2047) -> closest integer 0..100% */
static inline int
dagu_ktz_level_to_percent(uint16_t level)
{
    if (level == 0U) return 0;
    if (level >= KTZ8866_BL_MAX_LEVEL) return 100;
    int best_pct = 1;
    uint32_t best_diff = 0xFFFFFFFFU;
    for (int p = 1; p <= 100; p++) {
        uint16_t lv = dagu_ktz_percent_to_level((uint32_t)p);
        uint32_t diff = (lv >= level) ? (uint32_t)(lv - level) : (uint32_t)(level - lv);
        if (diff < best_diff) {
            best_diff = diff;
            best_pct = p;
        }
    }
    return best_pct;
}

static inline int
dagu_ktz_write_both(const dagu_ktz_i2c_ops_t *ops, uint8_t reg, uint8_t val)
{
    int ra = ops->write_reg(ops->ctx, DAGU_BL_BUS_A_SE11, DAGU_BL_I2C_ADDR, reg, val);
    int rb = ops->write_reg(ops->ctx, DAGU_BL_BUS_B_SE9,  DAGU_BL_I2C_ADDR, reg, val);
    return (ra == 0 && rb == 0) ? 0 : (ra != 0 ? ra : rb);
}

/* Initialize both KTZ8866 backlight controllers in lockstep */
static inline int
dagu_ktz_init(const dagu_ktz_i2c_ops_t *ops, dagu_ktz_state_t *st, uint16_t initial_level)
{
    if (!ops || !ops->write_reg || !ops->read_reg || !st) return -1;
    if (ops->set_hwen) {
        ops->set_hwen(ops->ctx, 1);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 5U);
    }

    if (ops->read_reg(ops->ctx, DAGU_BL_BUS_A_SE11, DAGU_BL_I2C_ADDR, KTZ8866_REG_DEVICE_ID, &st->dev_id_a) != 0)
        return -2;
    if (ops->read_reg(ops->ctx, DAGU_BL_BUS_B_SE9,  DAGU_BL_I2C_ADDR, KTZ8866_REG_DEVICE_ID, &st->dev_id_b) != 0)
        return -3;

    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_CFG1, KTZ8866_BL_CFG1_DEFAULT) != 0) return -4;
    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_CFG2, KTZ8866_BL_CFG2_DEFAULT) != 0) return -5;
    if (dagu_ktz_write_both(ops, KTZ8866_REG_DIMMING, 0x20U) != 0) return -6;

    if (initial_level > KTZ8866_BL_MAX_LEVEL) initial_level = KTZ8866_BL_MAX_LEVEL;
    uint8_t lsb = (uint8_t)(initial_level & 0x07U);
    uint8_t msb = (uint8_t)((initial_level >> 3) & 0xFFU);
    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_BRT_LSB, lsb) != 0) return -7;
    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_BRT_MSB, msb) != 0) return -8;
    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_EN, initial_level ? KTZ8866_BL_EN_ALL_CH : 0x00U) != 0) return -9;

    (void)ops->read_reg(ops->ctx, DAGU_BL_BUS_A_SE11, DAGU_BL_I2C_ADDR, KTZ8866_REG_FLAGS, &st->flags_a);
    (void)ops->read_reg(ops->ctx, DAGU_BL_BUS_B_SE9,  DAGU_BL_I2C_ADDR, KTZ8866_REG_FLAGS, &st->flags_b);
    st->level = initial_level;
    st->enabled = initial_level ? 1U : 0U;
    return 0;
}

/* Synchronized 11-bit brightness update across KTZ8866A (SE11) and KTZ8866B (SE9) */
static inline int
dagu_ktz_set_level(const dagu_ktz_i2c_ops_t *ops, dagu_ktz_state_t *st, uint16_t level)
{
    if (!ops || !ops->write_reg || !st) return -1;
    if (level > KTZ8866_BL_MAX_LEVEL) level = KTZ8866_BL_MAX_LEVEL;
    /* LSB must be written before MSB; MSB latches the 11-bit brightness register. */
    uint8_t lsb = (uint8_t)(level & 0x07U);
    uint8_t msb = (uint8_t)((level >> 3) & 0xFFU);
    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_BRT_LSB, lsb) != 0) return -2;
    if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_BRT_MSB, msb) != 0) return -3;
    uint8_t en = level ? KTZ8866_BL_EN_ALL_CH : 0x00U;
    if (en != (st->enabled ? KTZ8866_BL_EN_ALL_CH : 0x00U)) {
        if (dagu_ktz_write_both(ops, KTZ8866_REG_BL_EN, en) != 0) return -4;
    }
    st->level = level;
    st->enabled = level ? 1U : 0U;
    return 0;
}

/* Read current 11-bit brightness + fault flags from a single KTZ8866 controller */
static inline int
dagu_ktz_read_live(const dagu_ktz_i2c_ops_t *ops, dagu_bl_bus_t bus,
                   uint16_t *level_out, uint8_t *en_out, uint8_t *flags_out)
{
    uint8_t lsb = 0, msb = 0, en = 0, flg = 0;
    if (!ops || !ops->read_reg) return -1;
    if (ops->read_reg(ops->ctx, bus, DAGU_BL_I2C_ADDR, KTZ8866_REG_BL_BRT_LSB, &lsb) != 0) return -2;
    if (ops->read_reg(ops->ctx, bus, DAGU_BL_I2C_ADDR, KTZ8866_REG_BL_BRT_MSB, &msb) != 0) return -3;
    if (ops->read_reg(ops->ctx, bus, DAGU_BL_I2C_ADDR, KTZ8866_REG_BL_EN, &en) != 0) return -4;
    if (ops->read_reg(ops->ctx, bus, DAGU_BL_I2C_ADDR, KTZ8866_REG_FLAGS, &flg) != 0) return -5;
    if (level_out) *level_out = (uint16_t)(((uint16_t)msb << 3) | (lsb & 0x07U));
    if (en_out)    *en_out    = en;
    if (flags_out) *flags_out = flg;
    return 0;
}

/*
 * Glitch-free UEFI -> XNU backlight handover for dagu:
 * Preserves whatever brightness UEFI already enabled on KTZ8866A (SE11) and KTZ8866B (SE9),
 * reconciles any A/B mismatch without toggling BL_EN off (prevents black-screen flash),
 * and falls back to `fallback_level` only if both ICs were off at handoff.
 */
static inline int
dagu_ktz_handover_from_uefi(const dagu_ktz_i2c_ops_t *ops, dagu_ktz_state_t *st, uint16_t fallback_level)
{
    uint16_t lv_a = 0, lv_b = 0;
    uint8_t en_a = 0, en_b = 0;
    if (!ops || !ops->write_reg || !ops->read_reg || !st) return -1;

    if (ops->read_reg(ops->ctx, DAGU_BL_BUS_A_SE11, DAGU_BL_I2C_ADDR, KTZ8866_REG_DEVICE_ID, &st->dev_id_a) != 0)
        return -2;
    if (ops->read_reg(ops->ctx, DAGU_BL_BUS_B_SE9,  DAGU_BL_I2C_ADDR, KTZ8866_REG_DEVICE_ID, &st->dev_id_b) != 0)
        return -3;
    if (dagu_ktz_read_live(ops, DAGU_BL_BUS_A_SE11, &lv_a, &en_a, &st->flags_a) != 0) return -4;
    if (dagu_ktz_read_live(ops, DAGU_BL_BUS_B_SE9,  &lv_b, &en_b, &st->flags_b) != 0) return -5;

    uint8_t a_on = (en_a & KTZ8866_BL_EN_MASTER) ? 1U : 0U;
    uint8_t b_on = (en_b & KTZ8866_BL_EN_MASTER) ? 1U : 0U;
    uint16_t target = (a_on && lv_a) ? lv_a : ((b_on && lv_b) ? lv_b : fallback_level);
    if (target > KTZ8866_BL_MAX_LEVEL) target = KTZ8866_BL_MAX_LEVEL;
    st->enabled = (a_on && b_on) ? 1U : 0U;

    /* Only write registers if A/B diverged or backlight wasn't enabled yet */
    if (!st->enabled || lv_a != target || lv_b != target) {
        if (ops->set_hwen) ops->set_hwen(ops->ctx, 1);
        return dagu_ktz_set_level(ops, st, target);
    }
    st->level = target;
    return 0;
}

/* Smoothly ramp both KTZ8866 backlight controllers in `steps` increments */
static inline int
dagu_ktz_ramp_to_level(const dagu_ktz_i2c_ops_t *ops, dagu_ktz_state_t *st,
                       uint16_t target_level, uint32_t steps, uint32_t step_delay_ms)
{
    if (!ops || !st) return -1;
    if (target_level > KTZ8866_BL_MAX_LEVEL) target_level = KTZ8866_BL_MAX_LEVEL;
    if (steps <= 1U || st->level == target_level) {
        return dagu_ktz_set_level(ops, st, target_level);
    }
    int32_t start = (int32_t)st->level;
    int32_t delta = (int32_t)target_level - start;
    for (uint32_t s = 1U; s <= steps; s++) {
        uint16_t next = (uint16_t)(start + (delta * (int32_t)s) / (int32_t)steps);
        int rc = dagu_ktz_set_level(ops, st, next);
        if (rc != 0) return rc;
        if (ops->delay_ms && step_delay_ms && s < steps) ops->delay_ms(ops->ctx, step_delay_ms);
    }
    return 0;
}

static inline int
dagu_ktz_has_critical_fault(const dagu_ktz_state_t *st)
{
    if (!st) return 1;
    uint8_t combined = st->flags_a | st->flags_b;
    return (combined & (KTZ8866_FLAG_OVP | KTZ8866_FLAG_OCP | KTZ8866_FLAG_TSD | KTZ8866_FLAG_LED_SHORT)) ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_BACKLIGHT_KTZ8866_H */

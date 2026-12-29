// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C SM8250 (Kona) TLMM GPIO Controller Driver for Xiaomi Pad 5 Pro 12.4 (dagu).
 *
 * Tile physical bases & 180-pin (0..179) tile ownership sourced directly from
 * Linux mainline torvalds/linux:
 *   - arch/arm64/boot/dts/qcom/sm8250.dtsi (tlmm: pinctrl@f100000)
 *   - drivers/pinctrl/qcom/pinctrl-sm8250.c (sm8250_tiles, PINGROUP 0..179)
 *
 * Tile physical windows (each 0x300000 bytes, per-pin stride 0x1000):
 *   WEST  = 0x0F100000
 *   SOUTH = 0x0F500000
 *   NORTH = 0x0F900000
 *
 * Zero XNU kernel dependencies: compiles identically inside XNU IOKit and host tests.
 */
#ifndef DAGU_TLMM_SM8250_H
#define DAGU_TLMM_SM8250_H

#include <stdint.h>
#include <stddef.h>
#include "DaguBoardHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SM8250_TLMM_PIN_COUNT       180U
#define SM8250_TLMM_TILE_SIZE       0x00300000ULL
#define SM8250_TLMM_PIN_STRIDE      0x00001000ULL

/* Per-pin register offsets inside each tile */
#define SM8250_TLMM_REG_CTL         0x0000U
#define SM8250_TLMM_REG_IN_OUT      0x0004U
#define SM8250_TLMM_REG_INTR_CFG    0x0008U
#define SM8250_TLMM_REG_INTR_STATUS 0x000CU

/* TLMM_CTL bitfields */
#define SM8250_TLMM_PULL_MASK       0x00000003U
#define SM8250_TLMM_PULL_NONE       0x0U
#define SM8250_TLMM_PULL_DOWN       0x1U
#define SM8250_TLMM_PULL_KEEPER     0x2U
#define SM8250_TLMM_PULL_UP         0x3U
#define SM8250_TLMM_FUNC_SHIFT      2U
#define SM8250_TLMM_FUNC_MASK       (0xFU << SM8250_TLMM_FUNC_SHIFT)
#define SM8250_TLMM_DRV_SHIFT       6U
#define SM8250_TLMM_DRV_MASK        (0x7U << SM8250_TLMM_DRV_SHIFT)
#define SM8250_TLMM_OE_BIT          (1U << 9)

/* TLMM_IN_OUT bitfields */
#define SM8250_TLMM_GPIO_IN_BIT     (1U << 0)
#define SM8250_TLMM_GPIO_OUT_BIT    (1U << 1)

/* TLMM_INTR_CFG bitfields (Linux drivers/pinctrl/qcom/pinctrl-msm.c) */
#define SM8250_TLMM_INTR_ENABLE_BIT      (1U << 0)
#define SM8250_TLMM_INTR_POL_HIGH_BIT    (1U << 1)
#define SM8250_TLMM_INTR_DETECT_SHIFT    2U
#define SM8250_TLMM_INTR_DETECT_LEVEL    0U
#define SM8250_TLMM_INTR_DETECT_POS_EDGE 1U
#define SM8250_TLMM_INTR_DETECT_NEG_EDGE 2U
#define SM8250_TLMM_INTR_DETECT_DUAL     3U
#define SM8250_TLMM_INTR_RAW_STATUS_EN   (1U << 4)
#define SM8250_TLMM_INTR_TARGET_SHIFT    5U
#define SM8250_TLMM_INTR_TARGET_MASK     (0x7U << SM8250_TLMM_INTR_TARGET_SHIFT)
#define SM8250_TLMM_INTR_TARGET_APSS     3U  /* Route summary IRQ to APSS (Linux pinctrl-sm8250) */

/* TLMM_INTR_STATUS bitfields */
#define SM8250_TLMM_INTR_STATUS_BIT (1U << 0)

typedef enum dagu_tlmm_tile {
    DAGU_TLMM_TILE_INVALID = -1,
    DAGU_TLMM_TILE_WEST    = 0,  /* 0x0F100000 */
    DAGU_TLMM_TILE_SOUTH   = 1,  /* 0x0F500000 */
    DAGU_TLMM_TILE_NORTH   = 2,  /* 0x0F900000 */
} dagu_tlmm_tile_t;

/* Shared MMIO bus abstraction used by both TLMM and QUPv3 GENI drivers */
typedef struct dagu_mmio_ops {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint64_t phys_addr);
    void (*write32)(void *ctx, uint64_t phys_addr, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
} dagu_mmio_ops_t;

/* Exact SM8250 180-pin tile map (verified against Linux drivers/pinctrl/qcom/pinctrl-sm8250.c) */
static inline dagu_tlmm_tile_t
dagu_tlmm_pin_tile(uint32_t pin)
{
    if (pin >= SM8250_TLMM_PIN_COUNT) return DAGU_TLMM_TILE_INVALID;
    if (pin <= 3U)   return DAGU_TLMM_TILE_SOUTH;
    if (pin <= 23U)  return DAGU_TLMM_TILE_NORTH;
    if (pin <= 27U)  return DAGU_TLMM_TILE_SOUTH;
    if (pin <= 31U)  return DAGU_TLMM_TILE_NORTH;
    if (pin <= 65U)  return DAGU_TLMM_TILE_SOUTH;
    if (pin <= 68U)  return DAGU_TLMM_TILE_NORTH;
    if (pin <= 76U)  return DAGU_TLMM_TILE_SOUTH;
    if (pin <= 84U)  return DAGU_TLMM_TILE_NORTH;
    if (pin <= 91U)  return DAGU_TLMM_TILE_SOUTH;
    if (pin <= 124U) return DAGU_TLMM_TILE_NORTH;
    if (pin <= 132U) return DAGU_TLMM_TILE_SOUTH;
    return DAGU_TLMM_TILE_WEST; /* 133..179 */
}

static inline uint64_t
dagu_tlmm_tile_base(dagu_tlmm_tile_t tile)
{
    switch (tile) {
        case DAGU_TLMM_TILE_WEST:  return DAGU_TLMM_WEST_BASE;
        case DAGU_TLMM_TILE_SOUTH: return DAGU_TLMM_SOUTH_BASE;
        case DAGU_TLMM_TILE_NORTH: return DAGU_TLMM_NORTH_BASE;
        default:                   return 0ULL;
    }
}

static inline uint64_t
dagu_tlmm_pin_phys(uint32_t pin)
{
    dagu_tlmm_tile_t tile = dagu_tlmm_pin_tile(pin);
    if (tile == DAGU_TLMM_TILE_INVALID) return 0ULL;
    return dagu_tlmm_tile_base(tile) + (uint64_t)pin * SM8250_TLMM_PIN_STRIDE;
}

/* Encode drive strength in mA (2..16 mA in 2 mA steps -> 0..7) */
static inline uint32_t
dagu_tlmm_encode_drive_ma(uint32_t ma)
{
    if (ma <= 2U) return 0U;
    if (ma >= 16U) return 7U;
    return (ma / 2U) - 1U;
}

/* Configure a GPIO pin as plain GPIO (func 0), setting direction, pull, and drive strength */
static inline int
dagu_tlmm_config_gpio(const dagu_mmio_ops_t *mmio, uint32_t pin, int output, uint32_t pull, uint32_t drive_ma)
{
    uint64_t base = dagu_tlmm_pin_phys(pin);
    if (!mmio || !mmio->read32 || !mmio->write32 || base == 0ULL) return -1;

    uint32_t ctl = mmio->read32(mmio->ctx, base + SM8250_TLMM_REG_CTL);
    ctl &= ~(SM8250_TLMM_PULL_MASK | SM8250_TLMM_FUNC_MASK | SM8250_TLMM_DRV_MASK | SM8250_TLMM_OE_BIT);
    ctl |= (pull & SM8250_TLMM_PULL_MASK);
    ctl |= (dagu_tlmm_encode_drive_ma(drive_ma) << SM8250_TLMM_DRV_SHIFT);
    if (output) ctl |= SM8250_TLMM_OE_BIT;
    mmio->write32(mmio->ctx, base + SM8250_TLMM_REG_CTL, ctl);
    return 0;
}

/* Drive output level (0 = low, non-zero = high) on a configured GPIO pin */
static inline int
dagu_tlmm_set_value(const dagu_mmio_ops_t *mmio, uint32_t pin, int high)
{
    uint64_t base = dagu_tlmm_pin_phys(pin);
    if (!mmio || !mmio->read32 || !mmio->write32 || base == 0ULL) return -1;

    uint32_t io = mmio->read32(mmio->ctx, base + SM8250_TLMM_REG_IN_OUT);
    if (high) io |= SM8250_TLMM_GPIO_OUT_BIT;
    else      io &= ~SM8250_TLMM_GPIO_OUT_BIT;
    mmio->write32(mmio->ctx, base + SM8250_TLMM_REG_IN_OUT, io);
    return 0;
}

/* Sample input level (returns 0, 1, or -1 on error) */
static inline int
dagu_tlmm_get_value(const dagu_mmio_ops_t *mmio, uint32_t pin)
{
    uint64_t base = dagu_tlmm_pin_phys(pin);
    if (!mmio || !mmio->read32 || base == 0ULL) return -1;
    uint32_t io = mmio->read32(mmio->ctx, base + SM8250_TLMM_REG_IN_OUT);
    return (io & SM8250_TLMM_GPIO_IN_BIT) ? 1 : 0;
}

/* Configure output and drive an active-low reset pulse */
static inline int
dagu_tlmm_pulse_reset(const dagu_mmio_ops_t *mmio, uint32_t pin, uint32_t low_ms, uint32_t high_ms)
{
    if (dagu_tlmm_config_gpio(mmio, pin, 1, SM8250_TLMM_PULL_NONE, 2U) != 0) return -1;
    if (dagu_tlmm_set_value(mmio, pin, 0) != 0) return -2;
    if (mmio->delay_us && low_ms) mmio->delay_us(mmio->ctx, low_ms * 1000U);
    if (dagu_tlmm_set_value(mmio, pin, 1) != 0) return -3;
    if (mmio->delay_us && high_ms) mmio->delay_us(mmio->ctx, high_ms * 1000U);
    return 0;
}

/* Arm per-pin TLMM interrupt latch (RAW_STATUS_EN + polarity/detect + APSS target routing) */
static inline int
dagu_tlmm_config_irq(const dagu_mmio_ops_t *mmio, uint32_t pin, int active_high, uint32_t detect_mode)
{
    uint64_t base = dagu_tlmm_pin_phys(pin);
    if (!mmio || !mmio->read32 || !mmio->write32 || base == 0ULL) return -1;
    uint32_t cfg = mmio->read32(mmio->ctx, base + SM8250_TLMM_REG_INTR_CFG);
    cfg &= ~(SM8250_TLMM_INTR_POL_HIGH_BIT | (0x3U << SM8250_TLMM_INTR_DETECT_SHIFT) | SM8250_TLMM_INTR_TARGET_MASK);
    cfg |= SM8250_TLMM_INTR_RAW_STATUS_EN | SM8250_TLMM_INTR_ENABLE_BIT |
           ((detect_mode & 0x3U) << SM8250_TLMM_INTR_DETECT_SHIFT) |
           (SM8250_TLMM_INTR_TARGET_APSS << SM8250_TLMM_INTR_TARGET_SHIFT);
    if (active_high) cfg |= SM8250_TLMM_INTR_POL_HIGH_BIT;
    mmio->write32(mmio->ctx, base + SM8250_TLMM_REG_INTR_CFG, cfg);
    return 0;
}

static inline int
dagu_tlmm_read_irq_status(const dagu_mmio_ops_t *mmio, uint32_t pin)
{
    uint64_t base = dagu_tlmm_pin_phys(pin);
    if (!mmio || !mmio->read32 || base == 0ULL) return -1;
    return (mmio->read32(mmio->ctx, base + SM8250_TLMM_REG_INTR_STATUS) & SM8250_TLMM_INTR_STATUS_BIT) ? 1 : 0;
}

static inline int
dagu_tlmm_clear_irq_status(const dagu_mmio_ops_t *mmio, uint32_t pin)
{
    uint64_t base = dagu_tlmm_pin_phys(pin);
    if (!mmio || !mmio->write32 || base == 0ULL) return -1;
    mmio->write32(mmio->ctx, base + SM8250_TLMM_REG_INTR_STATUS, 0U);
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_TLMM_SM8250_H */

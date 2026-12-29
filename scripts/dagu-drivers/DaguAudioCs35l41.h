// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Quad Cirrus Logic CS35L41 Smart Amplifier Driver for Xiaomi Pad 5 Pro 12.4 (dagu).
 *
 * Verified dagu topology (dagu-sm8250.dtsi + dagu-audio-overlay.dtsi):
 *   - QUPv3 SE3 I2C (0x0098C000, SPI 604):
 *       [0] TL (Top-Left):     addr 0x41, RST tlmm 78,  IRQ tlmm 92,  TDM slot 0 (Left)
 *       [1] TR (Top-Right):    addr 0x43, RST tlmm 144, IRQ tlmm 129, TDM slot 1 (Right)
 *   - QUPv3 SE1 I2C (0x00984000, SPI 602):
 *       [2] BR (Bottom-Right): addr 0x40, RST tlmm 6,   IRQ tlmm 7,   TDM slot 1 (Right)
 *       [3] BL (Bottom-Left):  addr 0x41, RST tlmm 62,  IRQ tlmm 67,  TDM slot 0 (Left)
 *
 * All four amplifiers share dagu's board boost & serial-port parameters:
 *   boost-peak-milliamp = 4000 mA, boost-ind-nanohenry = 1000 nH, boost-cap-microfarad = 15 uF,
 *   asp-sdout-hiz = 3, temp-warn-threshold = 3.
 *
 * Register protocol: 32-bit big-endian register address, 32-bit big-endian register value.
 * Zero XNU kernel dependencies: compiles identically inside XNU IOKit and host unit tests.
 */
#ifndef DAGU_AUDIO_CS35L41_H
#define DAGU_AUDIO_CS35L41_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* CS35L41 32-bit register addresses (verified against Linux mainline include/sound/cs35l41.h) */
#define CS35L41_REG_DEVID             0x00000000U
#define CS35L41_REG_REVID             0x00000004U
#define CS35L41_REG_PWRCTL1           0x00002014U
#define CS35L41_REG_PWRCTL2           0x00002018U
#define CS35L41_REG_PWRCTL3           0x0000201CU
#define CS35L41_REG_BSTCVRT_VCTRL1    0x00003800U
#define CS35L41_REG_BSTCVRT_PEAK_CUR  0x00003808U
#define CS35L41_REG_TEMP_WARN_CTRL    0x00004220U  /* CS35L41_DTEMP_WARN_THLD */
#define CS35L41_REG_SP_ENABLES        0x00004800U
#define CS35L41_REG_SP_RATE_CTRL      0x00004804U
#define CS35L41_REG_SP_FORMAT         0x00004808U
#define CS35L41_REG_SP_HIZ_CTRL       0x0000480CU
#define CS35L41_REG_SP_FRAME_RX_SLOT  0x00004820U
#define CS35L41_REG_AMP_DIG_VOL_CTRL  0x00006000U
#define CS35L41_REG_AMP_GAIN_CTRL     0x00006C04U
#define CS35L41_REG_IRQ1_STATUS1      0x00010010U

/* Valid CS35L41 DEVIDs */
#define CS35L41_DEVID_A0              0x00035A40U
#define CS35L41_DEVID_B0              0x00035A41U
#define CS35L41_DEVID_B2              0x00035A42U

/* Boost peak current code: 1600 mA base + 50 mA/step -> 4000 mA = (4000 - 1600) / 50 = 48 (0x30) */
#define CS35L41_BST_IPK_MIN_MA        1600U
#define CS35L41_BST_IPK_MAX_MA        4500U
#define CS35L41_BST_IPK_STEP_MA       50U

/* Digital volume: 0.125 dB/step, 11-bit signed two's complement shifted << 3;
 * 0x000 = 0 dB, 0x060 = +12.0 dB, 0x4CF = -102.125 dB, 0x400 = MUTE (-128 dB) */
#define CS35L41_VOL_MUTE_CODE         0x400U
#define CS35L41_VOL_SHIFT             3U

#define DAGU_CS35L41_COUNT            4U

typedef enum dagu_amp_bus {
    DAGU_AMP_BUS_SE3 = 0,  /* 0x0098C000 */
    DAGU_AMP_BUS_SE1 = 1,  /* 0x00984000 */
} dagu_amp_bus_t;

typedef struct dagu_amp_desc {
    const char    *name;
    dagu_amp_bus_t bus;
    uint8_t        i2c_addr;
    uint8_t        rst_gpio;
    uint8_t        irq_gpio;
    uint8_t        tdm_slot;       /* 0 = Left (TL/BL), 1 = Right (TR/BR) */
    uint8_t        right_channel;  /* matches dagu-audio-overlay.dtsi */
} dagu_amp_desc_t;

static inline const dagu_amp_desc_t *
dagu_cs35l41_topology(void)
{
    static const dagu_amp_desc_t kTopology[DAGU_CS35L41_COUNT] = {
        { "TL", DAGU_AMP_BUS_SE3, DAGU_AMP_TL_ADDR, DAGU_AMP_TL_RST_GPIO, DAGU_AMP_TL_IRQ_GPIO, 0U, 0U },
        { "TR", DAGU_AMP_BUS_SE3, DAGU_AMP_TR_ADDR, DAGU_AMP_TR_RST_GPIO, DAGU_AMP_TR_IRQ_GPIO, 1U, 1U },
        { "BR", DAGU_AMP_BUS_SE1, DAGU_AMP_BR_ADDR, DAGU_AMP_BR_RST_GPIO, DAGU_AMP_BR_IRQ_GPIO, 1U, 1U },
        { "BL", DAGU_AMP_BUS_SE1, DAGU_AMP_BL_ADDR, DAGU_AMP_BL_RST_GPIO, DAGU_AMP_BL_IRQ_GPIO, 0U, 0U },
    };
    return kTopology;
}

typedef struct dagu_cs35l41_ops {
    void *ctx;
    int (*write_reg32)(void *ctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t val);
    int (*read_reg32)(void *ctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t *val);
    void (*set_reset)(void *ctx, uint8_t gpio, int high);
    void (*delay_ms)(void *ctx, uint32_t ms);
} dagu_cs35l41_ops_t;

typedef struct dagu_cs35l41_amp_state {
    uint32_t devid;
    uint32_t revid;
    uint32_t irq_status;
    uint8_t  online;
    uint8_t  muted;
    int16_t  volume_eighth_db;  /* in 0.125 dB units: -816..+96 (0 = 0 dB) */
} dagu_cs35l41_amp_state_t;

typedef struct dagu_cs35l41_quad_state {
    uint8_t                  online_count;
    uint32_t                 sample_rate_hz;
    dagu_cs35l41_amp_state_t amps[DAGU_CS35L41_COUNT];
} dagu_cs35l41_quad_state_t;

static inline int
dagu_cs35l41_is_valid_devid(uint32_t devid)
{
    return (devid == CS35L41_DEVID_A0 || devid == CS35L41_DEVID_B0 || devid == CS35L41_DEVID_B2) ? 1 : 0;
}

/* Convert boost peak current in mA (dagu = 4000 mA) to CS35L41 BST_IPK code */
static inline uint32_t
dagu_cs35l41_boost_ipk_code(uint32_t peak_ma)
{
    if (peak_ma < CS35L41_BST_IPK_MIN_MA) peak_ma = CS35L41_BST_IPK_MIN_MA;
    if (peak_ma > CS35L41_BST_IPK_MAX_MA) peak_ma = CS35L41_BST_IPK_MAX_MA;
    return (peak_ma - CS35L41_BST_IPK_MIN_MA) / CS35L41_BST_IPK_STEP_MA;
}

/* Convert volume in 0.125 dB steps (-816 = -102 dB .. +96 = +12 dB) into CS35L41 AMP_DIG_VOL_CTRL */
static inline uint32_t
dagu_cs35l41_encode_vol_reg(int16_t eighth_db, int mute)
{
    if (mute) {
        return (CS35L41_VOL_MUTE_CODE << CS35L41_VOL_SHIFT);
    }
    if (eighth_db > 96) eighth_db = 96;
    if (eighth_db < -816) eighth_db = -816;
    uint32_t raw11 = ((uint32_t)(int32_t)eighth_db) & 0x7FFU;
    return raw11 << CS35L41_VOL_SHIFT;
}

/* Encode 8-byte big-endian I2C register write payload for CS35L41 */
static inline void
dagu_cs35l41_pack_be32_write(uint8_t out[8], uint32_t reg, uint32_t val)
{
    out[0] = (uint8_t)((reg >> 24) & 0xFFU);
    out[1] = (uint8_t)((reg >> 16) & 0xFFU);
    out[2] = (uint8_t)((reg >> 8) & 0xFFU);
    out[3] = (uint8_t)(reg & 0xFFU);
    out[4] = (uint8_t)((val >> 24) & 0xFFU);
    out[5] = (uint8_t)((val >> 16) & 0xFFU);
    out[6] = (uint8_t)((val >> 8) & 0xFFU);
    out[7] = (uint8_t)(val & 0xFFU);
}

/* Bring up all 4 CS35L41 amplifiers (TL, TR, BR, BL) with dagu's verified boost, TDM, Hi-Z, and thermal settings */
static inline int
dagu_cs35l41_quad_init(const dagu_cs35l41_ops_t *ops, dagu_cs35l41_quad_state_t *st, uint32_t sample_rate_hz)
{
    const dagu_amp_desc_t *topo = dagu_cs35l41_topology();
    uint32_t ipk_code = dagu_cs35l41_boost_ipk_code(DAGU_AMP_BST_PEAK_MA);
    uint32_t rate_code = (sample_rate_hz == 96000U) ? 0x05U : 0x04U; /* 48 kHz = 0x04, 96 kHz = 0x05 */
    if (!ops || !st || !ops->write_reg32 || !ops->read_reg32) return -1;
    memset(st, 0, sizeof(*st));
    st->sample_rate_hz = sample_rate_hz ? sample_rate_hz : 48000U;

    for (uint32_t i = 0; i < DAGU_CS35L41_COUNT; i++) {
        const dagu_amp_desc_t *a = &topo[i];
        dagu_cs35l41_amp_state_t *as = &st->amps[i];

        if (ops->set_reset) {
            ops->set_reset(ops->ctx, a->rst_gpio, 0);
            if (ops->delay_ms) ops->delay_ms(ops->ctx, 2U);
            ops->set_reset(ops->ctx, a->rst_gpio, 1);
            if (ops->delay_ms) ops->delay_ms(ops->ctx, 5U);
        }

        if (ops->read_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_DEVID, &as->devid) != 0)
            continue;
        if (!dagu_cs35l41_is_valid_devid(as->devid))
            continue;
        (void)ops->read_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_REVID, &as->revid);

        /* Program dagu boost peak current (4000 mA -> 0x30), TDM format/slot, ASP enable, Hi-Z = 3, thermal warn = 3 */
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_BSTCVRT_PEAK_CUR, ipk_code) != 0)
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_SP_RATE_CTRL, rate_code) != 0)
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_SP_FORMAT, 0x18180000U) != 0) /* 24-bit TDM */
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_SP_ENABLES, 0x00010001U) != 0) /* ASP RX1+TX1 */
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_SP_HIZ_CTRL, DAGU_AMP_ASP_SDOUT_HIZ) != 0)
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_SP_FRAME_RX_SLOT, a->tdm_slot) != 0)
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_TEMP_WARN_CTRL, DAGU_AMP_TEMP_WARN_THRESH) != 0)
            continue;
        /* Start at safe -12 dB (-96 eighth-dB steps), unmuted, enable boost/amp stages + global enable */
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_AMP_DIG_VOL_CTRL,
                             dagu_cs35l41_encode_vol_reg(-96, 0)) != 0)
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_PWRCTL2, 0x00000021U) != 0) /* AMP + BST enable */
            continue;
        if (ops->write_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_PWRCTL1, 0x00000001U) != 0)
            continue;
        (void)ops->read_reg32(ops->ctx, a->bus, a->i2c_addr, CS35L41_REG_IRQ1_STATUS1, &as->irq_status);

        as->online = 1U;
        as->muted = 0U;
        as->volume_eighth_db = -96;
        st->online_count++;
    }
    return (st->online_count == DAGU_CS35L41_COUNT) ? 0 : -2;
}

/* Set synchronized digital volume across all online amplifiers */
static inline int
dagu_cs35l41_quad_set_volume(const dagu_cs35l41_ops_t *ops, dagu_cs35l41_quad_state_t *st, int16_t eighth_db, int mute)
{
    const dagu_amp_desc_t *topo = dagu_cs35l41_topology();
    uint32_t regval = dagu_cs35l41_encode_vol_reg(eighth_db, mute);
    int errs = 0;
    if (!ops || !st || !ops->write_reg32) return -1;

    int16_t clamped = eighth_db;
    if (clamped < -816) clamped = -816;
    if (clamped > 96)   clamped = 96;
    for (uint32_t i = 0; i < DAGU_CS35L41_COUNT; i++) {
        if (!st->amps[i].online) continue;
        if (ops->write_reg32(ops->ctx, topo[i].bus, topo[i].i2c_addr, CS35L41_REG_AMP_DIG_VOL_CTRL, regval) != 0) {
            errs++;
        } else {
            st->amps[i].muted = mute ? 1U : 0U;
            st->amps[i].volume_eighth_db = clamped;
        }
    }
    return errs ? -2 : 0;
}

/* CS35L41 IRQ1_STATUS1 (0x00010010) fault protection bits (verified against Linux include/sound/cs35l41.h) */
#define CS35L41_IRQ_AMP_SHORT         (1U << 31)   /* 0x80000000 */
#define CS35L41_IRQ_TEMP_ERR          (1U << 17)   /* 0x00020000 */
#define CS35L41_IRQ_TEMP_WARN         (1U << 15)   /* 0x00008000 */
#define CS35L41_IRQ_BST_SHORT         (1U << 8)    /* 0x00000100 */
#define CS35L41_IRQ_BST_DCM_UVP       (1U << 7)    /* 0x00000080 */
#define CS35L41_IRQ_BST_OVP           (1U << 6)    /* 0x00000040 */
#define CS35L41_IRQ_FATAL_MASK        (CS35L41_IRQ_AMP_SHORT | CS35L41_IRQ_TEMP_ERR | CS35L41_IRQ_BST_OVP | CS35L41_IRQ_BST_SHORT)

typedef enum dagu_audio_orientation {
    DAGU_AUDIO_ROT_0   = 0,  /* Portrait:  L={TL,BL}, R={TR,BR} */
    DAGU_AUDIO_ROT_90  = 1,  /* Landscape: L={BL,BR}, R={TL,TR} */
    DAGU_AUDIO_ROT_180 = 2,  /* Flip:      L={TR,BR}, R={TL,BL} */
    DAGU_AUDIO_ROT_270 = 3,  /* Landscape: L={TL,TR}, R={BL,BR} */
} dagu_audio_orientation_t;

/* Dynamically rotate 4-speaker TDM stereo channel assignment (TL, TR, BR, BL) to match display orientation */
static inline int
dagu_cs35l41_quad_set_orientation(const dagu_cs35l41_ops_t *ops, dagu_cs35l41_quad_state_t *st,
                                  dagu_audio_orientation_t rot)
{
    /* Slot table indexed by [rot][amp_idx: 0=TL, 1=TR, 2=BR, 3=BL] -> 0=Left, 1=Right */
    static const uint8_t kSlotMap[4][DAGU_CS35L41_COUNT] = {
        { 0U, 1U, 1U, 0U }, /* 0 deg:   TL=L, TR=R, BR=R, BL=L */
        { 1U, 1U, 0U, 0U }, /* 90 deg:  TL=R, TR=R, BR=L, BL=L */
        { 1U, 0U, 0U, 1U }, /* 180 deg: TL=R, TR=L, BR=L, BL=R */
        { 0U, 0U, 1U, 1U }, /* 270 deg: TL=L, TR=L, BR=R, BL=R */
    };
    const dagu_amp_desc_t *topo = dagu_cs35l41_topology();
    uint32_t r = ((uint32_t)rot < 4U) ? (uint32_t)rot : 0U;
    int errs = 0;
    if (!ops || !st || !ops->write_reg32) return -1;

    for (uint32_t i = 0; i < DAGU_CS35L41_COUNT; i++) {
        if (!st->amps[i].online) continue;
        if (ops->write_reg32(ops->ctx, topo[i].bus, topo[i].i2c_addr,
                             CS35L41_REG_SP_FRAME_RX_SLOT, kSlotMap[r][i]) != 0) {
            errs++;
        }
    }
    return errs ? -2 : 0;
}

/* Poll IRQ1_STATUS1 on all 4 amplifiers; if any fatal fault (short/overtemp/OVP) triggers,
 * immediately mute all online amplifiers to protect the tablet speakers and return fault bitmask. */
static inline uint32_t
dagu_cs35l41_quad_check_faults(const dagu_cs35l41_ops_t *ops, dagu_cs35l41_quad_state_t *st)
{
    const dagu_amp_desc_t *topo = dagu_cs35l41_topology();
    uint32_t any_fatal = 0U;
    if (!ops || !st || !ops->read_reg32) return CS35L41_IRQ_FATAL_MASK;

    for (uint32_t i = 0; i < DAGU_CS35L41_COUNT; i++) {
        if (!st->amps[i].online) continue;
        uint32_t status = 0U;
        if (ops->read_reg32(ops->ctx, topo[i].bus, topo[i].i2c_addr, CS35L41_REG_IRQ1_STATUS1, &status) == 0) {
            st->amps[i].irq_status = status;
            if (status & CS35L41_IRQ_FATAL_MASK) {
                any_fatal |= (status & CS35L41_IRQ_FATAL_MASK);
            }
        }
    }
    if (any_fatal && ops->write_reg32) {
        (void)dagu_cs35l41_quad_set_volume(ops, st, -816, 1);
    }
    return any_fatal;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_AUDIO_CS35L41_H */

// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Dual TI BQ27Z561 Battery Fuel Gauge Driver (10,000 mAh Pack)
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Hardware topology verified in dagu-sm8250.dtsi:
 *   - Master cell (5000 mAh): TI BQ27Z561 on QUPv3 SE13 I2C (0x00A94000, Wrap1 S5), addr 0x55
 *   - Slave cell  (5000 mAh): TI BQ27Z561 on QUPv3 SE0  I2C (0x00980000, Wrap0 S0), addr 0x55
 *   - Combined pack: 10,000 mAh nominal, 67 W PD fast-charge capable (SMB5 + BQ2597X)
 *
 * Register map matches TI BQ27Z561 Technical Reference Manual (SLUUBT5).
 * Produces an IOPMPowerSource-compatible battery snapshot (SoC, mV, mA, mAh, temp, TTE/TTF).
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host tests.
 */
#ifndef DAGU_BATTERY_BQ27Z561_H
#define DAGU_BATTERY_BQ27Z561_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"
#include "DaguGeniBus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- TI BQ27Z561 Standard 16-bit LE SMBus Commands ---- */
#define BQ27Z561_REG_TEMP_DK          0x06U  /* 0.1 Kelvin */
#define BQ27Z561_REG_VOLTAGE_MV       0x08U  /* mV */
#define BQ27Z561_REG_BATT_STATUS      0x0AU  /* flags: bit6=DSG, bit5=FC, bit4=FD */
#define BQ27Z561_REG_CURRENT_MA       0x0CU  /* signed mA (+charging, -discharging) */
#define BQ27Z561_REG_REM_CAP_MAH      0x10U  /* RemainingCapacity (mAh) */
#define BQ27Z561_REG_FULL_CAP_MAH     0x12U  /* FullChargeCapacity (mAh) */
#define BQ27Z561_REG_AVG_CURR_MA      0x14U  /* AverageCurrent (signed mA) */
#define BQ27Z561_REG_CYCLE_COUNT      0x2AU  /* CycleCount */
#define BQ27Z561_REG_RSOC_PCT         0x2CU  /* RelativeStateOfCharge (0..100%) */
#define BQ27Z561_REG_DESIGN_CAP_MAH   0x3CU  /* DesignCapacity (mAh) */

#define BQ27Z561_STATUS_DSG           (1U << 6)
#define BQ27Z561_STATUS_FC            (1U << 5)
#define BQ27Z561_STATUS_FD            (1U << 4)

typedef struct dagu_bq27_cell {
    uint8_t  online;
    uint16_t voltage_mv;
    int16_t  current_ma;
    int16_t  avg_current_ma;
    uint16_t rem_cap_mah;
    uint16_t full_cap_mah;
    uint16_t design_cap_mah;
    uint16_t cycle_count;
    uint16_t status_flags;
    uint8_t  soc_pct;
    int32_t  temp_mc;
} dagu_bq27_cell_t;

typedef struct dagu_battery_pack {
    dagu_bq27_cell_t master;
    dagu_bq27_cell_t slave;
    uint8_t          cells_online;
    uint8_t          soc_pct;          /* weighted combined 0..100% */
    uint16_t         voltage_mv;       /* average pack voltage */
    int32_t          current_ma;       /* combined pack current (+charge / -discharge) */
    uint32_t         rem_cap_mah;      /* combined remaining mAh (0..10000) */
    uint32_t         full_cap_mah;     /* combined full-charge mAh */
    uint32_t         design_cap_mah;   /* combined design mAh */
    uint16_t         cycle_count;
    int32_t          max_temp_mc;
    uint8_t          is_charging;
    uint8_t          is_full;
    uint16_t         time_to_empty_min;
    uint16_t         time_to_full_min;
} dagu_battery_pack_t;

/* Read a 16-bit little-endian register from BQ27Z561 over QUPv3 GENI I2C */
static inline int
dagu_bq27_read_u16(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t reg, uint16_t *out)
{
    uint8_t buf[2] = { 0, 0 };
    if (!mmio || !out) return -1;
    if (dagu_geni_i2c_write_read(mmio, se_base, DAGU_FG_I2C_ADDR, &reg, 1U, buf, 2U) != 0) return -2;
    *out = (uint16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
    return 0;
}

static inline int32_t
dagu_bq27_dk_to_mc(uint16_t deci_kelvin)
{
    /* 0.1 K -> milli-Celsius: (dK - 2731) * 100 (2981 dK = 25.0 C = 25000 mC) */
    return ((int32_t)deci_kelvin - 2731) * 100;
}

static inline int
dagu_bq27_read_cell(const dagu_mmio_ops_t *mmio, uint64_t se_base, dagu_bq27_cell_t *c)
{
    if (!mmio || !c) return -1;
    memset(c, 0, sizeof(*c));
    uint16_t v = 0, raw_i = 0, raw_ai = 0, rem = 0, fcc = 0, dcap = 0, cyc = 0, rsoc = 0, st = 0, temp = 0;

    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_VOLTAGE_MV, &v) != 0) return -2;
    if (v < 2500U || v > 5000U) return -3; /* sanity check for Li-Po single-cell voltage */

    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_TEMP_DK, &temp) != 0) return -4;
    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_BATT_STATUS, &st) != 0) return -5;
    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_CURRENT_MA, &raw_i) != 0) return -6;
    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_AVG_CURR_MA, &raw_ai) != 0) return -7;
    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_REM_CAP_MAH, &rem) != 0) return -8;
    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_FULL_CAP_MAH, &fcc) != 0) return -9;
    if (dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_RSOC_PCT, &rsoc) != 0) return -10;
    (void)dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_CYCLE_COUNT, &cyc);
    (void)dagu_bq27_read_u16(mmio, se_base, BQ27Z561_REG_DESIGN_CAP_MAH, &dcap);

    c->online         = 1U;
    c->voltage_mv     = v;
    c->current_ma     = (int16_t)raw_i;
    c->avg_current_ma = (int16_t)raw_ai;
    c->rem_cap_mah    = rem;
    c->full_cap_mah   = fcc;
    c->design_cap_mah = dcap ? dcap : 5000U;
    c->cycle_count    = cyc;
    c->status_flags   = st;
    c->soc_pct        = (rsoc > 100U) ? 100U : (uint8_t)rsoc;
    c->temp_mc        = dagu_bq27_dk_to_mc(temp);
    return 0;
}

/* Aggregate Master (SE13) + Slave (SE0) BQ27Z561 readings into a single IOPMPowerSource snapshot */
static inline int
dagu_bq27_poll_dual_pack(const dagu_mmio_ops_t *mmio, dagu_battery_pack_t *pack)
{
    if (!mmio || !pack) return -1;
    memset(pack, 0, sizeof(*pack));

    int rm = dagu_bq27_read_cell(mmio, DAGU_FG_MASTER_I2C_BASE, &pack->master);
    int rs = dagu_bq27_read_cell(mmio, DAGU_FG_SLAVE_I2C_BASE,  &pack->slave);

    uint32_t v_sum = 0U;
    int32_t  t_max = -100000;
    const dagu_bq27_cell_t *cells[2] = { &pack->master, &pack->slave };
    for (size_t i = 0; i < 2U; i++) {
        if (!cells[i]->online) continue;
        pack->cells_online++;
        v_sum                += cells[i]->voltage_mv;
        pack->current_ma     += (int32_t)cells[i]->current_ma;
        pack->rem_cap_mah    += cells[i]->rem_cap_mah;
        pack->full_cap_mah   += cells[i]->full_cap_mah;
        pack->design_cap_mah += cells[i]->design_cap_mah;
        if (cells[i]->cycle_count > pack->cycle_count) pack->cycle_count = cells[i]->cycle_count;
        if (cells[i]->temp_mc > t_max) t_max = cells[i]->temp_mc;
    }
    if (pack->cells_online == 0U) return (rm != 0) ? rm : rs;

    pack->voltage_mv  = (uint16_t)(v_sum / pack->cells_online);
    pack->max_temp_mc = t_max;
    if (pack->full_cap_mah > 0U) {
        uint32_t pct = (pack->rem_cap_mah * 100U + pack->full_cap_mah / 2U) / pack->full_cap_mah;
        pack->soc_pct = (pct > 100U) ? 100U : (uint8_t)pct;
    } else {
        pack->soc_pct = pack->master.online ? pack->master.soc_pct : pack->slave.soc_pct;
    }

    pack->is_charging = (pack->current_ma > 20) ? 1U : 0U;
    pack->is_full     = (pack->soc_pct >= 100U && !pack->is_charging) ? 1U : 0U;

    if (pack->current_ma < -20) {
        uint32_t drain_ma = (uint32_t)(-pack->current_ma);
        uint32_t mins = (pack->rem_cap_mah * 60U) / drain_ma;
        pack->time_to_empty_min = (mins > 65535U) ? 65535U : (uint16_t)mins;
    } else if (pack->current_ma > 20 && pack->full_cap_mah > pack->rem_cap_mah) {
        uint32_t need_mah = pack->full_cap_mah - pack->rem_cap_mah;
        uint32_t mins = (need_mah * 60U) / (uint32_t)pack->current_ma;
        pack->time_to_full_min = (mins > 65535U) ? 65535U : (uint16_t)mins;
    }
    return (pack->cells_online == 2U) ? 0 : 1; /* 0 = both cells OK, 1 = degraded single-cell */
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_BATTERY_BQ27Z561_H */

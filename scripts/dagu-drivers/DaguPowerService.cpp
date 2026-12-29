// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Dual TI BQ27Z561 Battery / IOPMPowerSource Service.
 *
 * Ensures QUPv3 Wrap0 SE0 (Slave BQ27Z561) + Wrap1 SE13 (Master BQ27Z561) clocks stay alive,
 * polls both 5000 mAh fuel gauges into a unified 10,000 mAh macOS IOPMPowerSource snapshot,
 * and exports telemetry for status-bar battery percentage, voltage, current, and temperature.
 */
#include <IOKit/IOLib.h>
#include <stdint.h>
#include <stddef.h>
#if __has_include(<stdio.h>)
#include <stdio.h>
#elif __has_include(<libkern/libkern.h>)
#include <libkern/libkern.h>
#endif
#include <string.h>

#include "DaguBoardHardware.h"
#include "DaguClockSm8250.h"
#include "DaguBatteryBq27z561.h"

extern "C" {

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);
extern int native_pm_power_source_update(uint8_t soc_pct, uint16_t voltage_mv, int32_t current_ma,
                                         uint32_t rem_mah, uint32_t full_mah, int32_t temp_mc,
                                         uint8_t is_charging) __attribute__((weak_import));

static dagu_battery_pack_t g_dagu_batt_pack = {};

int
dagu_power_service_poll(void)
{
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int rc = dagu_bq27_poll_dual_pack(mmio, &g_dagu_batt_pack);
    if (rc >= 0 && &native_pm_power_source_update != nullptr) {
        (void)native_pm_power_source_update(
            g_dagu_batt_pack.soc_pct, g_dagu_batt_pack.voltage_mv,
            g_dagu_batt_pack.current_ma, g_dagu_batt_pack.rem_cap_mah,
            g_dagu_batt_pack.full_cap_mah, g_dagu_batt_pack.max_temp_mc,
            g_dagu_batt_pack.is_charging
        );
    }
    return rc;
}

int
dagu_power_service_start(int live, char *row_out, size_t row_cap)
{
    memset(&g_dagu_batt_pack, 0, sizeof(g_dagu_batt_pack));

    if (!live) {
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "power=2x-bq27z561 live=0 master=0x%llx slave=0x%llx addr=0x%02x design=%umAh",
                (unsigned long long)DAGU_FG_MASTER_I2C_BASE,
                (unsigned long long)DAGU_FG_SLAVE_I2C_BASE,
                DAGU_FG_I2C_ADDR, DAGU_FG_TOTAL_DESIGN_MAH
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int c0 = dagu_clk_enable_qupv3_wrap0(mmio);
    int c1 = dagu_clk_enable_qupv3_wrap1(mmio);
    int rc = dagu_power_service_poll();

    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "power=2x-bq27z561 live=1 clk=%d/%d rc=%d cells=%u/2 soc=%u%% %umV %dmA %u/%umAh %d.%dC",
            c0, c1, rc,
            static_cast<unsigned>(g_dagu_batt_pack.cells_online),
            static_cast<unsigned>(g_dagu_batt_pack.soc_pct),
            static_cast<unsigned>(g_dagu_batt_pack.voltage_mv),
            g_dagu_batt_pack.current_ma,
            g_dagu_batt_pack.rem_cap_mah,
            g_dagu_batt_pack.full_cap_mah,
            g_dagu_batt_pack.max_temp_mc / 1000,
            (g_dagu_batt_pack.max_temp_mc >= 0 ? (g_dagu_batt_pack.max_temp_mc % 1000) : (-g_dagu_batt_pack.max_temp_mc % 1000)) / 100
        );
    }
    return rc;
}

const dagu_battery_pack_t *
dagu_power_get_snapshot(void)
{
    return &g_dagu_batt_pack;
}

} /* extern "C" */

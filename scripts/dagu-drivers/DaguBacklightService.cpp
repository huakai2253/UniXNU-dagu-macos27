// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Runtime Dual KTZ8866 Backlight &
 * Unified Display/Touch/Audio Orientation Manager.
 *
 * Manages:
 *   - Glitch-free UEFI -> XNU handover for Dual KTZ8866A (SE11) + KTZ8866B (SE9)
 *   - Runtime smooth Gamma brightness control (0..100%), F1/F2 hotkey stepping
 *   - Hall lid sensor blanking & exact brightness restoration on lid open
 *   - Unified orientation manager (0/90/180/270 deg) that atomically rotates
 *     both Himax HX83121 touch coordinates and Quad CS35L41 stereo speaker channels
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
#include "DaguGeniBus.h"
#include "DaguBacklightKtz8866.h"

extern "C" {

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);
extern int dagu_touch_set_orientation(int rot_deg);
extern int dagu_audio_set_orientation(int rot_deg);

static dagu_ktz_state_t g_bl_state = {};
static int              g_bl_live = 0;
static int              g_bl_percent = 65;
static int              g_bl_lid_closed = 0;
static uint16_t         g_bl_saved_level = 0U;
static int              g_orient_deg = 0;

static void
bl_delay_ms_cb(void *ctx, uint32_t ms)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    if (mmio && mmio->delay_us) mmio->delay_us(mmio->ctx, ms * 1000U);
    else IOSleep(ms);
}

static int
bl_write_cb(void *ctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t val)
{
    uint64_t base = (bus == DAGU_BL_BUS_A_SE11) ? DAGU_BL_A_I2C_BASE : DAGU_BL_B_I2C_BASE;
    return dagu_geni_i2c_reg8_write(static_cast<const dagu_mmio_ops_t *>(ctx), base, addr, reg, val);
}

static int
bl_read_cb(void *ctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t *val)
{
    uint64_t base = (bus == DAGU_BL_BUS_A_SE11) ? DAGU_BL_A_I2C_BASE : DAGU_BL_B_I2C_BASE;
    return dagu_geni_i2c_reg8_read(static_cast<const dagu_mmio_ops_t *>(ctx), base, addr, reg, val);
}

static void
bl_hwen_cb(void *ctx, int high)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_BL_HWEN_GPIO, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value(mmio, DAGU_BL_HWEN_GPIO, high);
}

static dagu_ktz_i2c_ops_t
bl_make_ops(void)
{
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    dagu_ktz_i2c_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        bl_write_cb, bl_read_cb, bl_hwen_cb, bl_delay_ms_cb
    };
    return ops;
}

int
dagu_backlight_service_start(int live, int default_pct, char *row_out, size_t row_cap)
{
    memset(&g_bl_state, 0, sizeof(g_bl_state));
    g_bl_live = live ? 1 : 0;
    g_bl_lid_closed = 0;
    if (default_pct < 0) default_pct = 0;
    if (default_pct > 100) default_pct = 100;
    g_bl_percent = default_pct;
    uint16_t fallback_lv = dagu_ktz_percent_to_level(static_cast<uint32_t>(default_pct));

    if (!live) {
        g_bl_state.level = fallback_lv;
        g_bl_saved_level = fallback_lv;
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "bl=dual-ktz8866 live=0 se11=0x%llx se9=0x%llx addr=0x%02x hwen=%u handover=glitchfree pct=%d lv=%u",
                (unsigned long long)DAGU_BL_A_I2C_BASE, (unsigned long long)DAGU_BL_B_I2C_BASE,
                DAGU_BL_I2C_ADDR, DAGU_BL_HWEN_GPIO, default_pct, static_cast<unsigned>(fallback_lv)
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    (void)dagu_clk_enable_qupv3_wrap1(mmio);
    dagu_ktz_i2c_ops_t ops = bl_make_ops();
    int rc = dagu_ktz_handover_from_uefi(&ops, &g_bl_state, fallback_lv);
    int fault = dagu_ktz_has_critical_fault(&g_bl_state);
    g_bl_saved_level = g_bl_state.level;
    if (rc == 0) {
        /* Synchronize software percent with inherited UEFI hardware level so first +/- key never jumps backwards */
        g_bl_percent = dagu_ktz_level_to_percent(g_bl_state.level);
    }

    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "bl=dual-ktz8866 live=1 rc=%d lv=%u en=%u id=0x%02x/0x%02x fault=%d",
            rc, static_cast<unsigned>(g_bl_state.level),
            static_cast<unsigned>(g_bl_state.enabled),
            static_cast<unsigned>(g_bl_state.dev_id_a),
            static_cast<unsigned>(g_bl_state.dev_id_b), fault
        );
    }
    return rc;
}

int
dagu_backlight_set_percent(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    g_bl_percent = pct;
    uint16_t lv = dagu_ktz_percent_to_level(static_cast<uint32_t>(pct));
    g_bl_saved_level = lv;
    if (!g_bl_live || g_bl_lid_closed) {
        if (!g_bl_lid_closed) g_bl_state.level = lv;
        return 0;
    }
    dagu_ktz_i2c_ops_t ops = bl_make_ops();
    return dagu_ktz_ramp_to_level(&ops, &g_bl_state, lv, 4U, 2U);
}

int
dagu_backlight_step_percent(int delta_pct)
{
    return dagu_backlight_set_percent(g_bl_percent + delta_pct);
}

int
dagu_backlight_set_lid_closed(int closed)
{
    g_bl_lid_closed = closed ? 1 : 0;
    if (!g_bl_live) return 0;
    dagu_ktz_i2c_ops_t ops = bl_make_ops();
    if (g_bl_lid_closed) {
        if (g_bl_state.level > 0U) g_bl_saved_level = g_bl_state.level;
        return dagu_ktz_set_level(&ops, &g_bl_state, 0U);
    }
    uint16_t restore = g_bl_saved_level ? g_bl_saved_level : dagu_ktz_percent_to_level(static_cast<uint32_t>(g_bl_percent));
    return dagu_ktz_ramp_to_level(&ops, &g_bl_state, restore, 4U, 2U);
}

uint16_t dagu_backlight_current_level(void)   { return g_bl_state.level; }
int      dagu_backlight_current_percent(void) { return g_bl_percent; }
int      dagu_backlight_is_lid_closed(void)   { return g_bl_lid_closed; }

/* Initialize stored orientation at boot without duplicate bus writes */
void
dagu_orientation_init_degrees(int rot_deg)
{
    int norm = ((rot_deg % 360) + 360) % 360;
    if (norm != 0 && norm != 90 && norm != 180 && norm != 270) norm = 0;
    g_orient_deg = norm;
}

/* Unified orientation manager: atomically rotates Touch (HX83121) + Quad Audio (CS35L41) */
int
dagu_orientation_set_degrees(int rot_deg)
{
    int norm = ((rot_deg % 360) + 360) % 360;
    if (norm != 0 && norm != 90 && norm != 180 && norm != 270) norm = 0;
    g_orient_deg = norm;
    int rt = dagu_touch_set_orientation(norm);
    int ra = dagu_audio_set_orientation(norm);
    return (rt == 0 && ra == 0) ? 0 : -1;
}

int
dagu_orientation_get_degrees(void)
{
    return g_orient_deg;
}

} /* extern "C" */

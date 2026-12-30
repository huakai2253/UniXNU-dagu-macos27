// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Quad CS35L41 Smart Amplifier Service.
 *
 * Brings up QUPv3 Wrap0 SE1/SE3 clocks, initializes all 4 CS35L41 smart amplifiers (TL/TR/BR/BL)
 * over BE32 I2C, applies display-orientation stereo routing, controls hardware amplifier volume/mute,
 * and monitors fatal IRQ1 speaker faults with immediate hardware mute.
 *
 * Note: LPASS Tertiary TDM DMA, WCD938x codec, and IOAudio2Device are not yet implemented;
 * no fake RAM-only PCM ring is exposed.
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
#include "DaguAudioCs35l41.h"

extern "C" {

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);

static dagu_cs35l41_quad_state_t g_dagu_amp_st = {};
static int                       g_dagu_audio_live = 0;
static int                       g_dagu_audio_vol_db = -12;
static int                       g_dagu_audio_muted = 0;

static int
audio_amp_wr(void *ctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t val)
{
    uint64_t base = (bus == DAGU_AMP_BUS_SE3) ? DAGU_AUDIO_SE3_I2C_BASE : DAGU_AUDIO_SE1_I2C_BASE;
    return dagu_geni_i2c_reg32be_write(static_cast<const dagu_mmio_ops_t *>(ctx), base, addr, reg, val);
}

static int
audio_amp_rd(void *ctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t *val)
{
    uint64_t base = (bus == DAGU_AMP_BUS_SE3) ? DAGU_AUDIO_SE3_I2C_BASE : DAGU_AUDIO_SE1_I2C_BASE;
    return dagu_geni_i2c_reg32be_read(static_cast<const dagu_mmio_ops_t *>(ctx), base, addr, reg, val);
}

static void
audio_amp_rst(void *ctx, uint8_t gpio, int high)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    (void)dagu_tlmm_config_gpio(mmio, gpio, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value(mmio, gpio, high);
}

static void
audio_delay_ms(void *ctx, uint32_t ms)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    if (mmio && mmio->delay_us) mmio->delay_us(mmio->ctx, ms * 1000U);
    else IOSleep(ms);
}

int
dagu_audio_service_start(int live, int rot_deg, char *row_out, size_t row_cap)
{
    memset(&g_dagu_amp_st, 0, sizeof(g_dagu_amp_st));
    g_dagu_audio_live = live ? 1 : 0;
    g_dagu_audio_vol_db = -12;
    g_dagu_audio_muted = 0;
    dagu_audio_orientation_t arot = (rot_deg == 90) ? DAGU_AUDIO_ROT_90 :
                                    (rot_deg == 180) ? DAGU_AUDIO_ROT_180 :
                                    (rot_deg == 270) ? DAGU_AUDIO_ROT_270 : DAGU_AUDIO_ROT_0;

    if (!live) {
        const dagu_amp_desc_t *t = dagu_cs35l41_topology();
        uint32_t ipk = dagu_cs35l41_boost_ipk_code(DAGU_AMP_BST_PEAK_MA);
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "audio=4x-cs35l41 live=0 se3(0x%02x/0x%02x) se1(0x%02x/0x%02x) ipk=0x%02x ioaudio2=none",
                t[0].i2c_addr, t[1].i2c_addr, t[2].i2c_addr, t[3].i2c_addr, ipk
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int clk_rc = dagu_clk_enable_qupv3_wrap0(mmio);
    dagu_cs35l41_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        audio_amp_wr, audio_amp_rd, audio_amp_rst, audio_delay_ms
    };
    int rc = dagu_cs35l41_quad_init(&ops, &g_dagu_amp_st, 48000U);
    if (rc == 0) {
        (void)dagu_cs35l41_quad_set_orientation(&ops, &g_dagu_amp_st, arot);
    }
    uint32_t faults = dagu_cs35l41_quad_check_faults(&ops, &g_dagu_amp_st);
    if (faults) g_dagu_audio_muted = 1;

    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "audio=4x-cs35l41 live=1 clk=%d rc=%d online=%u/4 rot=%u faults=0x%08x ioaudio2=none",
            clk_rc, rc, static_cast<unsigned>(g_dagu_amp_st.online_count),
            static_cast<unsigned>(arot) * 90U, faults
        );
    }
    return rc;
}

uint32_t
dagu_audio_service_poll_faults(void)
{
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    dagu_cs35l41_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        audio_amp_wr, audio_amp_rd, audio_amp_rst, audio_delay_ms
    };
    uint32_t f = dagu_cs35l41_quad_check_faults(&ops, &g_dagu_amp_st);
    if (f) g_dagu_audio_muted = 1;
    return f;
}

int
dagu_audio_set_orientation(int rot_deg)
{
    dagu_audio_orientation_t arot = (rot_deg == 90) ? DAGU_AUDIO_ROT_90 :
                                    (rot_deg == 180) ? DAGU_AUDIO_ROT_180 :
                                    (rot_deg == 270) ? DAGU_AUDIO_ROT_270 : DAGU_AUDIO_ROT_0;
    if (!g_dagu_audio_live) return 0;
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    dagu_cs35l41_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        audio_amp_wr, audio_amp_rd, audio_amp_rst, audio_delay_ms
    };
    return dagu_cs35l41_quad_set_orientation(&ops, &g_dagu_amp_st, arot);
}

int
dagu_audio_adjust_volume_db(int delta_db)
{
    int next = g_dagu_audio_vol_db + delta_db;
    if (next < -60) next = -60;
    if (next > 0)   next = 0;
    g_dagu_audio_vol_db = next;
    g_dagu_audio_muted = 0;
    if (!g_dagu_audio_live) return 0;
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    dagu_cs35l41_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        audio_amp_wr, audio_amp_rd, audio_amp_rst, audio_delay_ms
    };
    return dagu_cs35l41_quad_set_volume(&ops, &g_dagu_amp_st, static_cast<int16_t>(next * 8), 0);
}

int
dagu_audio_toggle_mute(void)
{
    g_dagu_audio_muted = g_dagu_audio_muted ? 0 : 1;
    if (!g_dagu_audio_live) return 0;
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    dagu_cs35l41_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        audio_amp_wr, audio_amp_rd, audio_amp_rst, audio_delay_ms
    };
    return dagu_cs35l41_quad_set_volume(&ops, &g_dagu_amp_st, static_cast<int16_t>(g_dagu_audio_vol_db * 8), g_dagu_audio_muted);
}

int dagu_audio_get_volume_db(void) { return g_dagu_audio_vol_db; }
int dagu_audio_is_muted(void)      { return g_dagu_audio_muted; }

} /* extern "C" */
